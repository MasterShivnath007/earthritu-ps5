#include "data/hub.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <ctime>
#include <string_view>
#include <unordered_map>

#include <sys/stat.h>
#include <unistd.h>

#include "SGP4.h"
#include "app/app_version.hpp"
#include "app/timeutil.hpp"
#include "data/json.hpp"
#include "data/text.hpp"
#include "diag/trace.hpp"
#include "gfx/math.hpp"
#include "platform/platform.hpp"

namespace nimbus {

namespace {

// ---------------------------------------------------------------------------
// Weather field
//
// The field covers the whole planet at one degree.  It is filled from GFS via
// the UCAR THREDDS OPeNDAP service (one request, 0.25 degree model data,
// strided to one degree), with two quota-friendly point sources as fallbacks:
// an Open-Meteo bulk lattice and a MET Norway point lattice.
namespace {

constexpr const char *kGfsBase =
    "https://thredds.ucar.edu/thredds/dodsC/grib/NCEP/GFS/Global_0p25deg/Best";

constexpr double kGridDlat = 180.0 / WeatherGrid::kRows;
constexpr double kGridDlon = 360.0 / WeatherGrid::kCols;
constexpr double kGridLat0 = -90.0 + kGridDlat * 0.5;
constexpr double kGridLon0 = -180.0 + kGridDlon * 0.5;

// lattice cell centres, 15 degrees apart
double lattice_lat(int row) { return -90.0 + 180.0 / WeatherLattice::kRows * (row + 0.5); }
double lattice_lon(int col) { return -180.0 + 360.0 / WeatherLattice::kCols * (col + 0.5); }

long long days_from_civil(int year, int month, int day) {
    year -= month <= 2;
    const long long era = (year >= 0 ? year : year - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(year - era * 400);
    const unsigned doy = (153u * static_cast<unsigned>(month + (month > 2 ? -3 : 9)) + 2u) / 5u +
                         static_cast<unsigned>(day) - 1u;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<long long>(doe) - 719468;
}

// Reads one OPeNDAP ASCII array: the response prints a header line
// "<name>.<name>[dims]" followed by one line per row of comma-separated values.
// Takes a view: the 0.25 degree bodies are eleven megabytes and a std::string
// copy of every one of them was a third of the peak allocation on the console.
// The caller guarantees a NUL one past the end (strtod reads it).
bool parse_opendap_grid(std::string_view text, const std::string &name, int rows, int cols,
                        std::vector<float> &out) {
    diag::ProfileScope scope("parse_grid");
    scope.set_detail("name=%s rows=%d cols=%d bytes=%zu", name.c_str(), rows, cols, text.size());
    const std::string header = name + "." + name + "[";
    size_t pos = text.find(header);
    if (pos == std::string::npos) return false;
    pos = text.find('\n', pos);
    if (pos == std::string::npos) return false;
    out.assign(static_cast<size_t>(rows) * cols, 0.0f);
    int row = 0;
    while (pos < text.size() && row < rows) {
        const size_t line_end = text.find('\n', pos + 1);
        const size_t end = line_end == std::string_view::npos ? text.size() : line_end;
        if (text[pos + 1] != '[') break;  // the array is finished
        // Skip the "[i][j]," prefix, then read the values.
        size_t cursor = text.find(',', pos);
        if (cursor == std::string_view::npos || cursor > end) break;
        ++cursor;
        int col = 0;
        while (cursor < end && col < cols) {
            while (cursor < end && (text[cursor] == ' ' || text[cursor] == ',')) ++cursor;
            if (cursor >= end) break;
            char *stop = nullptr;
            const double value = std::strtod(text.data() + cursor, &stop);
            if (stop == text.data() + cursor) break;
            out[static_cast<size_t>(row) * cols + col] = static_cast<float>(value);
            ++col;
            cursor = static_cast<size_t>(stop - text.data());
        }
        ++row;
        if (line_end == std::string_view::npos) break;
        pos = line_end;
    }
    return row == rows;
}

float bilinear(const std::vector<float> &values, int rows, int cols, int i0, int i1, int j0,
               int j1, double tx, double ty) {
    const auto at = [&](int i, int j) {
        return values[static_cast<size_t>(std::clamp(i, 0, rows - 1)) * cols +
                      ((j % cols) + cols) % cols];
    };
    const float a = at(i0, j0);
    const float b = at(i0, j1);
    const float c = at(i1, j0);
    const float d = at(i1, j1);
    const float top = static_cast<float>(a + (b - a) * tx);
    const float bottom = static_cast<float>(c + (d - c) * tx);
    return static_cast<float>(top + (bottom - top) * ty);
}

// ---------------------------------------------------------------------------
// netCDF classic (CDF-1) reader
//
// The NCSS endpoint answers with a single-variable CDF-1 file: a header of dims,
// global attributes and variables, followed by the raw arrays.  Linking a
// netCDF library for one array is not worth it, so the header is parsed here:
// magic, numrecs, dim list, attribute list, variable list, each name and value
// block padded to four bytes.  The array is then read straight from its `begin`
// offset.  Anything that is not CDF-1 is rejected rather than guessed at.
struct CdfVariable {
    std::string name;
    std::vector<uint32_t> dimids;
    uint32_t type = 0;
    uint32_t vsize = 0;
    uint32_t begin = 0;
};

struct CdfHeader {
    std::vector<uint32_t> dims;
    std::vector<CdfVariable> vars;
};

uint32_t cdf_be32(const uint8_t *p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

size_t cdf_pad4(size_t n) { return (n + 3u) & ~static_cast<size_t>(3u); }

bool cdf_read_u32(const std::vector<uint8_t> &body, size_t &p, uint32_t &out) {
    if (p + 4 > body.size()) return false;
    out = cdf_be32(body.data() + p);
    p += 4;
    return true;
}

bool cdf_read_name(const std::vector<uint8_t> &body, size_t &p, std::string &out) {
    uint32_t length = 0;
    if (!cdf_read_u32(body, p, length)) return false;
    if (length > body.size() || p + length > body.size()) return false;
    out.assign(reinterpret_cast<const char *>(body.data() + p), length);
    p += cdf_pad4(length);
    return p <= body.size();
}

// An attribute list: NC_ATTRIBUTE (12) and a count, or NC_ABSENT (0).
bool cdf_skip_attrs(const std::vector<uint8_t> &body, size_t &p) {
    uint32_t tag = 0;
    if (!cdf_read_u32(body, p, tag)) return false;
    if (tag == 0) return true;
    if (tag != 12) return false;
    uint32_t count = 0;
    if (!cdf_read_u32(body, p, count)) return false;
    for (uint32_t i = 0; i < count; ++i) {
        std::string name;
        if (!cdf_read_name(body, p, name)) return false;
        uint32_t type = 0;
        uint32_t nelems = 0;
        if (!cdf_read_u32(body, p, type) || !cdf_read_u32(body, p, nelems)) return false;
        size_t unit = 0;
        switch (type) {
            case 1:  // NC_BYTE
            case 2: unit = 1; break;  // NC_CHAR
            case 3: unit = 2; break;  // NC_SHORT
            case 4: unit = 4; break;  // NC_INT
            case 5: unit = 4; break;  // NC_FLOAT
            case 6: unit = 8; break;  // NC_DOUBLE
            default: return false;
        }
        const size_t bytes = unit * static_cast<size_t>(nelems);
        if (p + bytes > body.size()) return false;
        p += cdf_pad4(bytes);
    }
    return p <= body.size();
}

bool cdf_parse_header(const std::vector<uint8_t> &body, CdfHeader &header) {
    if (body.size() < 8) return false;
    if (body[0] != 'C' || body[1] != 'D' || body[2] != 'F' || body[3] != 1) return false;
    size_t p = 4;
    uint32_t numrecs = 0;  // the temperature field is not a record variable
    if (!cdf_read_u32(body, p, numrecs)) return false;
    (void)numrecs;
    uint32_t tag = 0;
    if (!cdf_read_u32(body, p, tag)) return false;
    if (tag != 10) return false;  // NC_DIMENSION; a field always has dims
    uint32_t count = 0;
    if (!cdf_read_u32(body, p, count)) return false;
    if (count > 64) return false;
    for (uint32_t i = 0; i < count; ++i) {
        std::string name;
        uint32_t length = 0;
        if (!cdf_read_name(body, p, name)) return false;
        if (!cdf_read_u32(body, p, length)) return false;
        header.dims.push_back(length);
    }
    if (!cdf_skip_attrs(body, p)) return false;
    if (!cdf_read_u32(body, p, tag)) return false;
    if (tag != 11) return false;  // NC_VARIABLE
    if (!cdf_read_u32(body, p, count)) return false;
    if (count > 256) return false;
    for (uint32_t i = 0; i < count; ++i) {
        CdfVariable var;
        uint32_t ndims = 0;
        if (!cdf_read_name(body, p, var.name)) return false;
        if (!cdf_read_u32(body, p, ndims)) return false;
        if (ndims > 8) return false;
        for (uint32_t d = 0; d < ndims; ++d) {
            uint32_t id = 0;
            if (!cdf_read_u32(body, p, id)) return false;
            var.dimids.push_back(id);
        }
        if (!cdf_skip_attrs(body, p)) return false;
        if (!cdf_read_u32(body, p, var.type) || !cdf_read_u32(body, p, var.vsize) ||
            !cdf_read_u32(body, p, var.begin)) {
            return false;
        }
        header.vars.push_back(std::move(var));
    }
    return true;
}

// One array out of the file, as floats.  `expected` is the element count the
// caller needs, so a different variable shape is refused instead of read.
bool cdf_read_float_field(const std::vector<uint8_t> &body, const CdfHeader &header,
                          const char *name, size_t expected, std::vector<float> &out) {
    const CdfVariable *var = nullptr;
    for (const CdfVariable &candidate : header.vars) {
        if (candidate.name == name) {
            var = &candidate;
            break;
        }
    }
    if (!var) return false;
    size_t count = 1;
    for (uint32_t id : var->dimids) {
        if (id >= header.dims.size()) return false;
        count *= header.dims[id];
    }
    if (count != expected) return false;
    const size_t unit = var->type == 5 ? 4u : (var->type == 6 ? 8u : 0u);
    if (unit == 0) return false;
    if (static_cast<size_t>(var->begin) + count * unit > body.size()) return false;
    const uint8_t *src = body.data() + var->begin;
    out.resize(count);
    if (unit == 4) {
        for (size_t i = 0; i < count; ++i) {
            const uint32_t bits = cdf_be32(src + i * 4);
            std::memcpy(&out[i], &bits, sizeof(float));
        }
    } else {
        for (size_t i = 0; i < count; ++i) {
            const uint64_t bits = (static_cast<uint64_t>(cdf_be32(src + i * 8)) << 32) |
                                  cdf_be32(src + i * 8 + 4);
            double value = 0.0;
            std::memcpy(&value, &bits, sizeof(value));
            out[i] = static_cast<float>(value);
        }
    }
    return true;
}

// The most recent 3-hourly GFS valid time at or before now, in the shape NCSS
// wants: "YYYY-MM-DDTHH:00:00Z".
std::string ncss_valid_time_iso(double now) {
    constexpr int64_t kStep = 3 * 3600;
    const int64_t valid = static_cast<int64_t>(std::floor(now / static_cast<double>(kStep))) * kStep;
    const UtcTime t = utc_from_unix(valid);
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%04d-%02u-%02uT%02u:00:00Z", t.year, t.month, t.day,
                  t.hour);
    return buffer;
}


}  // namespace


// The lat/lon rectangle that is actually on screen.  The renderer's own ground
// box pads for the tile pipeline and extends grazing rays past the horizon, so
// at altitude it can be several times wider than the visible ground; a weather
// grid sized from it ends up either needlessly coarse or, once it spans nearly
// the whole planet, half covered.  This version intersects the camera's real
// rays and clamps a grazing ray at the horizon point along its azimuth.
struct ViewBox {
    double lat_s = -85, lat_n = 85, lon_w = -180, lon_e = 180;
    bool ok = false;
};

ViewBox visible_ground_box(const Camera &camera) {
    ViewBox box;
    const Vec3 o = camera.eye;
    const double ox = o.x, oy = o.y, oz = o.z;
    const double c = ox * ox + oy * oy + oz * oz - kEarthRadius * kEarthRadius;
    const Vec3 focus = latlon_to_unit(camera.lat, camera.lon);
    const double fx = focus.x, fy = focus.y, fz = focus.z;
    const double eye_len = std::max(static_cast<double>(o.length()), kEarthRadius);
    const double horizon = std::acos(std::clamp(kEarthRadius / eye_len, -1.0, 1.0));
    const double horizon_sin = std::sin(horizon);
    const double horizon_cos = std::cos(horizon);
    double min_lat = 90, max_lat = -90, min_rel = 180, max_rel = -180;
    bool any = false;
    // A 5x5 grid over a slightly padded screen: the corners are the extremes,
    // the interior samples catch a limb that bulges past the corner rays.
    const float ndc[] = {-1.04f, -0.5f, 0.0f, 0.5f, 1.04f};
    for (float ny : ndc) {
        for (float nx : ndc) {
            const Vec3 d = camera.ray_direction(nx, ny);
            const double b = ox * d.x + oy * d.y + oz * d.z;
            const double disc = b * b - c;
            Vec3 hit;
            if (disc >= 0.0) {
                const double t = -b - std::sqrt(std::max(0.0, disc));
                if (t <= 0.0) continue;
                hit = Vec3(ox + d.x * t, oy + d.y * t, oz + d.z * t);
            } else {
                // Grazing past the limb: the horizon point along this azimuth.
                const double along = d.x * fx + d.y * fy + d.z * fz;
                Vec3 tangent(d.x - fx * along, d.y - fy * along, d.z - fz * along);
                const float length = tangent.length();
                if (length < 1e-5f) continue;
                tangent = tangent * (1.0f / length);
                hit = (focus * static_cast<float>(horizon_cos) +
                       tangent * static_cast<float>(horizon_sin)) *
                      static_cast<float>(kEarthRadius);
            }
            const double length = hit.length();
            if (length < 1.0) continue;
            const double lat = std::asin(std::clamp(static_cast<double>(hit.z) / length, -1.0, 1.0)) /
                               0.017453292519943295;
            const double lon = std::atan2(hit.y, hit.x) / 0.017453292519943295;
            const double rel = wrap_longitude(lon - camera.lon);
            min_lat = std::min(min_lat, lat);
            max_lat = std::max(max_lat, lat);
            min_rel = std::min(min_rel, rel);
            max_rel = std::max(max_rel, rel);
            any = true;
        }
    }
    if (!any) return box;
    // A small margin so the field never ends exactly on the screen edge.
    const double pad_lat = std::max(0.4, (max_lat - min_lat) * 0.10);
    const double pad_lon = std::max(0.4, (max_rel - min_rel) * 0.10);
    box.lat_s = std::max(-89.0, min_lat - pad_lat);
    box.lat_n = std::min(89.0, max_lat + pad_lat);
    box.lon_w = min_rel - pad_lon;
    box.lon_e = max_rel + pad_lon;
    box.ok = true;
    return box;
}

std::string trim(const std::string &value) {
    size_t start = 0, end = value.size();
    while (start < end && (value[start] == ' ' || value[start] == '\t' || value[start] == '\r' ||
                           value[start] == '\n'))
        ++start;
    while (end > start && (value[end - 1] == ' ' || value[end - 1] == '\t' ||
                           value[end - 1] == '\r' || value[end - 1] == '\n'))
        --end;
    return value.substr(start, end - start);
}

double number_or(const Json &object, const char *key, double fallback) {
    const Json *value = object.find(key);
    if (!value) return fallback;
    if (value->is_number()) return value->as_number();
    if (value->is_string()) {
        const std::string &text = value->as_string();
        if (text.empty()) return fallback;
        return std::strtod(text.c_str(), nullptr);
    }
    return fallback;
}

std::string string_or(const Json &object, const char *key, const std::string &fallback = "") {
    const Json *value = object.find(key);
    return value && value->is_string() ? value->as_string() : fallback;
}

double parse_iso_local(const std::string &text, int utc_offset_seconds) {
    if (text.size() < 16) return 0;
    std::tm tm{};
    if (std::sscanf(text.c_str(), "%d-%d-%dT%d:%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
                    &tm.tm_hour, &tm.tm_min) < 5)
        return 0;
    return static_cast<double>(unix_from_utc(tm.tm_year, static_cast<unsigned>(tm.tm_mon),
                                             static_cast<unsigned>(tm.tm_mday),
                                             static_cast<unsigned>(tm.tm_hour),
                                             static_cast<unsigned>(tm.tm_min), 0)) -
           utc_offset_seconds;
}

std::string format_epoch(double unix_time) {
    const UtcTime utc = utc_from_unix(static_cast<int64_t>(unix_time));
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%04d-%02u-%02u", utc.year, utc.month, utc.day);
    return buffer;
}

std::string classify_cyclone(double wind_kt, const std::string &fallback) {
    if (wind_kt >= 137) return "Category 5";
    if (wind_kt >= 113) return "Category 4";
    if (wind_kt >= 96) return "Category 3";
    if (wind_kt >= 83) return "Category 2";
    if (wind_kt >= 64) return "Category 1";
    if (wind_kt >= 34) return "Tropical storm";
    if (wind_kt > 0) return "Tropical depression";
    return fallback;
}

}  // namespace

bool DataHub::init(const std::string &asset_dir, const std::string &data_dir,
                   const std::string &ca_path, Settings *settings) {
    asset_dir_ = asset_dir;
    data_dir_ = data_dir;
    settings_ = settings;
    if (!places_.load(asset_dir)) return false;
    if (!net_.init(data_dir, ca_path, 8)) return false;
    // /app0/assets -> /app0/tilepack (and ./assets -> ./tilepack on a desktop).
    {
        std::string root = asset_dir;
        const std::string suffix = "/assets";
        if (root.size() > suffix.size() &&
            root.compare(root.size() - suffix.size(), suffix.size(), suffix) == 0)
            root.resize(root.size() - suffix.size());
        else if (root == "assets")
            root = ".";
        net_.set_pack_root(root + "/tilepack");
    }
    load_satellites(asset_dir);
    grid_.reset();
    return true;
}

void DataHub::shutdown() { net_.shutdown(); }

void DataHub::set_home(double lat, double lon) {
    if (!settings_) return;
    settings_->home_lat = lat;
    settings_->home_lon = lon;
    request_point(lat, lon, settings_->home_name);
}

double DataHub::weather_interval(double base) const {
    if (settings_ && settings_->data_saver) base *= 2.0;
    return base;
}

void DataHub::load_satellites(const std::string &asset_dir) {
    satellites_.clear();
    std::string tle_text;
    if (!read_text_file(asset_dir + "/satellites.tle", tle_text)) {
        std::fprintf(stderr, "[hub] no satellites.tle\n");
        return;
    }
    std::vector<std::string> lines;
    for (auto &line : split_lines(tle_text)) {
        line = trim(line);
        if (!line.empty()) lines.push_back(std::move(line));
    }
    std::unordered_map<int, std::pair<std::string, std::string>> satcat;
    std::string cat_text;
    if (read_text_file(asset_dir + "/satcat.tsv", cat_text)) {
        const auto cat_lines = split_lines(cat_text);
        for (size_t line_index = 1; line_index < cat_lines.size(); ++line_index) {
            if (cat_lines[line_index].empty()) continue;
            const auto fields = split_tabs(cat_lines[line_index]);
            if (fields.size() < 11) continue;
            const int norad = std::atoi(fields[0].c_str());
            satcat[norad] = {fields[2], fields[3]};  // owner, launch
        }
    }

    for (size_t i = 0; i + 2 < lines.size(); i += 3) {
        const std::string &name = lines[i];
        const std::string &line1 = lines[i + 1];
        const std::string &line2 = lines[i + 2];
        if (line1.size() < 20 || line1[0] != '1' || line2.size() < 20 || line2[0] != '2') continue;
        Satellite satellite;
        satellite.name = name;
        satellite.norad = std::atoi(line1.substr(2, 5).c_str());
        char l1[80] = {0};
        char l2[80] = {0};
        std::strncpy(l1, line1.c_str(), sizeof(l1) - 1);
        std::strncpy(l2, line2.c_str(), sizeof(l2) - 1);
        parseLines(&satellite.tle, l1, l2);
        satellite.has_tle = satellite.tle.sgp4Error == 0;
        const auto cat = satcat.find(satellite.norad);
        if (cat != satcat.end()) {
            satellite.owner_code = cat->second.first;
            satellite.launch_date = cat->second.second;
        }
        satellite.country = owner_country(satellite.owner_code);
        satellite.category = satellite_category(satellite.name, satellite.owner_code);
        satellite.inclination = satellite.tle.incDeg;
        satellite.period_minutes = satellite.tle.n > 0 ? 1440.0 / satellite.tle.n : 0;
        satellite.tle_epoch_unix = (satellite.tle.rec.jdsatepoch - 2440587.5) * 86400.0;
        if (satellite.tle_epoch_unix > tle_epoch_) tle_epoch_ = satellite.tle_epoch_unix;
        satellites_.push_back(std::move(satellite));
    }
    double earliest = 1e18;
    for (const auto &sat : satellites_) {
        if (sat.tle_epoch_unix > 0) earliest = std::min(earliest, sat.tle_epoch_unix);
    }
    satcat_loaded_ = !satcat.empty();
    selected_satellite_index_ = 0;
    selected_satellite_ = satellites_.empty() ? nullptr : &satellites_[0];
    std::fprintf(stderr, "[hub] %zu satellites (TLE epoch %s)\n", satellites_.size(),
                 tle_epoch_ > 0 ? format_epoch(tle_epoch_).c_str() : "unknown");
    (void)earliest;
}

std::string DataHub::owner_country(const std::string &code) const {
    if (code == "US") return "United States";
    if (code == "CIS" || code == "RU") return "Russia";
    if (code == "PRC" || code == "CN") return "China";
    if (code == "ESA") return "Europe (ESA)";
    if (code == "FR") return "France";
    if (code == "GER" || code == "DE") return "Germany";
    if (code == "IT") return "Italy";
    if (code == "JPN" || code == "JP") return "Japan";
    if (code == "IND" || code == "IN") return "India";
    if (code == "CAN" || code == "CA") return "Canada";
    if (code == "AUS" || code == "AU") return "Australia";
    if (code == "UK" || code == "GB") return "United Kingdom";
    if (code == "SKOR" || code == "KR") return "South Korea";
    if (code == "ISRA" || code == "IL") return "Israel";
    if (code == "BRAZ" || code == "BR") return "Brazil";
    if (code == "MEX" || code == "MX") return "Mexico";
    if (code == "SPAIN" || code == "ES") return "Spain";
    if (code == "NETH" || code == "NL") return "Netherlands";
    if (code == "SWED" || code == "SE") return "Sweden";
    if (code == "NOR" || code == "NO") return "Norway";
    if (code == "DEN" || code == "DK") return "Denmark";
    if (code == "FIN" || code == "FI") return "Finland";
    if (code == "POL" || code == "PL") return "Poland";
    if (code == "TUR" || code == "TR") return "Türkiye";
    if (code == "SAUD" || code == "SA") return "Saudi Arabia";
    if (code == "UAE") return "United Arab Emirates";
    if (code == "EGYPT" || code == "EG") return "Egypt";
    if (code == "PAKI" || code == "PK") return "Pakistan";
    if (code == "BANG" || code == "BD") return "Bangladesh";
    if (code == "THAI" || code == "TH") return "Thailand";
    if (code == "MAL" || code == "MY") return "Malaysia";
    if (code == "INDO" || code == "ID") return "Indonesia";
    if (code == "PHIL" || code == "PH") return "Philippines";
    if (code == "VIET" || code == "VN") return "Vietnam";
    if (code == "TAIWAN" || code == "TW") return "Taiwan";
    if (code == "SING" || code == "SG") return "Singapore";
    if (code == "NZ") return "New Zealand";
    if (code == "ARGN" || code == "AR") return "Argentina";
    if (code == "CHLE" || code == "CL") return "Chile";
    if (code == "COL" || code == "CO") return "Colombia";
    if (code == "SAFR" || code == "ZA") return "South Africa";
    return code.empty() ? "Unknown" : code;
}

std::string DataHub::satellite_category(const std::string &name, const std::string &owner) const {
    const std::string upper = lower_ascii(name);
    if (upper.find("iss") != std::string::npos || upper.find("zarya") != std::string::npos ||
        upper.find("tianhe") != std::string::npos || upper.find("css") != std::string::npos ||
        upper.find("tiangong") != std::string::npos || upper.find("station") != std::string::npos)
        return "Station";
    if (upper.find("noaa") != std::string::npos || upper.find("metop") != std::string::npos ||
        upper.find("goes") != std::string::npos || upper.find("himawari") != std::string::npos ||
        upper.find("fengyun") != std::string::npos || upper.find("fy-") != std::string::npos ||
        upper.find("meteor") != std::string::npos || upper.find("dmsp") != std::string::npos ||
        upper.find("suomi") != std::string::npos || upper.find("jpss") != std::string::npos ||
        upper.find("elektro") != std::string::npos || upper.find("insat") != std::string::npos)
        return "Weather";
    if (upper.find("gps") != std::string::npos || upper.find("navstar") != std::string::npos ||
        upper.find("glonass") != std::string::npos || upper.find("galileo") != std::string::npos ||
        upper.find("beidou") != std::string::npos || upper.find("irnss") != std::string::npos ||
        upper.find("qzss") != std::string::npos || upper.find("gsat") != std::string::npos)
        return "Navigation";
    if (upper.find("hubble") != std::string::npos || upper.find("hst") != std::string::npos ||
        upper.find("swift") != std::string::npos || upper.find("fermi") != std::string::npos ||
        upper.find("chandra") != std::string::npos || upper.find("xmm") != std::string::npos ||
        upper.find("gaia") != std::string::npos || upper.find("tess") != std::string::npos ||
        upper.find("cheops") != std::string::npos || upper.find("JWST") != std::string::npos)
        return "Science";
    if (owner == "ESA") return "Science";
    return "Other";
}

void DataHub::compute_satellite(Satellite &satellite, double now, double home_lat, double home_lon,
                                const SkyState &sky) {
    if (!satellite.has_tle) return;
    double r[3] = {0, 0, 0};
    double v[3] = {0, 0, 0};
    const long millis = static_cast<long>(now * 1000.0);
    getRVForDate(&satellite.tle, millis, r, v);
    if (satellite.tle.sgp4Error != 0) {
        satellite.has_tle = false;
        return;
    }
    const double g = sky.gmst;
    const double c = std::cos(g), s = std::sin(g);
    const double ex = c * r[0] + s * r[1];
    const double ey = -s * r[0] + c * r[1];
    const double ez = r[2];
    const double radius_km = std::sqrt(ex * ex + ey * ey + ez * ez);
    satellite.ecef = Vec3(static_cast<float>(ex * 1000.0), static_cast<float>(ey * 1000.0),
                          static_cast<float>(ez * 1000.0));
    satellite.lat = std::asin(clamp(ez / std::max(1e-6, radius_km), -1.0, 1.0)) / kDeg;
    satellite.lon = std::atan2(ey, ex) / kDeg;
    satellite.altitude_km = radius_km - kEarthRadius / 1000.0;
    satellite.velocity_km_s = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (satellite.altitude_km < -100.0 || satellite.altitude_km > 60000.0 ||
        satellite.velocity_km_s < 0.4 || satellite.velocity_km_s > 15.0) {
        satellite.has_tle = false;
        return;
    }
    satellite.orbit_class = satellite.altitude_km < 2000 ? "LEO"
                            : satellite.altitude_km > 30000 ? "GEO / high"
                                                             : "MEO";
    // Cylindrical Earth-shadow model for the terminator state.
    const double sun_dot = r[0] * sky.sun_eci.x + r[1] * sky.sun_eci.y + r[2] * sky.sun_eci.z;
    const double px = r[0] - sky.sun_eci.x * sun_dot;
    const double py = r[1] - sky.sun_eci.y * sun_dot;
    const double pz = r[2] - sky.sun_eci.z * sun_dot;
    satellite.sunlit = sun_dot > 0 || std::sqrt(px * px + py * py + pz * pz) > kEarthRadius / 1000.0;

    const Vec3 up = latlon_to_unit(home_lat, home_lon);
    const Vec3 home = up * static_cast<float>(kEarthRadius);
    const Vec3 delta = satellite.ecef - home;
    const float range = std::max(1.0f, delta.length());
    satellite.range_home_km = range / 1000.0;
    satellite.elevation_home =
        std::asin(clamp(static_cast<double>(delta.dot(up) / range), -1.0, 1.0)) / kDeg;
    Vec3 east = Vec3(0, 0, 1).cross(up).normalized();
    if (east.length() < 0.1f) east = Vec3(0, 1, 0);
    const Vec3 north = up.cross(east).normalized();
    satellite.azimuth_home = std::atan2(delta.dot(east), delta.dot(north)) / kDeg;
    satellite.overhead = satellite.elevation_home > 10.0;
    satellite.above_city.clear();
    satellite.above_country.clear();
    double distance = 0;
    const City *city = places_.nearest(satellite.lat, satellite.lon, 4.0, &distance);
    if (city && distance < 4.5) {
        satellite.above_city = city->name;
        satellite.above_country = city->country;
    }
}

void DataHub::compute_satellites(double now) {
    if (satellites_.empty()) return;
    // Orbital propagation needs UTC, not the frame timer.  Nimbus' timers use
    // monotonic time; only the SGP4 math needs wall-clock Unix seconds.
    const double unix_now = platform::wall_seconds();
    const SkyState sky = compute_sky(unix_now);
    const double home_lat = settings_ ? settings_->home_lat : 0.0;
    const double home_lon = settings_ ? settings_->home_lon : 0.0;
    for (auto &satellite : satellites_) compute_satellite(satellite, unix_now, home_lat, home_lon, sky);
    (void)now;
    std::sort(satellites_.begin(), satellites_.end(), [](const Satellite &a, const Satellite &b) {
        if (a.overhead != b.overhead) return a.overhead;
        if (a.elevation_home != b.elevation_home) return a.elevation_home > b.elevation_home;
        return a.name < b.name;
    });
    if (selected_satellite_index_ >= static_cast<int>(satellites_.size()))
        selected_satellite_index_ = 0;
    selected_satellite_ = satellites_.empty() ? nullptr : &satellites_[selected_satellite_index_];
}

void DataHub::select_satellite(int index) {
    if (satellites_.empty()) return;
    const int count = static_cast<int>(satellites_.size());
    selected_satellite_index_ = ((index % count) + count) % count;
    selected_satellite_ = &satellites_[selected_satellite_index_];
    orbit_cache_.clear();
    orbit_cache_sat_ = -1;
}

void DataHub::refresh_satellites(double now) { compute_satellites(now); }

std::vector<Vec3> DataHub::orbit_path(int satellite_index, double now, int samples) {
    if (satellite_index < 0 || satellite_index >= static_cast<int>(satellites_.size())) return {};
    if (orbit_cache_sat_ == satellite_index && std::fabs(orbit_cache_time_ - now) < 20.0 &&
        !orbit_cache_.empty())
        return orbit_cache_;
    const Satellite &sat = satellites_[satellite_index];
    if (!sat.has_tle) return {};
    TLE tle = sat.tle;
    std::vector<Vec3> points;
    points.reserve(static_cast<size_t>(samples));
    const double start = now - 45.0 * 60.0;
    const double step = 90.0 * 60.0 / std::max(2, samples - 1);
    for (int i = 0; i < samples; ++i) {
        const double t = start + step * i;
        double r[3] = {0, 0, 0}, v[3] = {0, 0, 0};
        getRVForDate(&tle, static_cast<long>(t * 1000.0), r, v);
        if (tle.sgp4Error != 0) continue;
        const SkyState sky = compute_sky(t);
        const double c = std::cos(sky.gmst), s = std::sin(sky.gmst);
        const double ex = c * r[0] + s * r[1];
        const double ey = -s * r[0] + c * r[1];
        const double ez = r[2];
        const double len = std::sqrt(ex * ex + ey * ey + ez * ez);
        if (len < 1) continue;
        points.push_back(Vec3(static_cast<float>(ex / len * (kEarthRadius + std::max(0.0, (len - kEarthRadius / 1000.0) * 1000.0))),
                              static_cast<float>(ey / len * (kEarthRadius + std::max(0.0, (len - kEarthRadius / 1000.0) * 1000.0))),
                              static_cast<float>(ez / len * (kEarthRadius + std::max(0.0, (len - kEarthRadius / 1000.0) * 1000.0)))));
    }
    orbit_cache_ = points;
    orbit_cache_sat_ = satellite_index;
    orbit_cache_time_ = now;
    return points;
}

bool DataHub::selected_pass(double now, double &rise_unix, double &peak_unix, double &set_unix,
                            double &peak_elevation) const {
    if (!selected_satellite_ || !selected_satellite_->has_tle) return false;
    TLE tle = selected_satellite_->tle;
    const double home_lat = settings_ ? settings_->home_lat : 0.0;
    const double home_lon = settings_ ? settings_->home_lon : 0.0;
    const Vec3 up = latlon_to_unit(home_lat, home_lon);
    const Vec3 home = up * static_cast<float>(kEarthRadius);

    auto elevation_at = [&](double t) {
        double r[3] = {0, 0, 0}, v[3] = {0, 0, 0};
        getRVForDate(&tle, static_cast<long>(t * 1000.0), r, v);
        if (tle.sgp4Error != 0) return -90.0;
        const SkyState sky = compute_sky(t);
        const double c = std::cos(sky.gmst), s = std::sin(sky.gmst);
        const double ex = c * r[0] + s * r[1];
        const double ey = -s * r[0] + c * r[1];
        const Vec3 sat(static_cast<float>(ex * 1000.0), static_cast<float>(ey * 1000.0),
                       static_cast<float>(r[2] * 1000.0));
        const Vec3 delta = sat - home;
        return std::asin(clamp(static_cast<double>(delta.normalized().dot(up)), -1.0, 1.0)) / kDeg;
    };

    constexpr double step = 30.0;
    constexpr int steps = 24 * 120;
    double previous = elevation_at(now);
    bool rising = false;
    double rise = 0, best_time = 0, best = -90;
    int index = 0;
    if (previous >= 10.0) {
        // Skip the pass that is already in progress; "next pass" means the next
        // rise, not the current footprint.
        while (index < steps && elevation_at(now + index * step) >= 10.0) ++index;
        previous = elevation_at(now + index * step);
    }
    for (; index <= steps; ++index) {
        const double t = now + index * step;
        const double elevation = elevation_at(t);
        if (!rising) {
            if (previous < 10.0 && elevation >= 10.0) {
                rising = true;
                rise = t;
                best = elevation;
                best_time = t;
            }
        } else {
            if (elevation > best) {
                best = elevation;
                best_time = t;
            }
            if (elevation < 10.0) {
                rise_unix = rise;
                peak_unix = best_time;
                set_unix = t;
                peak_elevation = best;
                return best_time >= rise && t > best_time;
            }
        }
        previous = elevation;
    }
    return false;
}

std::string DataHub::tle_epoch_text() const {
    if (tle_epoch_ <= 0) return "unknown";
    return format_epoch(tle_epoch_);
}

void DataHub::request_point(double lat, double lon, const std::string &name) {
    point_lat_ = lat;
    point_lon_ = lon;
    request_point_name_ = name;
    point_next_ = 0;
    status_.point_loading = true;
    status_.point_error.clear();
}

void DataHub::request_flights(double lat, double lon, bool world) {
    request_lat_ = lat;
    request_lon_ = lon;
    world_flights_ = world;
    flights_next_ = 0;
}

void DataHub::request_weather_now() {
    // Clearing the cooldowns is not enough on its own: the grid gate also
    // requires the field to be half an hour old, so pressing Reload inside that
    // window used to do nothing at all.  Open a bounded force window instead —
    // it marks the field as wanted, drops the cached DAS and pressure
    // responses, and expires by itself, so a fetch that keeps failing cannot
    // turn this into a hot loop.
    const double now = platform::monotonic_seconds();
    weather_next_ = 0;
    gfs_next_ = 0;
    point_next_ = 0;
    weather_force_until_ = now + 180.0;
    diag::event("manual refresh: force window opened");
}

bool DataHub::weather_refreshing() const {
    // Derive this from what is actually in flight, not from a flag a failed
    // request can leave stuck: the old build showed "Updating..." forever
    // after one failed GFS fetch.
    if (gfs_stage_ != 0 || gfs_inflight_ > 0 || weather_inflight_ > 0 ||
        gfs_temp_inflight_ > 0 || gfs_pressure_inflight_ > 0 ||
        point_inflight_ > 0 || met_inflight_ > 0)
        return true;
    return platform::monotonic_seconds() < weather_force_until_;
}

void DataHub::request_cyclones_now() {
    cyclones_next_ = 0;
}

void DataHub::schedule(double now, int screen, bool online, gfx::EarthRenderer &earth,
                       const Camera &camera) {
    if (!online) return;
    // One probe of the GitHub releases feed every six hours.  It is a few kB of
    // JSON and the only outbound request that is not a data layer, so it is
    // parked at the lowest priority and never blocks a fetch.
    if (!version_inflight_ && now >= version_next_) {
        FetchRequest request;
        request.kind = FetchKind::VersionCheck;
        request.priority = 5;
        request.max_bytes = 256 * 1024;
        request.url = "https://api.github.com/repos/MasterShivnath007/earthritu-ps5/releases/latest";
        version_next_ = now + 21600.0;
        version_inflight_ = true;
        if (!net_.enqueue(std::move(request))) {
            // Nothing will come back for it, so clear the flag: the six-hour
            // cooldown above still keeps this off the per-frame path.
            version_inflight_ = false;
            diag::eventf("version check enqueue failed (offline or queue full)");
        }
    }
    // The field is global: one degree, whole planet.  It needs no region of
    // its own, so panning costs nothing and the layer always covers the Earth
    // instead of a patch around the camera.
    // A Reload opened this window: the field is fetched regardless of age, and
    // the cached responses are bypassed so the refresh actually reaches the
    // server.  The window is short, expires on its own, and the first fetch it
    // starts consumes it, so one press is one refresh instead of a loop.
    const bool forced = now < weather_force_until_;
    if (!forced) force_started_ = false;
    if (gfs_stage_ == 1 && gfs_inflight_ == 0 && now >= gfs_next_) {
        FetchRequest request;
        request.kind = FetchKind::WeatherGfs;
        request.priority = 84;
        request.url = std::string(kGfsBase) + ".das";
        request.cache_key = "gfs/das.txt";
        request.max_cache_age = forced ? 0.0 : 3600.0;
        request.max_bytes = 1024 * 1024;
        if (net_.enqueue(std::move(request))) {
            ++gfs_inflight_;
            gfs_next_ = now + 600.0;
        }
    }
    if (gfs_stage_ == 2 && gfs_inflight_ == 0 && now >= gfs_next_) {
        FetchRequest request;
        request.kind = FetchKind::WeatherGfsField;
        request.priority = 84;
        request.url = gfs_field_url();
        request.max_bytes = 16 * 1024 * 1024;
        // No cache key: this body is always fetched, so the force window has
        // nothing extra to bypass here.
        if (net_.enqueue(std::move(request))) {
            ++gfs_inflight_;
            gfs_next_ = now + 900.0;
        }
    }

    // Half an hour: the model cycle rolls a few times a day, so an hour-old
    // field was leaving the map visibly behind after a cycle change.
    const bool stale = !grid_.valid || now - weather_fetched_at_ > 1800.0;
    if ((weather_wanted_ || forced) && weather_inflight_ == 0 && gfs_inflight_ == 0 &&
        met_inflight_ == 0 && gfs_stage_ == 0 && now >= weather_next_ &&
        (stale || (forced && !force_started_))) {
        if (forced) {
            diag::event("manual refresh: grid requested");
            force_started_ = true;
            status_.weather_loading = true;  // the Settings row must say so
        }
        // GFS first: one request covers the planet at one degree.  The point
        // based sources are the fallback when the THREDDS host is unreachable
        // or the model has not rolled a new cycle.
        if (now >= gfs_next_) {
            gfs_stage_ = 1;
            gfs_next_ = now;
        } else {
            start_lattice_fetch(now);
        }
    }

    if (point_inflight_ == 0 && now >= point_next_ && !request_point_name_.empty()) {
        point_next_ = now + weather_interval(600.0);
        char url[1024];
        std::snprintf(url, sizeof(url),
                      "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
                      "&current=temperature_2m,relative_humidity_2m,apparent_temperature,is_day,"
                      "precipitation,weather_code,cloud_cover,pressure_msl,wind_speed_10m,"
                      "wind_direction_10m,wind_gusts_10m"
                      "&hourly=temperature_2m,weather_code,precipitation_probability,wind_speed_10m"
                      "&forecast_hours=48&forecast_days=4"
                      "&daily=temperature_2m_max,temperature_2m_min,weather_code,"
                      "precipitation_probability_max,sunrise,sunset"
                      "&timezone=auto&wind_speed_unit=ms",
                      point_lat_, point_lon_);
        FetchRequest request;
        request.token = 0;
        request.kind = FetchKind::WeatherPoint;
        request.url = url;
        request.cache_key = "weather/point_" + std::to_string(static_cast<int>(point_lat_ * 10.0)) +
                            "_" + std::to_string(static_cast<int>(point_lon_ * 10.0)) + ".json";
        request.max_cache_age = 900.0;
        request.priority = 90;
        if (net_.enqueue(std::move(request))) {
            ++point_inflight_;
            status_.point_loading = true;
        }
    }

    if (screen == 1 && flights_inflight_ == 0 && now >= flights_next_) {
        flights_next_ = now + weather_interval(world_flights_ ? 600.0 : 30.0);
        FetchRequest request;
        request.kind = world_flights_ ? FetchKind::WorldFlights : FetchKind::Flights;
        request.priority = 85;
        request.max_bytes = 16 * 1024 * 1024;
        char url[512];
        if (world_flights_) {
            request.url = "https://opensky-network.org/api/states/all";
        } else {
            std::snprintf(url, sizeof(url), "https://api.adsb.lol/v2/point/%.3f/%.3f/250",
                          request_lat_, request_lon_);
            request.url = url;
        }
        if (net_.enqueue(std::move(request))) {
            ++flights_inflight_;
            status_.flights_loading = true;
            status_.flights_error.clear();
        }
    }

    if (cyclones_inflight_ == 0 && now >= cyclones_next_) {
        cyclones_next_ = now + weather_interval(1200.0);
        // A refresh replaces the active set.  If both sources fail, the UI
        // reports the outage rather than showing storms that have dissipated.
        cyclones_.clear();
        status_.cyclones_loading = true;
        status_.cyclones_error.clear();
        FetchRequest eonet;
        eonet.kind = FetchKind::Cyclones;
        eonet.token = 0;
        eonet.url = "https://eonet.gsfc.nasa.gov/api/v3/events?category=severeStorms&status=open&days=40";
        eonet.priority = 70;
        if (net_.enqueue(std::move(eonet))) ++cyclones_inflight_;
        FetchRequest nhc;
        nhc.kind = FetchKind::Cyclones;
        nhc.token = 1;
        nhc.url = "https://www.nhc.noaa.gov/CurrentStorms.json";
        nhc.priority = 71;
        if (net_.enqueue(std::move(nhc))) ++cyclones_inflight_;
    }
}

void DataHub::drain_network(double now, gfx::EarthRenderer &earth) {
    diag::ProfileScope scope("drain_network");
    // One deferred frame is consumed per rendered frame, so a queue that grows
    // faster than that keeps every entry resident - and each one is a full
    // 4096x2048 RGBA frame (8 MB after the upload-side halving, 32 MB before
    // it).  Bound the queue at two and keep the newest frames.
    auto defer_image = [this](PendingImage kind, std::vector<uint8_t> pixels, int width,
                              int height) {
        if (deferred_images_.size() >= 2) {
            deferred_images_.pop_front();
            diag::eventf("deferred image dropped (queue full)");
        }
        deferred_images_.push_back({kind, std::move(pixels), width, height});
    };
    FetchResult result;
    // Bounded delivery: eight decoded tiles is already 8 MB of pixels to hand
    // to the uploader (which itself takes at most two per frame).  A burst of
    // arrivals used to land in one frame and charge that frame the whole
    // deliver_tile cost.  Non-tile results are unaffected and still drain
    // completely; the remaining tiles stay in the queue for the next frame.
    int tile_deliveries = 0;
    while (net_.poll(result, tile_deliveries < 8)) {
        switch (result.kind) {
            case FetchKind::Tile:
                ++tile_deliveries;
                if (result.ok && !result.pixels.empty())
                    earth.deliver_tile(result.token, std::move(result.pixels), result.width, result.height);
                else
                    earth.fail_tile(result.token);
                break;
            case FetchKind::WeatherGrid:
                handle_weather_grid(result);
                break;
            case FetchKind::WeatherPoint:
                handle_weather_point(result);
                break;
            case FetchKind::WeatherMet:
                handle_weather_met(result);
                break;
            case FetchKind::WeatherGfs:
                handle_gfs_das(result);
                break;
            case FetchKind::WeatherGfsField:
                handle_gfs_field(result);
                break;
            case FetchKind::WeatherGfsCloud:
                handle_gfs_cloud(result, earth);
                break;
            case FetchKind::CurrentTemp:
                handle_current_temp(result, earth);
                break;
            case FetchKind::WeatherGfsPressure:
                handle_gfs_pressure(result, earth);
                break;
            case FetchKind::Flights:
                handle_flights(result, false);
                break;
            case FetchKind::WorldFlights:
                handle_flights(result, true);
                break;
            case FetchKind::Cyclones:
                handle_cyclones(result);
                break;
            case FetchKind::Geocode:
                handle_geocode(result);
                break;
            case FetchKind::VersionCheck:
                handle_version_check(result);
                break;
            case FetchKind::GisCloud:
                if (gis_inflight_ > 0) --gis_inflight_;
                if (result.ok && !result.pixels.empty()) {
                    defer_image(PendingImage::Cloud, std::move(result.pixels), result.width,
                                result.height);
                    status_.gis_updated = now;
                }
                break;
            case FetchKind::GisCloudWest:
                if (gis_inflight_ > 0) --gis_inflight_;
                if (result.ok && !result.pixels.empty()) {
                    defer_image(PendingImage::West, std::move(result.pixels), result.width,
                                result.height);
                    status_.gis_updated = now;
                }
                break;
            case FetchKind::GisCloudIodc:
                if (gis_inflight_ > 0) --gis_inflight_;
                if (result.ok && !result.pixels.empty()) {
                    defer_image(PendingImage::Iodc, std::move(result.pixels), result.width,
                                result.height);
                    status_.gis_updated = now;
                }
                break;
            case FetchKind::GisCloudMeteosat:
                if (gis_inflight_ > 0) --gis_inflight_;
                if (result.ok && !result.pixels.empty()) {
                    defer_image(PendingImage::Meteosat, std::move(result.pixels), result.width,
                                result.height);
                    status_.gis_updated = now;
                }
                break;
            case FetchKind::GisCloudHimawari:
                if (gis_inflight_ > 0) --gis_inflight_;
                if (result.ok && !result.pixels.empty()) {
                    defer_image(PendingImage::Himawari, std::move(result.pixels), result.width,
                                result.height);
                    status_.gis_updated = now;
                }
                break;
            case FetchKind::GisRain:
                if (gis_inflight_ > 0) --gis_inflight_;
                if (result.ok && !result.pixels.empty()) {
                    earth.set_rain_image(std::move(result.pixels), result.width, result.height);
                    status_.gis_updated = now;
                }
                break;
            default:
                break;
        }
        if (!result.ok && result.kind != FetchKind::Tile && result.kind != FetchKind::Cyclones &&
            result.kind != FetchKind::VersionCheck)
            status_.last_network_error = now;
    }
    if (grid_.complete()) {
        grid_.finalize();
        if (status_.weather_live && grid_.updated_unix != weather_uploaded_unix_) {
            earth.update_weather(grid_);
            earth.update_wind(grid_);
            weather_uploaded_unix_ = grid_.updated_unix;
        } else if (!status_.weather_live) {
            earth.update_weather(grid_);
            earth.update_wind(grid_);
            status_.weather_live = true;
            status_.weather_updated = now;
            weather_uploaded_unix_ = grid_.updated_unix;
        }
    }
}

void DataHub::search_places(const std::string &query) {
    std::string q;
    for (char c : query) {
        if (c != ' ' || (!q.empty() && q.back() != ' ')) q.push_back(c);
    }
    while (!q.empty() && q.back() == ' ') q.pop_back();
    if (q.empty()) {
        search_results_.clear();
        search_loading_ = false;
        search_error_.clear();
        return;
    }
    std::string encoded;
    for (unsigned char c : q) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            encoded.push_back(static_cast<char>(c));
        } else {
            char hex[4];
            std::snprintf(hex, sizeof(hex), "%%%02X", c);
            encoded += hex;
        }
    }
    search_loading_ = true;
    search_error_.clear();
    FetchRequest request;
    request.token = ++search_token_;
    request.kind = FetchKind::Geocode;
    request.url = "https://geocoding-api.open-meteo.com/v1/search?name=" + encoded +
                  "&count=8&language=en&format=json";
    request.priority = 95;
    request.max_bytes = 512 * 1024;
    request.max_cache_age = 600.0;
    const bool queued = net_.enqueue(std::move(request));
    std::fprintf(stderr, "[geocode] query=%s queued=%d online=%d\n", q.c_str(),
                 static_cast<int>(queued), static_cast<int>(net_.online()));
    if (!queued) search_loading_ = false;
}

void DataHub::handle_geocode(FetchResult &result) {
    search_loading_ = false;
    if (!result.ok) {
        search_error_ = result.error;
        std::fprintf(stderr, "[geocode] error: %s\n", result.error.c_str());
        return;
    }
    Json root;
    std::string error;
    if (!parse_json(std::string_view(reinterpret_cast<char *>(result.body.data()),
                                     result.body.size()),
                    root, error)) {
        search_error_ = error;
        return;
    }
    search_results_.clear();
    const Json *results = root.find("results");
    if (!results || !results->is_array()) return;
    for (size_t i = 0; i < results->size() && search_results_.size() < 8; ++i) {
        const Json &item = (*results)[i];
        SearchPlace place;
        place.name = item.get("name").string_or("");
        place.admin = item.get("admin1").string_or("");
        place.country = item.get("country").string_or("");
        place.lat = item.get("latitude").as_number();
        place.lon = item.get("longitude").as_number();
        place.population = item.get("population").as_int();
        if (!place.name.empty()) search_results_.push_back(std::move(place));
    }
    std::fprintf(stderr, "[geocode] %zu results\n", search_results_.size());
}

void DataHub::handle_version_check(FetchResult &result) {
    version_inflight_ = false;
    version_check_.checked = true;
    version_check_.checked_at = platform::monotonic_seconds();
    if (!result.ok) {
        version_check_.available = false;
        version_check_.error = result.error.empty()
                                   ? "http " + std::to_string(result.http_status)
                                   : result.error;
        diag::eventf("version check failed: status=%d error=%s", result.http_status,
                     version_check_.error.c_str());
        return;
    }
    Json root;
    std::string error;
    if (!parse_json(std::string_view(reinterpret_cast<const char *>(result.body.data()),
                                     result.body.size()),
                    root, error)) {
        version_check_.available = false;
        version_check_.error = "bad json: " + error;
        diag::eventf("version check parse failed: status=%d error=%s", result.http_status,
                     error.c_str());
        return;
    }
    // GitHub's "latest" payload: tag_name is the release tag, html_url the page.
    const std::string tag = root.get("tag_name").string_or("");
    const std::string html = root.get("html_url").string_or("");
    std::string latest;
    const bool newer = version_is_newer(tag, kAppVersion, latest);
    version_check_.latest = latest;
    version_check_.url = html.empty() ? "https://github.com/MasterShivnath007/earthritu-ps5/releases"
                                      : html;
    version_check_.available = newer;
    if (newer) {
        version_check_.error.clear();
    } else if (latest.empty()) {
        version_check_.error = "tag '" + tag + "' has no version triple";
    } else {
        version_check_.error = "remote " + latest + " is not newer than " + kAppVersion;
    }
    diag::eventf("version check ok: status=%d tag=%s latest=%s available=%d url=%s",
                 result.http_status, tag.c_str(), version_check_.latest.c_str(),
                 static_cast<int>(version_check_.available), version_check_.url.c_str());
}


std::string DataHub::gfs_field_url() const {
    auto encode = [](const std::string &raw) {
        std::string out;
        out.reserve(raw.size() + 24);
        for (char c : raw) {
            if (c == '[') out += "%5B";
            else if (c == ']') out += "%5D";
            else out += c;
        }
        return out;
    };
    const std::string t =
        "[" + std::to_string(gfs_index_) + ":1:" + std::to_string(gfs_index_) + "]";
    const std::string g = "[0:4:720][0:4:1436]";  // 1 degree: 181 x 360 samples
    std::string query;
    query += "Temperature_height_above_ground" + t + "[0:1:0]" + g + ",";
    // Mean sea-level pressure, not surface pressure: surface pressure over the
    // Tibetan plateau is ~560 hPa and produced the holes and the nonsense.
    query += "Pressure_reduced_to_MSL_msl" + t + g + ",";
    query += "Precipitation_rate_surface" + t + g + ",";
    query += "u-component_of_wind_height_above_ground" + t + "[0:1:0]" + g + ",";
    query += "v-component_of_wind_height_above_ground" + t + "[0:1:0]" + g + ",";
    const std::string tc = "[" + std::to_string(gfs_cloud_index_) + ":1:" +
                           std::to_string(gfs_cloud_index_) + "]";
    query += "Total_cloud_cover_entire_atmosphere_Mixed_intervals_Average" + tc + g;
    return std::string(kGfsBase) + ".ascii?" + encode(query);
}

std::string DataHub::gfs_cloud_url() const {
    // The cloud field at the model's own 0.25 degree resolution: four times the
    // detail of the 1 degree grid the rest of the weather uses, which is what
    // makes the cloud layer read as cloud rather than as a smooth veil.
    auto encode = [](const std::string &raw) {
        std::string out;
        out.reserve(raw.size() + 24);
        for (char c : raw) {
            if (c == '[') out += "%5B";
            else if (c == ']') out += "%5D";
            else out += c;
        }
        return out;
    };
    const std::string tc = "[" + std::to_string(gfs_cloud_index_) + ":1:" +
                           std::to_string(gfs_cloud_index_) + "]";
    const std::string query =
        "Total_cloud_cover_entire_atmosphere_Mixed_intervals_Average" + tc +
        "[0:1:720][0:1:1439]";
    return std::string(kGfsBase) + ".ascii?" + encode(query);
}

std::string DataHub::current_temp_url() {
    // The NCSS endpoint serves the current run as a NetCDF file.  The OPeNDAP
    // "Best" aggregation (kGfsBase) the other fields still use was answering
    // with a run from 30 November on 7 December, which made the whole of India
    // read flat and cool.  One frame, one 2 m level, the full globe.
    current_temp_time_ = ncss_valid_time_iso(platform::wall_seconds());
    return "https://thredds.ucar.edu/thredds/ncss/grid/grib/NCEP/GFS/Global_0p25deg/TwoD"
           "?var=Temperature_height_above_ground&time_start=" +
           current_temp_time_ + "&time_end=" + current_temp_time_ +
           "&vertCoord=2&north=90&south=-90&west=-180&east=180&horizStride=1&accept=netcdf";
}

std::string DataHub::gfs_pressure_url() const {
    auto encode = [](const std::string &raw) {
        std::string out;
        out.reserve(raw.size() + 24);
        for (char c : raw) {
            if (c == '[') out += "%5B";
            else if (c == ']') out += "%5D";
            else out += c;
        }
        return out;
    };
    const std::string t = "[" + std::to_string(gfs_index_) + ":1:" + std::to_string(gfs_index_) + "]";
    const std::string query = "Pressure_reduced_to_MSL_msl" + t + "[0:1:720][0:1:1439]";
    return std::string(kGfsBase) + ".ascii?" + encode(query);
}

void DataHub::handle_gfs_das(FetchResult &result) {
    if (gfs_inflight_ > 0) --gfs_inflight_;
    const double now = platform::monotonic_seconds();
    if (!result.ok) {
        gfs_stage_ = 0;
        gfs_next_ = now + 300.0;
        status_.weather_error = result.error;
        start_lattice_fetch(now);
        return;
    }
    const std::string text(result.body.begin(), result.body.end());
    // Each time axis carries its own units string: read the epoch of both and
    // give every field the index that belongs to its own axis.  Using time1's
    // index for a time2 field silently returns the wrong hour.
    auto axis_epoch = [&](const char *axis) {
        double value = 0;
        const size_t block = text.find(std::string(axis) + " {");
        if (block == std::string::npos) return 0.0;
        const size_t units = text.find("String units \"", block);
        if (units == std::string::npos || units > block + 400) return 0.0;
        const size_t since = text.find("since ", units);
        if (since == std::string::npos) return 0.0;
        int year = 0, month = 0, day = 0, hour = 0, minute = 0;
        if (std::sscanf(text.c_str() + since + 6, "%d-%d-%dT%d:%d", &year, &month, &day, &hour,
                        &minute) != 5) {
            return 0.0;
        }
        return static_cast<double>(days_from_civil(year, month, day)) * 86400.0 + hour * 3600.0 +
               minute * 60.0;
    };
    double epoch = 0;
    const size_t block = text.find("time1 {");
    if (block != std::string::npos) {
        const size_t units = text.find("String units \"", block);
        if (units != std::string::npos && units < block + 400) {
            // "Hour since 2026-11-21T00:00:00Z"
            const size_t since = text.find("since ", units);
            if (since != std::string::npos) {
                int year = 0, month = 0, day = 0, hour = 0, minute = 0;
                if (std::sscanf(text.c_str() + since + 6, "%d-%d-%dT%d:%d", &year, &month, &day,
                                &hour, &minute) == 5) {
                    epoch = static_cast<double>(days_from_civil(year, month, day)) * 86400.0 +
                            hour * 3600.0 + minute * 60.0;
                }
            }
        }
    }
    if (epoch <= 0.0) {
        gfs_stage_ = 0;
        gfs_next_ = now + 600.0;
        start_lattice_fetch(now);
        return;
    }
    gfs_epoch_ = epoch;
    const double hours = (platform::wall_seconds() - epoch) / 3600.0;
    // The THREDDS "Best" aggregation carries a 3-hourly time axis
    // (time = 0, 3, 6, ... hours since the cycle), not an hourly one.  Using
    // the raw hour count as the axis index selected a forecast ~two weeks in
    // the future: at 15:00 IST on 7 December it served the 22 December 09Z
    // step, which is why Chandigarh read 9-11 C while every other app showed
    // 20 C.  Divide by the axis step before indexing.
    constexpr double kTimeStepHours = 3.0;
    gfs_index_ = std::clamp(static_cast<int>(std::floor(hours / kTimeStepHours + 0.5)), 0, 186);
    diag::eventf("gfs time axis: %.1f h since cycle -> index %d (%.0f h forecast)", hours,
                 gfs_index_, gfs_index_ * kTimeStepHours);
    const double cloud_epoch = axis_epoch("time2");
    if (cloud_epoch > 0.0) {
        const double cloud_hours = (platform::wall_seconds() - cloud_epoch) / 3600.0;
        // time2 is a mixed 1.5 h / 3 h axis (338 steps over 552 h), densest in
        // the first days, so a fixed divisor cannot be exact.  Two hours per
        // step matches the part of the axis we actually sit on (about 7 days
        // in) and keeps the cloud layer on the right day; it is a visual field,
        // not a number the panel quotes.
        gfs_cloud_index_ =
            std::clamp(static_cast<int>(std::floor(cloud_hours / 2.0 + 0.5)), 0, 337);
        std::fprintf(stderr, "[weather] gfs axes: field t=%d, cloud t=%d\n", gfs_index_,
                     gfs_cloud_index_);
    } else {
        gfs_cloud_index_ = gfs_index_;
    }
    gfs_stage_ = 2;
    gfs_next_ = 0.0;  // the field request goes out on the next frame
}

void DataHub::handle_gfs_field(FetchResult &result) {
    if (gfs_inflight_ > 0) --gfs_inflight_;
    const double now = platform::monotonic_seconds();
    if (!result.ok) {
        gfs_stage_ = 0;
        gfs_next_ = now + 300.0;
        status_.weather_error = result.error;
        start_lattice_fetch(now);
        return;
    }
    std::string text(result.body.begin(), result.body.end());
    constexpr int rows = 181;
    constexpr int cols = 360;
    std::vector<float> temperature, pressure, precipitation, wind_u, wind_v, cloud;
    const bool ok = parse_opendap_grid(text, "Temperature_height_above_ground", rows, cols,
                                       temperature) &&
                    parse_opendap_grid(text, "Pressure_reduced_to_MSL_msl", rows, cols,
                                       pressure) &&
                    parse_opendap_grid(text, "Precipitation_rate_surface", rows, cols,
                                       precipitation) &&
                    parse_opendap_grid(text, "u-component_of_wind_height_above_ground", rows, cols,
                                       wind_u) &&
                    parse_opendap_grid(text, "v-component_of_wind_height_above_ground", rows, cols,
                                       wind_v) &&
                    parse_opendap_grid(
                        text, "Total_cloud_cover_entire_atmosphere_Mixed_intervals_Average", rows,
                        cols, cloud);
    if (!ok) {
        gfs_stage_ = 0;
        gfs_next_ = now + 600.0;
        status_.weather_error = "GFS: unreadable response";
        start_lattice_fetch(now);
        return;
    }
    grid_.reset();
    grid_.begin_region(kGridLat0, kGridLon0, kGridDlat, kGridDlon);
    for (int row = 0; row < WeatherGrid::kRows; ++row) {
        const double lat = kGridLat0 + kGridDlat * row;
        const double f = (90.0 - lat) / 1.0;  // GFS samples are one degree apart
        const int i0 = std::clamp(static_cast<int>(std::floor(f)), 0, rows - 2);
        const int i1 = i0 + 1;
        const double ty = f - i0;
        for (int col = 0; col < WeatherGrid::kCols; ++col) {
            const double lon = kGridLon0 + kGridDlon * col;
            double wrapped = std::fmod(lon + 360.0, 360.0);
            if (wrapped < 0.0) wrapped += 360.0;
            const int j0 = static_cast<int>(std::floor(wrapped)) % cols;
            const int j1 = (j0 + 1) % cols;
            const double tx = wrapped - std::floor(wrapped);
            const float kelvin = bilinear(temperature, rows, cols, i0, i1, j0, j1, tx, ty);
            grid_.temperature[row][col] = kelvin - 273.15f;
            grid_.pressure[row][col] =
                bilinear(pressure, rows, cols, i0, i1, j0, j1, tx, ty) * 0.01f;  // Pa -> hPa
            grid_.precipitation[row][col] =
                bilinear(precipitation, rows, cols, i0, i1, j0, j1, tx, ty) * 3600.0f;  // mm/s -> mm/h
            grid_.wind_u[row][col] = bilinear(wind_u, rows, cols, i0, i1, j0, j1, tx, ty);
            grid_.wind_v[row][col] = bilinear(wind_v, rows, cols, i0, i1, j0, j1, tx, ty);
            grid_.humidity[row][col] = 60.0f;
            grid_.cloud[row][col] = bilinear(cloud, rows, cols, i0, i1, j0, j1, tx, ty);
        }
    }
    text.clear();
    text.shrink_to_fit();
    gfs_stage_ = 0;
    gfs_next_ = now + 900.0;
    // High-resolution companions, at the model's own 0.25 degrees: 2 m
    // temperature and mean surface pressure for the heatmaps.  (The cloud layer
    // still does not use this field - it saturates - see schedule_gis.)
    // Temperature comes from the NCSS NetCDF service, which serves the current
    // run; the ASCII aggregation served one two weeks old.  No cache key: a
    // cached temperature would be exactly the staleness this fixes.  The field
    // only changes when NCSS publishes a new valid time, every three hours, so
    // the half-hourly cycle skips the 4 MB body while the applied time stands.
    if (gfs_temp_inflight_ == 0) {
        const std::string valid_time = ncss_valid_time_iso(platform::wall_seconds());
        if (!current_temp_applied_time_.empty() && valid_time == current_temp_applied_time_) {
            diag::event("current temp: valid time unchanged");
        } else {
            FetchRequest request_temp;
            request_temp.kind = FetchKind::CurrentTemp;
            request_temp.priority = 86;
            request_temp.url = current_temp_url();
            request_temp.max_bytes = 8 * 1024 * 1024;
            if (net_.enqueue(std::move(request_temp))) {
                ++gfs_temp_inflight_;
                diag::eventf("gfs temp request %s", current_temp_time_.c_str());
            }
        }
    }
    if (gfs_pressure_inflight_ != 0) diag::event("gfs pressure request skipped: inflight");
    if (gfs_pressure_inflight_ == 0) {
        FetchRequest request_pressure;
        request_pressure.kind = FetchKind::WeatherGfsPressure;
        request_pressure.priority = 87;
        request_pressure.url = gfs_pressure_url();
        request_pressure.cache_key = "gfs/pressure_0p25.txt";
        // A manual refresh must reach the server, not the half-hour-old file.
        request_pressure.max_cache_age =
            platform::monotonic_seconds() < weather_force_until_ ? 0.0 : 1800.0;
        request_pressure.max_bytes = 16 * 1024 * 1024;
        if (net_.enqueue(std::move(request_pressure))) {
            ++gfs_pressure_inflight_;
            diag::event("gfs pressure request");
        }
    }
    finish_grid(now);
    std::fprintf(stderr, "[weather] GFS field applied (t=%d)\n", gfs_index_);
}

void DataHub::handle_gfs_pressure(FetchResult &result, gfx::EarthRenderer &earth) {
    if (gfs_pressure_inflight_ > 0) --gfs_pressure_inflight_;
    if (!result.ok) {
        diag::event("gfs pressure fetch failed");
        return;
    }
    diag::eventf("gfs pressure parse begin bytes=%zu", result.body.size());
    result.body.push_back(0);
    std::string_view text(reinterpret_cast<const char *>(result.body.data()),
                          result.body.size() - 1);
    std::vector<float> pressure;
    const bool parsed =
        parse_opendap_grid(text, "Pressure_reduced_to_MSL_msl", 721, 1440, pressure);
    result.body.clear();
    result.body.shrink_to_fit();
    if (!parsed) {
        diag::event("gfs pressure parse failed");
        return;
    }
    diag::event("gfs pressure parse done");
    apply_pressure_field(pressure, earth);
    diag::event("gfs pressure applied");
    std::fprintf(stderr, "[weather] GFS pressure texture applied (0.25 deg)\n");
}

// 721x1440 source rows -> the 1440x720 field the shader samples.  Shared by the
// live fetch and the warm-start cache.
void DataHub::apply_pressure_field(const std::vector<float> &pressure,
                                   gfx::EarthRenderer &earth) {
    constexpr int w = 1440;
    constexpr int h = 720;
    if (pressure.size() < static_cast<size_t>(721) * 1440) return;
    diag::ProfileScope convert("gfs_pressure_convert");
    // Resample the 721 source rows to 720 with a bilinear weight, not nearest:
    // the nearest-row copy duplicated rows and every isobar came out with
    // horizontal stair-steps at 0.25 degree intervals.  Then one separable
    // 1-2-1 pass flattens the remaining cell-scale ripple (the "wavy" line).
    std::vector<float> field(static_cast<size_t>(w) * h);
    for (int y = 0; y < h; ++y) {
        const float fy = (static_cast<float>(y) + 0.5f) * (721.0f / 720.0f) - 0.5f;
        const int y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, 720);
        const int y1 = std::min(720, y0 + 1);
        const float ty = std::clamp(fy - static_cast<float>(y0), 0.0f, 1.0f);
        for (int x = 0; x < w; ++x) {
            // The DODS grid starts at longitude 0 and wraps to 359.75, while
            // the sphere's UV is 0 at -180 degrees.  Indexing the source
            // column by texture x put the whole synoptic pattern 180 degrees
            // away from the map it is drawn on (every refresh "moved" the
            // contours); shift by half a globe when folding it into UV space.
            const int sx = (x + w / 2) % w;
            const float a = pressure[static_cast<size_t>(y0) * 1440 + sx];
            const float b = pressure[static_cast<size_t>(y1) * 1440 + sx];
            field[static_cast<size_t>(y) * w + x] = a + (b - a) * ty;
        }
    }
    // Separable 1-2-1, three times.  The 0.25 degree model carries two-cell
    // ripple that draws as a wave in the contour at city zoom; three passes are
    // a +-0.75 cell moving average, which takes the ripple out and leaves every
    // 2-3 degree system exactly where it was.
    std::vector<float> tmp(static_cast<size_t>(w) * h);
    for (int pass = 0; pass < 4; ++pass) {
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const int xl = (x == 0) ? w - 1 : x - 1;
                const int xr = (x + 1 == w) ? 0 : x + 1;
                tmp[static_cast<size_t>(y) * w + x] =
                    0.25f * field[static_cast<size_t>(y) * w + xl] +
                    0.5f * field[static_cast<size_t>(y) * w + x] +
                    0.25f * field[static_cast<size_t>(y) * w + xr];
            }
        }
        for (int y = 0; y < h; ++y) {
            const int yu = (y == 0) ? 0 : y - 1;
            const int yd = (y + 1 == h) ? h - 1 : y + 1;
            for (int x = 0; x < w; ++x) {
                field[static_cast<size_t>(y) * w + x] =
                    0.25f * tmp[static_cast<size_t>(yu) * w + x] +
                    0.5f * tmp[static_cast<size_t>(y) * w + x] +
                    0.25f * tmp[static_cast<size_t>(yd) * w + x];
            }
        }
    }
    std::vector<float> hpa(static_cast<size_t>(w) * h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            float p = field[static_cast<size_t>(y) * w + x] * 0.01f;
            // GFS can return fill/NaN here; encoding those as 0 would read as
            // 880 hPa and paint a hole (that was the China gap).
            if (!(p > 800.0f && p < 1100.0f)) p = 1013.0f;
            hpa[static_cast<size_t>(y) * w + x] = p;
        }
    }
    diag::event("gfs pressure apply");
    // Hand the renderer the field in hPa.  It uploads a 16-bit texture, so the
    // contour the GPU draws is this field and not a 0.7 hPa quantisation of it;
    // the label pass samples the same floats, which is why a label can sit on
    // the line instead of near it.
    gfs_pressure_values_ = hpa;
    ++gfs_pressure_gen_;
    earth.set_global_pressure(hpa, w, h);
}

void DataHub::handle_current_temp(FetchResult &result, gfx::EarthRenderer &earth) {
    if (gfs_temp_inflight_ > 0) --gfs_temp_inflight_;
    if (!result.ok) {
        // Never fall back to the stale ASCII source silently: the previous
        // texture stays and the failure is in the trace log.
        diag::eventf("current temp fetch failed: %s", result.error.c_str());
        std::fprintf(stderr, "[weather] current temp fetch failed: %s\n", result.error.c_str());
        return;
    }
    diag::eventf("current temp parse begin bytes=%zu", result.body.size());
    CdfHeader header;
    std::vector<float> temp;
    constexpr int kSourceRows = 721;
    constexpr int kSourceCols = 1440;
    const bool parsed =
        cdf_parse_header(result.body, header) &&
        cdf_read_float_field(result.body, header, "Temperature_height_above_ground",
                             static_cast<size_t>(kSourceRows) * kSourceCols, temp);
    result.body.clear();
    result.body.shrink_to_fit();
    if (!parsed) {
        diag::eventf("current temp parse failed (not a CDF-1 field, %s)", current_temp_time_.c_str());
        return;
    }
    diag::event("current temp parse done");
    constexpr int w = 1440;
    constexpr int h = 720;
    diag::ProfileScope convert("current_temp_convert");
    std::vector<uint8_t> rgba(static_cast<size_t>(w) * h);   // single channel: the texture is R8
    gfs_temperature_values_.assign(static_cast<size_t>(w) * h, 0.0f);
    float lo = 1.0e9f;
    float hi = -1.0e9f;
    for (int y = 0; y < h; ++y) {
        const int sy = std::min(720, y * 721 / 720);
        for (int x = 0; x < w; ++x) {
            // Same half-globe shift as the pressure field: source lon 0 is
            // texture u 0.5, not u 0.
            const int sx = (x + w / 2) % w;
            // Kelvin -> Celsius, stored over -90..60 C: 0.59 C per step, which
            // is finer than the legend can show.
            const float c = temp[static_cast<size_t>(sy) * kSourceCols + sx] - 273.15f;
            gfs_temperature_values_[static_cast<size_t>(y) * w + x] = c;
            lo = std::min(lo, c);
            hi = std::max(hi, c);
            const float v = std::clamp((c + 90.0f) / 150.0f, 0.0f, 1.0f);
            const uint8_t p8 = static_cast<uint8_t>(v * 255.0f + 0.5f);
            rgba[static_cast<size_t>(y) * w + x] = p8;
        }
    }
    diag::eventf("current temp applied %s min %.1f max %.1f C", current_temp_time_.c_str(), lo, hi);
    current_temp_applied_time_ = current_temp_time_;
    earth.set_global_temp(std::move(rgba), w, h);
    diag::event("current temp texture applied");
    std::fprintf(stderr, "[weather] GFS temperature texture applied from %s (0.25 deg)\n",
                 current_temp_time_.c_str());
}

bool DataHub::sample_gfs_temperature(double lat, double lon, float &celsius) const {
    if (gfs_temperature_values_.size() != 1440ull * 720ull) return false;
    // Same index convention as the texture and the pressure label sampler:
    // x = (lon + 180) * 4 - 0.5, y = (90 - lat) * 4 - 0.5, row 0 = north.
    const float x = static_cast<float>((lon + 180.0) * 4.0 - 0.5);
    const float y = static_cast<float>((90.0 - lat) * 4.0 - 0.5);
    const int x0 = static_cast<int>(std::floor(x));
    const int y0 = static_cast<int>(std::floor(y));
    const float fx = x - static_cast<float>(x0);
    const float fy = y - static_cast<float>(y0);
    const int y1 = std::clamp(y0 + 1, 0, 719);
    auto texel = [&](int xx, int yy) {
        xx = ((xx % 1440) + 1440) % 1440;
        yy = std::clamp(yy, 0, 719);
        return gfs_temperature_values_[static_cast<size_t>(yy) * 1440 + xx];
    };
    const float a = texel(x0, std::clamp(y0, 0, 719));
    const float b = texel(x0 + 1, std::clamp(y0, 0, 719));
    const float c = texel(x0, y1);
    const float d = texel(x0 + 1, y1);
    const float value = (a + (b - a) * fx) + ((c + (d - c) * fx) - (a + (b - a) * fx)) * fy;
    if (!std::isfinite(value)) return false;
    celsius = value;
    return true;
}

void DataHub::handle_gfs_cloud(FetchResult &result, gfx::EarthRenderer &earth) {
    if (gfs_cloud_inflight_ > 0) --gfs_cloud_inflight_;
    if (!result.ok) return;
    result.body.push_back(0);
    std::string_view text(reinterpret_cast<const char *>(result.body.data()),
                          result.body.size() - 1);
    std::vector<float> cloud;
    const bool parsed = parse_opendap_grid(
        text, "Total_cloud_cover_entire_atmosphere_Mixed_intervals_Average", 721, 1440, cloud);
    result.body.clear();
    result.body.shrink_to_fit();
    if (!parsed) return;
    // One global field at 0.25 degrees, straight into the cloud texture the
    // renderer draws.  It is the same field for every point on the planet, so
    // there is nothing to stitch and no region that is left out.
    constexpr int w = 1440;
    constexpr int h = 720;
    // The cloud texture is RGBA, unlike temperature and pressure: four bytes
    // per texel, or the writer below overruns the buffer by three quarters.
    std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4);
    for (int y = 0; y < h; ++y) {
        const int sy = std::min(720, y * 721 / 720);
        for (int x = 0; x < w; ++x) {
            const int sx = (x + w / 2) % w;
            float v = cloud[static_cast<size_t>(sy) * 1440 + sx] / 100.0f;
            v = std::clamp(v, 0.0f, 1.0f);
            const uint8_t p = static_cast<uint8_t>(v * 255.0f);
            const size_t i = (static_cast<size_t>(y) * w + x) * 4;
            rgba[i + 0] = rgba[i + 1] = rgba[i + 2] = p;
            rgba[i + 3] = 255;
        }
    }
    earth.set_global_cloud(std::move(rgba), w, h);
    std::fprintf(stderr, "[weather] GFS cloud texture applied (0.25 deg)\n");
}

void DataHub::start_lattice_fetch(double now) {
    lattice_.reset();
    weather_next_ = now + 60.0;
    status_.weather_loading = true;
    status_.weather_error.clear();
    for (int chunk = 0; chunk < WeatherLattice::kRows / 6; ++chunk) {
        std::string lat;
        std::string lon;
        for (int row = chunk * 6; row < (chunk + 1) * 6; ++row) {
            for (int col = 0; col < WeatherLattice::kCols; ++col) {
                char lat_buffer[24];
                char lon_buffer[24];
                std::snprintf(lat_buffer, sizeof(lat_buffer), "%.2f", lattice_lat(row));
                std::snprintf(lon_buffer, sizeof(lon_buffer), "%.2f", lattice_lon(col));
                if (!lat.empty()) {
                    lat += ',';
                    lon += ',';
                }
                lat += lat_buffer;
                lon += lon_buffer;
            }
        }
        const std::string url =
            "https://api.open-meteo.com/v1/forecast?latitude=" + lat + "&longitude=" + lon +
            "&current=temperature_2m,relative_humidity_2m,pressure_msl,wind_speed_10m,"
            "wind_direction_10m,weather_code,cloud_cover,precipitation&wind_speed_unit=ms&timezone=UTC";
        FetchRequest request;
        request.token = static_cast<uint64_t>(chunk);
        request.kind = FetchKind::WeatherGrid;
        request.url = url;
        request.cache_key = "weather3/global_" + std::to_string(chunk) + ".json";
        request.max_cache_age = 1800.0;
        request.priority = 80 + chunk;
        request.max_bytes = 4 * 1024 * 1024;
        if (net_.enqueue(std::move(request))) ++weather_inflight_;
    }
}

void DataHub::handle_weather_grid(FetchResult &result) {
    if (weather_inflight_ > 0) --weather_inflight_;
    if (!result.ok) {
        status_.weather_error = result.error;
        status_.weather_loading = false;
        const double now = platform::monotonic_seconds();
        ++weather_fail_streak_;
        const double wait =
            std::min(900.0, 60.0 * std::pow(2.0, std::min(4, weather_fail_streak_ - 1)));
        weather_next_ = now + wait;
        if (now >= met_next_ && weather_wanted_) start_met_fallback(now);
        std::fprintf(stderr, "[weather] lattice error: %s (retry in %.0fs)\n", result.error.c_str(),
                     wait);
        return;
    }
    Json root;
    std::string error;
    if (!parse_json(std::string_view(reinterpret_cast<char *>(result.body.data()), result.body.size()),
                    root, error) ||
        !root.is_array()) {
        status_.weather_error = "Open-Meteo: " + error;
        return;
    }
    const int chunk = static_cast<int>(result.token % 2);
    constexpr int rows_per_chunk = WeatherLattice::kRows / 2;
    const int base_row = chunk * rows_per_chunk;
    int index = 0;
    for (size_t i = 0; i < root.size(); ++i) {
        const Json &entry = root[i];
        const Json &current = entry.get("current");
        if (!current.is_object()) continue;
        const int row = base_row + index / WeatherLattice::kCols;
        const int col = index % WeatherLattice::kCols;
        ++index;
        if (row >= WeatherLattice::kRows) continue;
        auto assign = [&](float &target, const char *key) {
            const Json *value = current.find(key);
            if (value && value->is_number()) target = static_cast<float>(value->as_number());
        };
        assign(lattice_.temperature[row][col], "temperature_2m");
        assign(lattice_.humidity[row][col], "relative_humidity_2m");
        assign(lattice_.pressure[row][col], "pressure_msl");
        assign(lattice_.cloud[row][col], "cloud_cover");
        assign(lattice_.precipitation[row][col], "precipitation");
        float speed = 0, direction = 0;
        assign(speed, "wind_speed_10m");
        assign(direction, "wind_direction_10m");
        const double radians = direction * 0.017453292519943295;
        lattice_.wind_u[row][col] = static_cast<float>(-speed * std::sin(radians));
        lattice_.wind_v[row][col] = static_cast<float>(-speed * std::cos(radians));
    }
    lattice_.mark_chunk(chunk);
    status_.weather_chunks = lattice_.chunks_ready;
    status_.weather_loading = weather_inflight_ > 0;
    if (lattice_.complete()) {
        const double now = platform::monotonic_seconds();
        apply_lattice(lattice_, now);
        weather_fail_streak_ = 0;
        weather_next_ = now + 1800.0;
        finish_grid(now);
    }
}

void DataHub::apply_lattice(const WeatherLattice &lattice, double now) {
    grid_.reset();
    grid_.begin_region(kGridLat0, kGridLon0, kGridDlat, kGridDlon);
    grid_.expand_lattice(lattice);
    (void)now;
}

void DataHub::finish_grid(double now) {
    diag::event("grid finish begin");
    for (int chunk = 0; chunk < WeatherGrid::kChunks; ++chunk) grid_.mark_chunk(chunk);
    // Smooth before the ranges are measured, so the legend, the contours and the
    // H/L values all see the same field.
    grid_.smooth_pressure();
    diag::event("grid smooth done");
    grid_.finalize();
    diag::eventf("grid finalize done valid=%d", grid_.valid ? 1 : 0);
    if (!grid_.valid) return;
    grid_.updated_unix = now;
    status_.weather_live = true;
    status_.weather_updated = now;
    status_.weather_error.clear();
    status_.weather_loading = false;
    // Whatever this fetch was for, the data has landed: end the manual
    // refresh window so the cached responses go back to their normal ages and
    // the Settings row stops claiming to be updating.
    weather_force_until_ = 0.0;
    force_started_ = false;
    weather_fetched_at_ = now;
    diag::event("grid cache write begin");
    save_weather_cache();
    diag::event("grid finish done");
}

// ---------------------------------------------------------------------------
// MET Norway fallback: a coarse lattice of point forecasts on the same grid.
void DataHub::start_met_fallback(double now) {
    if (met_inflight_ > 0 || !met_assembled_) return;
    met_lattice_.reset();
    met_ready_.fill(false);
    met_received_ = 0;
    met_started_ = now;
    met_next_ = now + 300.0;
    met_assembled_ = false;
    constexpr int step = 2;  // every second lattice cell
    constexpr int cols = WeatherLattice::kCols / step;
    constexpr int rows = WeatherLattice::kRows / step;
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            char url[192];
            std::snprintf(url, sizeof(url),
                          "https://api.met.no/weatherapi/locationforecast/2.0/compact"
                          "?lat=%.3f&lon=%.3f",
                          lattice_lat(r * step), lattice_lon(c * step));
            FetchRequest request;
            request.token = static_cast<uint64_t>(r * cols + c);
            request.kind = FetchKind::WeatherMet;
            request.url = url;
            request.priority = 70;
            request.max_bytes = 512 * 1024;
            if (net_.enqueue(std::move(request))) ++met_inflight_;
        }
    }
    status_.weather_loading = met_inflight_ > 0;
    std::fprintf(stderr, "[weather] GFS/Open-Meteo unavailable, MET Norway fallback\n");
}

void DataHub::handle_weather_met(FetchResult &result) {
    if (met_inflight_ > 0) --met_inflight_;
    if (met_assembled_) return;
    constexpr int step = 2;
    constexpr int cols = WeatherLattice::kCols / step;
    constexpr int rows = WeatherLattice::kRows / step;
    const int index = static_cast<int>(result.token);
    if (result.ok && index >= 0 && index < cols * rows) {
        Json root;
        std::string error;
        if (parse_json(std::string_view(reinterpret_cast<char *>(result.body.data()),
                                        result.body.size()),
                       root, error) &&
            root.is_object()) {
            const Json &series = root.get("properties").get("timeseries");
            if (series.is_array() && series.size() > 0) {
                const Json &details = series[0].get("data").get("instant").get("details");
                const int row = (index / cols) * step;
                const int col = (index % cols) * step;
                auto assign = [&](float &target, const char *key) {
                    const Json *value = details.find(key);
                    if (value && value->is_number()) target = static_cast<float>(value->as_number());
                };
                assign(met_lattice_.temperature[row][col], "air_temperature");
                assign(met_lattice_.humidity[row][col], "relative_humidity");
                assign(met_lattice_.pressure[row][col], "air_pressure_at_sea_level");
                assign(met_lattice_.cloud[row][col], "cloud_area_fraction");
                float speed = 0, direction = 0;
                assign(speed, "wind_speed");
                assign(direction, "wind_from_direction");
                const double radians = direction * 0.017453292519943295;
                met_lattice_.wind_u[row][col] = static_cast<float>(-speed * std::sin(radians));
                met_lattice_.wind_v[row][col] = static_cast<float>(-speed * std::cos(radians));
                const Json &next = series[0].get("data").get("next_1_hours").get("details");
                const Json *rain = next.find("precipitation_amount");
                if (rain && rain->is_number())
                    met_lattice_.precipitation[row][col] = static_cast<float>(rain->as_number());
                met_ready_[static_cast<size_t>(index)] = true;
                ++met_received_;
            }
        }
    }
    if (met_inflight_ == 0) assemble_met_grid(platform::monotonic_seconds(), false);
}

void DataHub::assemble_met_grid(double now, bool force) {
    if (met_assembled_) return;
    met_assembled_ = true;
    met_inflight_ = 0;
    constexpr int step = 2;
    constexpr int cols = WeatherLattice::kCols / step;
    constexpr int rows = WeatherLattice::kRows / step;
    status_.weather_loading = false;
    if (met_received_ < cols * rows / 2) {
        status_.weather_error = "Weather sources unavailable";
        return;
    }
    // Bilinear fill from the sampled lattice.  (Averaging neighbours only
    // worked for cells with both coordinates odd: every other cell found no
    // sampled neighbour and stayed at zero, which is why a fallback field
    // could read as 0 C with no wind.)
    constexpr int sample_cols = WeatherLattice::kCols / step;
    constexpr int sample_rows = WeatherLattice::kRows / step;
    auto fill = [&](std::array<std::array<float, WeatherLattice::kCols>, WeatherLattice::kRows> &f) {
        float src[sample_rows][sample_cols];
        for (int r = 0; r < sample_rows; ++r)
            for (int c = 0; c < sample_cols; ++c) src[r][c] = f[r * step][c * step];
        for (int row = 0; row < WeatherLattice::kRows; ++row) {
            const double v = (row + 0.5) / step - 0.5;
            int r0 = static_cast<int>(std::floor(v));
            const double tv = v - r0;
            r0 = std::clamp(r0, 0, sample_rows - 1);
            const int r1 = std::min(sample_rows - 1, r0 + 1);
            for (int col = 0; col < WeatherLattice::kCols; ++col) {
                const double u = (col + 0.5) / step - 0.5;
                int c0 = static_cast<int>(std::floor(u));
                const double tu = u - c0;
                c0 = std::clamp(c0, 0, sample_cols - 1);
                const int c1 = std::min(sample_cols - 1, c0 + 1);
                const float a = src[r0][c0];
                const float b = src[r0][c1];
                const float c = src[r1][c0];
                const float d = src[r1][c1];
                f[row][col] = static_cast<float>((a * (1.0 - tu) + b * tu) * (1.0 - tv) +
                                                 (c * (1.0 - tu) + d * tu) * tv);
            }
        }
    };
    fill(met_lattice_.temperature);
    fill(met_lattice_.humidity);
    fill(met_lattice_.pressure);
    fill(met_lattice_.cloud);
    fill(met_lattice_.precipitation);
    fill(met_lattice_.wind_u);
    fill(met_lattice_.wind_v);
    apply_lattice(met_lattice_, now);
    finish_grid(now);
    weather_next_ = now + 900.0;
    std::fprintf(stderr, "[weather] MET Norway fallback filled %d/%d points\n", met_received_,
                 cols * rows);
}

// ---------------------------------------------------------------------------
// The last good field lives on disk so the layer paints the moment it is
// switched on, before (or without) a network refresh.
void DataHub::save_weather_cache() const {
    if (!grid_.valid || data_dir_.empty()) return;
    const std::string path = data_dir_ + "/weather_grid.bin";
    FILE *file = std::fopen(path.c_str(), "wb");
    if (!file) return;
    char magic[8] = {'E', 'R', 'W', 'X', '4', 0, 0, 0};
    const int32_t cols = WeatherGrid::kCols;
    const int32_t rows = WeatherGrid::kRows;
    const double saved = platform::wall_seconds();
    bool ok = std::fwrite(magic, 1, sizeof(magic), file) == sizeof(magic);
    ok = ok && std::fwrite(&cols, sizeof(cols), 1, file) == 1;
    ok = ok && std::fwrite(&rows, sizeof(rows), 1, file) == 1;
    ok = ok && std::fwrite(&grid_.lat0, sizeof(double), 1, file) == 1;
    ok = ok && std::fwrite(&grid_.lon0, sizeof(double), 1, file) == 1;
    ok = ok && std::fwrite(&grid_.dlat, sizeof(double), 1, file) == 1;
    ok = ok && std::fwrite(&grid_.dlon, sizeof(double), 1, file) == 1;
    ok = ok && std::fwrite(&saved, sizeof(double), 1, file) == 1;
    auto write_field = [&](const std::array<std::array<float, WeatherGrid::kCols>,
                                             WeatherGrid::kRows> &field) {
        return std::fwrite(&field[0][0], sizeof(float), WeatherGrid::kCols * WeatherGrid::kRows,
                           file) == static_cast<size_t>(WeatherGrid::kCols * WeatherGrid::kRows);
    };
    ok = ok && write_field(grid_.temperature);
    ok = ok && write_field(grid_.humidity);
    ok = ok && write_field(grid_.pressure);
    ok = ok && write_field(grid_.cloud);
    ok = ok && write_field(grid_.precipitation);
    ok = ok && write_field(grid_.wind_u);
    ok = ok && write_field(grid_.wind_v);
    std::fclose(file);
    if (!ok) std::remove(path.c_str());
}

void DataHub::load_weather_cache(gfx::EarthRenderer &earth, const Camera &camera) {
    (void)camera;
    if (data_dir_.empty()) return;
    FILE *file = std::fopen((data_dir_ + "/weather_grid.bin").c_str(), "rb");
    if (!file) return;
    char magic[8] = {0};
    int32_t cols = 0, rows = 0;
    double lat0 = 0, lon0 = 0, dlat = 0, dlon = 0, saved = 0;
    bool ok = std::fread(magic, 1, sizeof(magic), file) == sizeof(magic) &&
              std::memcmp(magic, "ERWX4", 5) == 0 && std::fread(&cols, sizeof(cols), 1, file) == 1 &&
              std::fread(&rows, sizeof(rows), 1, file) == 1 && cols == WeatherGrid::kCols &&
              rows == WeatherGrid::kRows && std::fread(&lat0, sizeof(double), 1, file) == 1 &&
              std::fread(&lon0, sizeof(double), 1, file) == 1 &&
              std::fread(&dlat, sizeof(double), 1, file) == 1 &&
              std::fread(&dlon, sizeof(double), 1, file) == 1 &&
              std::fread(&saved, sizeof(double), 1, file) == 1;
    // The grid is large: build it on the heap, never on the stack.
    static std::unique_ptr<WeatherGrid> scratch;
    if (!scratch) scratch = std::make_unique<WeatherGrid>();
    WeatherGrid &cached = *scratch;
    cached.reset();
    cached.begin_region(lat0, lon0, dlat, dlon);
    if (ok) {
        auto read_field = [&](std::array<std::array<float, WeatherGrid::kCols>,
                                         WeatherGrid::kRows> &field) {
            return std::fread(&field[0][0], sizeof(float), WeatherGrid::kCols * WeatherGrid::kRows,
                              file) == static_cast<size_t>(WeatherGrid::kCols * WeatherGrid::kRows);
        };
        ok = read_field(cached.temperature) && read_field(cached.humidity) &&
             read_field(cached.pressure) && read_field(cached.cloud) &&
             read_field(cached.precipitation) && read_field(cached.wind_u) &&
             read_field(cached.wind_v);
    }
    std::fclose(file);
    if (!ok) return;
    const double age = std::max(0.0, platform::wall_seconds() - saved);
    if (age > 12.0 * 3600.0) return;
    for (int chunk = 0; chunk < WeatherGrid::kChunks; ++chunk) cached.mark_chunk(chunk);
    cached.finalize();
    if (!cached.valid) return;
    const double now = platform::monotonic_seconds();
    grid_ = cached;
    grid_.updated_unix = now - age;
    weather_fetched_at_ = now - age;
    earth.update_weather(grid_);
    earth.update_wind(grid_);
    status_.weather_live = true;
    status_.weather_updated = grid_.updated_unix;
    weather_uploaded_unix_ = grid_.updated_unix;
    std::fprintf(stderr, "[weather] cached field adopted (%.0f min old)\n", age / 60.0);
}

// The pressure layer draws from the 0.25 degree MSLP field, and a warm start
// has no live GFS cycle to trigger its fetch.  Adopt the cached body the same
// way the grid is adopted, so the layer is on its real field from the first
// frame instead of falling back to the coarse grid until the next cycle.
void DataHub::load_cached_pressure(gfx::EarthRenderer &earth) {
    if (!gfs_pressure_values_.empty() || data_dir_.empty()) return;
    const std::string path = data_dir_ + "/cache/gfs/pressure_0p25.txt";
    FILE *file = std::fopen(path.c_str(), "rb");
    if (!file) return;
    struct stat st {};
    if (fstat(fileno(file), &st) != 0) {
        std::fclose(file);
        return;
    }
    const double age = std::max(0.0, platform::wall_seconds() - static_cast<double>(st.st_mtime));
    // 6 h, then 24 h, still silently left the layer empty on a warm start: a
    // cache older than the window (the console's was 84.8 h behind) was dropped
    // and the fetch that would replace it has never completed, so no contours
    // drew at all.  MSLP is a synoptic analysis field - the isobar pattern of a
    // days-old analysis is still the right shape and far better than a blank
    // layer - and the live cycle replaces it as soon as it lands.  Adopt it at
    // any age and log how old it is; only a parse failure drops it.
    diag::eventf("pressure cache %.1f h old (adopted at any age)", age / 3600.0);
    std::vector<char> body(static_cast<size_t>(st.st_size));
    const bool ok = !body.empty() && std::fread(body.data(), 1, body.size(), file) == body.size();
    std::fclose(file);
    if (!ok) return;
    body.push_back(0);
    std::string_view text(body.data(), body.size() - 1);
    std::vector<float> pressure;
    const bool parsed =
        parse_opendap_grid(text, "Pressure_reduced_to_MSL_msl", 721, 1440, pressure);
    body.clear();
    body.shrink_to_fit();
    if (!parsed) return;
    apply_pressure_field(pressure, earth);
    std::fprintf(stderr, "[pressure] cached 0.25 deg field adopted (%.0f min old)\n", age / 60.0);
}

// One satellite frame per frame.  The first of each kind is applied at once
// (there is nothing on screen yet); later ones wait for a quiet frame.
void DataHub::apply_deferred_image(gfx::EarthRenderer &earth) {
    if (deferred_images_.empty()) return;
    DeferredImage img = std::move(deferred_images_.front());
    deferred_images_.pop_front();
    switch (img.kind) {
        case PendingImage::Cloud:
            earth.set_cloud_image(std::move(img.pixels), img.width, img.height);
            break;
        case PendingImage::West:
            earth.set_cloud_image_west(std::move(img.pixels), img.width, img.height);
            break;
        case PendingImage::Iodc:
            earth.set_cloud_image_iodc(std::move(img.pixels), img.width, img.height);
            break;
        case PendingImage::Meteosat:
            earth.set_cloud_image_meteosat(std::move(img.pixels), img.width, img.height);
            break;
        case PendingImage::Himawari:
            earth.set_cloud_image_himawari(std::move(img.pixels), img.width, img.height);
            break;
    }
}

void DataHub::handle_weather_point(FetchResult &result) {
    if (point_inflight_ > 0) --point_inflight_;
    status_.point_loading = false;
    if (!result.ok) {
        status_.point_error = result.error;
        point_next_ = platform::monotonic_seconds() + 30.0;
        return;
    }
    Json root;
    std::string error;
    if (!parse_json(std::string_view(reinterpret_cast<char *>(result.body.data()), result.body.size()),
                    root, error) ||
        !root.is_object()) {
        status_.point_error = "Open-Meteo: " + error;
        return;
    }
    const Json &current = root.get("current");
    if (!current.is_object()) {
        status_.point_error = "no current weather";
        return;
    }
    WeatherPoint point;
    point.valid = true;
    point.name = request_point_name_;
    point.latitude = number_or(root, "latitude", point_lat_);
    point.longitude = number_or(root, "longitude", point_lon_);
    point.utc_offset_seconds = root.get("utc_offset_seconds").as_int(0);
    point.timezone = string_or(root, "timezone");
    point.updated_unix = platform::monotonic_seconds();
    point.temperature = number_or(current, "temperature_2m", 0);
    point.apparent = number_or(current, "apparent_temperature", point.temperature);
    point.humidity = number_or(current, "relative_humidity_2m", 0);
    point.pressure = number_or(current, "pressure_msl", 0);
    point.wind_speed = number_or(current, "wind_speed_10m", 0);
    point.wind_direction = number_or(current, "wind_direction_10m", 0);
    point.wind_gust = number_or(current, "wind_gusts_10m", 0);
    point.precipitation = number_or(current, "precipitation", 0);
    point.cloud_cover = number_or(current, "cloud_cover", 0);
    point.weather_code = current.get("weather_code").as_int(0);
    point.is_day = current.get("is_day").as_int(1);
    // The observation timestamp is what the screensaver reports as "Updated";
    // the arrival time is meaningless when the payload came from cache.
    const std::string current_time = string_or(current, "time");
    if (current_time.size() >= 16)
        point.observed_unix = parse_iso_local(current_time, point.utc_offset_seconds);
    const Json &hourly = root.get("hourly");
    if (hourly.is_object()) {
        const Json &temps = hourly.get("temperature_2m");
        const Json &codes = hourly.get("weather_code");
        const Json &precip = hourly.get("precipitation_probability");
        const Json &wind = hourly.get("wind_speed_10m");
        const Json &times = hourly.get("time");
        const int count = static_cast<int>(std::min<size_t>(24, temps.size()));
        point.hourly_count = count;
        for (int i = 0; i < count; ++i) {
            point.hourly_temp[i] = temps[i].as_number(0);
            point.hourly_code[i] = codes[i].as_int(0);
            point.hourly_precip[i] = precip[i].as_number(0);
            point.hourly_wind[i] = wind[i].as_number(0);
            if (static_cast<size_t>(i) < times.size() && times[i].is_string())
                point.hourly_time[i] = parse_iso_local(times[i].as_string(), point.utc_offset_seconds);
        }
    }
    const Json &daily = root.get("daily");
    if (daily.is_object()) {
        const Json &sunrise = daily.get("sunrise");
        const Json &sunset = daily.get("sunset");
        if (sunrise.size() > 0 && sunrise[0].is_string()) {
            point.sunrise_unix = parse_iso_local(sunrise[0].as_string(), point.utc_offset_seconds);
            point.has_sunrise = point.sunrise_unix > 0;
        }
        if (sunset.size() > 0 && sunset[0].is_string()) {
            point.sunset_unix = parse_iso_local(sunset[0].as_string(), point.utc_offset_seconds);
            point.has_sunset = point.sunset_unix > 0;
        }
        // Daily H/L, code and precipitation probability for the screensaver's
        // three-day strip.  Missing arrays just leave daily_count at zero and
        // the panel hides the rows.
        const Json &days = daily.get("time");
        const Json &highs = daily.get("temperature_2m_max");
        const Json &lows = daily.get("temperature_2m_min");
        const Json &dcodes = daily.get("weather_code");
        const Json &dprecip = daily.get("precipitation_probability_max");
        const int count = static_cast<int>(std::min<size_t>(4, days.size()));
        int stored = 0;
        for (int i = 0; i < count; ++i) {
            if (!days[i].is_string()) continue;
            // "YYYY-MM-DD": local midnight on the same unix scale as the
            // hourly timestamps (which already have the offset folded in).
            int year = 0, month = 0, day = 0;
            if (std::sscanf(days[i].as_string().c_str(), "%d-%d-%d", &year, &month, &day) < 3)
                continue;
            point.daily_time[stored] =
                static_cast<double>(unix_from_utc(year, static_cast<unsigned>(month),
                                                 static_cast<unsigned>(day), 0, 0, 0)) -
                point.utc_offset_seconds;
            point.daily_high[stored] =
                static_cast<size_t>(i) < highs.size() ? highs[i].as_number(0) : 0;
            point.daily_low[stored] =
                static_cast<size_t>(i) < lows.size() ? lows[i].as_number(0) : 0;
            point.daily_code[stored] =
                static_cast<size_t>(i) < dcodes.size() ? dcodes[i].as_int(0) : 0;
            point.daily_precip[stored] =
                static_cast<size_t>(i) < dprecip.size() ? dprecip[i].as_number(0) : 0;
            ++stored;
        }
        point.daily_count = stored;
        point.daily_high_low = stored > 0 && highs.size() > 0;
    }
    point_ = point;
    status_.point_updated = platform::monotonic_seconds();
    status_.point_error.clear();
    if (settings_) {
        const double distance =
            great_circle_degrees(point.latitude, point.longitude, settings_->home_lat, settings_->home_lon);
        if (distance < 0.35) {
            settings_->home_utc_offset = point.utc_offset_seconds;
        }
    }
}

void DataHub::handle_flights(FetchResult &result, bool world) {
    if (flights_inflight_ > 0) --flights_inflight_;
    status_.flights_loading = false;
    if (!result.ok) {
        status_.flights_error = result.error;
        return;
    }
    Json root;
    std::string error;
    if (!parse_json(std::string_view(reinterpret_cast<char *>(result.body.data()), result.body.size()),
                    root, error)) {
        status_.flights_error = "flights: " + error;
        return;
    }
    std::vector<Aircraft> parsed;
    if (world) {
        const Json &states = root.get("states");
        if (!states.is_array()) {
            status_.flights_error = "OpenSky: no states";
            return;
        }
        for (size_t i = 0; i < states.size(); ++i) {
            const Json &state = states[i];
            if (!state.is_array() || state.size() < 17) continue;
            if (!state[6].is_number() || !state[5].is_number()) continue;
            Aircraft aircraft;
            aircraft.world = true;
            aircraft.hex = state[0].string_or("");
            aircraft.callsign = trim(state[1].string_or(""));
            aircraft.country = state[2].string_or("");
            aircraft.lon = state[5].as_number();
            aircraft.lat = state[6].as_number();
            aircraft.on_ground = state[8].as_bool(false);
            aircraft.altitude_ft = state[7].is_number() ? state[7].as_number() * 3.28084 : 0;
            aircraft.speed_kt = state[9].is_number() ? state[9].as_number() * 1.94384 : 0;
            aircraft.heading = state[10].as_number(0);
            aircraft.vertical_rate = state[11].is_number() ? state[11].as_number() * 196.85 : 0;
            aircraft.squawk = state[14].string_or("");
            if (aircraft.lat == 0 && aircraft.lon == 0) continue;
            parsed.push_back(std::move(aircraft));
        }
    } else {
        const Json &ac = root.get("ac");
        if (!ac.is_array()) {
            status_.flights_error = "adsb.lol: no aircraft";
            return;
        }
        for (size_t i = 0; i < ac.size(); ++i) {
            const Json &entry = ac[i];
            if (!entry.is_object()) continue;
            if (!entry.get("lat").is_number() || !entry.get("lon").is_number()) continue;
            Aircraft aircraft;
            aircraft.hex = string_or(entry, "hex");
            aircraft.callsign = trim(string_or(entry, "flight"));
            aircraft.lat = entry.get("lat").as_number();
            aircraft.lon = entry.get("lon").as_number();
            const Json &alt = entry.get("alt_baro");
            if (alt.is_number()) {
                aircraft.altitude_ft = alt.as_number();
            } else if (alt.is_string() && alt.as_string() == "ground") {
                aircraft.altitude_ft = 0;
                aircraft.on_ground = true;
            }
            const Json &geom = entry.get("alt_geom");
            if (aircraft.altitude_ft == 0 && geom.is_number()) aircraft.altitude_ft = geom.as_number();
            aircraft.speed_kt = number_or(entry, "gs", 0);
            aircraft.heading = number_or(entry, "track", 0);
            aircraft.vertical_rate = number_or(entry, "baro_rate", number_or(entry, "geom_rate", 0));
            aircraft.squawk = string_or(entry, "squawk");
            aircraft.category = string_or(entry, "category");
            if (aircraft.lat == 0 && aircraft.lon == 0) continue;
            parsed.push_back(std::move(aircraft));
        }
    }

    for (auto &aircraft : parsed) {
        aircraft.distance_km = great_circle_degrees(request_lat_, request_lon_, aircraft.lat,
                                                     aircraft.lon) *
                               111.0;
        double city_distance = 0;
        const City *city = places_.nearest(aircraft.lat, aircraft.lon, 1.5, &city_distance);
        if (city) {
            aircraft.nearest_city = city->name;
            aircraft.nearest_country = city->country;
            if (aircraft.country.empty()) aircraft.country = city->country;
        }
    }
    std::sort(parsed.begin(), parsed.end(), [](const Aircraft &a, const Aircraft &b) {
        return a.distance_km < b.distance_km;
    });
    const size_t limit = world ? 800 : 420;
    if (parsed.size() > limit) parsed.resize(limit);
    flights_ = std::move(parsed);
    status_.flights_live = !flights_.empty();
    status_.flights_updated = platform::monotonic_seconds();
    status_.flights_error.clear();
    flights_next_ = platform::monotonic_seconds() + weather_interval(world ? 600.0 : 30.0);
}

void DataHub::handle_cyclones(FetchResult &result) {
    if (cyclones_inflight_ > 0) --cyclones_inflight_;
    status_.cyclones_loading = cyclones_inflight_ > 0;
    if (!result.ok) {
        status_.cyclones_error = result.error;
        return;
    }
    Json root;
    std::string error;
    if (!parse_json(std::string_view(reinterpret_cast<char *>(result.body.data()), result.body.size()),
                    root, error)) {
        status_.cyclones_error = "cyclones: " + error;
        return;
    }
    if (result.token == 0) {  // EONET
        const Json &events = root.get("events");
        if (events.is_array()) {
            for (size_t i = 0; i < events.size(); ++i) {
                const Json &event = events[i];
                const Json &geometry = event.get("geometry");
                if (!geometry.is_array() || geometry.size() == 0) continue;
                const Json &last = geometry[geometry.size() - 1];
                const Json &coordinates = last.get("coordinates");
                if (!coordinates.is_array() || coordinates.size() < 2) continue;
                Cyclone storm;
                storm.name = string_or(event, "title", "Tropical cyclone");
                storm.source = "EONET / NASA";
                storm.lat = coordinates[1].as_number();
                storm.lon = coordinates[0].as_number();
                storm.updated_unix =
                    parse_iso_local(string_or(last, "date"), 0);
                storm.wind_kt = number_or(event, "magnitudeValue", 0);
                storm.basin = "";
                storm.category = classify_cyclone(storm.wind_kt, "Tropical cyclone");
                bool duplicate = false;
                for (const auto &existing : cyclones_) {
                    if (lower_ascii(existing.name) == lower_ascii(storm.name)) duplicate = true;
                }
                if (!duplicate) cyclones_.push_back(std::move(storm));
            }
        }
    } else {  // NHC
        const Json &storms = root.get("activeStorms");
        if (storms.is_array()) {
            for (size_t i = 0; i < storms.size(); ++i) {
                const Json &entry = storms[i];
                Cyclone storm;
                storm.nhc = true;
                storm.name = string_or(entry, "name", "Unnamed storm");
                storm.source = "NOAA NHC";
                storm.category = string_or(entry, "classification", "Tropical cyclone");
                storm.wind_kt = number_or(entry, "intensity", 0);
                storm.pressure_hpa = number_or(entry, "pressure", 0);
                const std::string lat_text = string_or(entry, "latitude");
                const std::string lon_text = string_or(entry, "longitude");
                double lat = std::atof(lat_text.c_str());
                double lon = std::atof(lon_text.c_str());
                if (!lat_text.empty() && (lat_text.back() == 'S' || lat_text.back() == 's')) lat = -lat;
                if (!lon_text.empty() && (lon_text.back() == 'W' || lon_text.back() == 'w')) lon = -lon;
                storm.lat = lat;
                storm.lon = lon;
                storm.basin = "NHC";
                storm.updated_unix = platform::monotonic_seconds();
                bool duplicate = false;
                for (auto &existing : cyclones_) {
                    if (lower_ascii(existing.name) == lower_ascii(storm.name)) {
                        existing = storm;
                        duplicate = true;
                    }
                }
                if (!duplicate) cyclones_.push_back(std::move(storm));
            }
        }
        if (cyclones_.empty()) {
            const Json &error_field = root.get("error");
            if (error_field.is_string()) status_.cyclones_error = error_field.as_string();
        }
    }
    status_.cyclones_updated = platform::monotonic_seconds();
    status_.cyclones_loading = cyclones_inflight_ > 0;
}

void DataHub::schedule_gis(double now, bool online) {
    if (!online || gis_inflight_ > 0 || now < gis_next_) return;
    gis_next_ = now + 900.0;
    struct Job {
        const char *layer;
        const char *cache;
        FetchKind kind;
    };
    static const Job jobs[] = {
        {"GOES-East_ABI_Band13_Clean_Infrared", "gis/clouds.png", FetchKind::GisCloud},
        {"GOES-West_ABI_Band13_Clean_Infrared", "gis/clouds_west.png", FetchKind::GisCloudWest},
        {"Himawari_AHI_Band13_Clean_Infrared", "gis/clouds_himawari.png", FetchKind::GisCloudHimawari},
        {"msg_fes:ir108", "gis/clouds_meteosat.png", FetchKind::GisCloudMeteosat},
        {"msg_iodc:ir108", "gis/clouds_iodc.png", FetchKind::GisCloudIodc},
        {"IMERG_Precipitation_Rate_30min", "gis/rain.png", FetchKind::GisRain},
    };
    for (const Job &job : jobs) {
        FetchRequest request;
        request.kind = job.kind;
        request.decode_image = true;
        // Meteosat covers Europe, Africa and the Indian Ocean - the slot the
        // NASA GIBS discs cannot see - and comes from EUMETSAT's open view service.
        if (job.kind == FetchKind::GisCloudMeteosat || job.kind == FetchKind::GisCloudIodc) {
            request.url = std::string("https://view.eumetsat.int/geoserver/wms"
                                      "?SERVICE=WMS&VERSION=1.3.0&REQUEST=GetMap&LAYERS=") +
                          job.layer +
                          "&CRS=EPSG:4326&BBOX=-90,-180,90,180&WIDTH=2048&HEIGHT=1024"
                          "&FORMAT=image/png";
        } else {
            request.url = std::string("https://gibs.earthdata.nasa.gov/wms/epsg4326/best/wms.cgi"
                                      "?SERVICE=WMS&VERSION=1.3.0&REQUEST=GetMap&LAYERS=") +
                          job.layer +
                          "&CRS=EPSG:4326&BBOX=-90,-180,90,180&WIDTH=2048&HEIGHT=1024"
                          "&FORMAT=image/png&TIME=default";
        }
        request.cache_key = job.cache;
        request.max_cache_age = 600.0;
        request.max_bytes = 8 * 1024 * 1024;
        request.priority = 60;
        if (net_.enqueue(std::move(request))) ++gis_inflight_;
    }
}

void DataHub::update(double now, const Camera &camera, int screen, bool online,
                     gfx::EarthRenderer &earth) {
    diag::ProfileScope update_scope("hub_update_total");
    last_frame_now_ = now;
    const double stage_start = platform::monotonic_seconds();
    net_.set_online(online);
    schedule_gis(now, online);
    drain_network(now, earth);
    apply_deferred_image(earth);
    if (!weather_cache_loaded_) {
        weather_cache_loaded_ = true;
        load_weather_cache(earth, camera);
        // Same idea for the pressure layer's 0.25 degree field: a warm start
        // has no live cycle to fetch it.
        load_cached_pressure(earth);
    }
    const double t_drain = platform::monotonic_seconds();
    {
        diag::ProfileScope scope("schedule");
        schedule(now, screen, online, earth, camera);
    }
    const double t_schedule = platform::monotonic_seconds();
    if (now >= satellites_next_ || satellites_next_ == 0) {
        compute_satellites(now);
        satellites_next_ = now + 0.5;
    }
    const double t_sats = platform::monotonic_seconds();

    if (settings_) {
        // The radar reads best on the bright street map; keep the user's
        // choice (including the tile-free Globe) everywhere else.
        const int effective_style = screen == 1 ? 2 : std::max(0, std::min(3, settings_->map_style));
        earth.set_style(static_cast<gfx::MapStyle>(effective_style));
        // Pressure reads best on the terrain map; the filter pins it.
        earth.set_basemap(settings_->weather_layer == 2 ? 1 : settings_->basemap);
        earth.set_weather_layer(settings_->weather_layer);
        earth.set_weather_opacity(0.90f);
        earth.set_wind_visible(settings_->wind_layer);
        earth.set_borders_visible(settings_->borders);
        earth.set_clouds_visible(settings_->clouds);
    }

    // Tiles are always offered to the cache-aware network layer; when offline
    // the worker still serves tiles already on disk.
    const double t_tiles0 = platform::monotonic_seconds();
    std::vector<gfx::TileRequest> tile_requests;
    {
        diag::ProfileScope scope("prepare_tiles");
        // Matched to the drain rate.  Moving, the uploader spends at most one
        // texture per frame (and pauses after a slow layout), so asking for 32
        // only built pending entries, URL strings and decode work whose tiles
        // could not be uploaded before the camera left them - and every ask
        // that the network refused was retried on the very next frame.  Settled
        // the old budget stands: the queue drains in slices and a cold view
        // fills as before.
        tile_requests = earth.prepare_tiles(camera, true, earth.view_moving() ? 8 : 32, now);
        scope.set_detail("reqs=%zu", tile_requests.size());
    }
    // Numbers to the recorder instead of a line per slow frame.  prepare_tiles
    // includes the upload pump, so this is the stage that owns the zoom stall.
    diag::hub((t_drain - stage_start) * 1000.0, (t_schedule - t_drain) * 1000.0,
              (t_sats - t_schedule) * 1000.0,
              (platform::monotonic_seconds() - t_tiles0) * 1000.0);
    {
        diag::ProfileScope scope("enqueue_tiles");
        // Publish the tile generation before the jobs go out so a job enqueued
        // this frame is never judged stale by the worker.
        net_.set_tile_epoch(earth.level_epoch());
        const uint32_t tile_epoch = earth.level_epoch();
        for (const auto &tile : tile_requests) {
            FetchRequest request;
            request.token = tile.token;
            request.kind = FetchKind::Tile;
            request.url = tile.url;
            request.cache_key = "tiles/" + tile.cache_key;
            request.decode_image = true;
            request.priority = 40;
            request.max_bytes = 2 * 1024 * 1024;
            request.max_cache_age = -1.0;
            // The level generation this tile was asked for: the worker drops
            // jobs whose epoch is stale before it reads or decodes them.
            request.epoch = tile_epoch;
            if (!net_.enqueue(std::move(request))) earth.abandon_tile(tile.token);
        }
        scope.set_detail("reqs=%zu", tile_requests.size());
    }
    {
        diag::ProfileScope scope("trim_cache");
        earth.trim_cache(now);
    }
    ++frame_counter_;
    if (point_.valid && status_.point_updated > 0 && now - status_.point_updated > 900.0 &&
        point_inflight_ == 0) {
        point_next_ = 0;
    }
}

}  // namespace nimbus
