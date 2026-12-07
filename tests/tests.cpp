#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <algorithm>
#include <string>
#include <vector>

#include "app/astro.hpp"
#include "app/app_version.hpp"
#include "app/camera.hpp"
#include "app/screensaver.hpp"
#include "app/settings.hpp"
#include "app/timeutil.hpp"
#include "app/units.hpp"
#include "data/places.hpp"
#include <sys/stat.h>
#include "data/json.hpp"
#include "data/weather.hpp"

#define CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL: %s (%s:%d)\n", #condition, __FILE__, __LINE__); std::exit(1); } } while (0)

int main() {
    const nimbus::SkyState sky = nimbus::compute_sky(1764000000.0);
    CHECK(sky.sun_ecef.length() > 0.99f && sky.sun_ecef.length() < 1.01f);
    CHECK(sky.subsolar_lat > -24.0 && sky.subsolar_lat < 24.0);
    CHECK(nimbus::great_circle_degrees(0, 0, 0, 90) > 89.9);
    CHECK(nimbus::great_circle_degrees(0, 0, 90, 0) > 89.9);
    const nimbus::Vec3 a = nimbus::latlon_to_unit(0, 0);
    const nimbus::Vec3 b = nimbus::latlon_to_unit(0, 90);
    const nimbus::Vec3 mid = nimbus::slerp_unit(a, b, 0.5);
    double lat = 0, lon = 0;
    nimbus::unit_to_latlon(mid, lat, lon);
    CHECK(lon > 44.9 && lon < 45.1);

    CHECK(nimbus::unix_from_utc(2026, 11, 22, 16, 0, 0) == 1795363200LL);
    const nimbus::UtcTime utc = nimbus::utc_from_unix(1795363200LL);
    CHECK(utc.year == 2026 && utc.month == 11 && utc.day == 22 && utc.hour == 16);
    CHECK(nimbus::unix_from_utc(2024, 2, 29, 0, 0, 0) == 1709164800LL);
    CHECK(nimbus::unix_from_utc(1970, 1, 1, 0, 0, 0) == 0);

    nimbus::Json json;
    std::string error;
    CHECK(nimbus::parse_json(R"({"a":[1,2,3],"b":"x\n\u00e9","c":true})", json, error));
    CHECK(json.get("a").size() == 3);
    CHECK(json.get("a")[1].as_int() == 2);
    CHECK(json.get("b").as_string() == "x\n\xc3\xa9");
    CHECK(json.get("c").as_bool());
    CHECK(!nimbus::parse_json("{bad", json, error));

    nimbus::WeatherGrid grid;
    grid.reset();
    CHECK(!grid.valid);
    for (int row = 0; row < nimbus::WeatherGrid::kRows; ++row) {
        for (int col = 0; col < nimbus::WeatherGrid::kCols; ++col) {
            grid.temperature[row][col] = 10.0f + row;
            grid.humidity[row][col] = 50.0f;
            grid.pressure[row][col] = 1010.0f;
            grid.cloud[row][col] = 20.0f;
            grid.wind_u[row][col] = 4.0f;
            grid.wind_v[row][col] = -2.0f;
        }
    }
    for (int i = 0; i < nimbus::WeatherGrid::kChunks; ++i) grid.mark_chunk(i);
    grid.finalize();
    CHECK(grid.valid);
    float east = 0, north = 0;
    CHECK(grid.wind_at(0, 0, east, north));
    CHECK(east > 3.5f && east < 4.5f);
    CHECK(north < -1.5f && north > -2.5f);
    std::vector<uint8_t> pixels;
    grid.build_texture(pixels, 72, 36);
    CHECK(pixels.size() == 72u * 36u * 4u);

    nimbus::Places places;
    CHECK(places.load("assets") || places.load("../assets"));
    CHECK(places.cities().size() > 6000);
    CHECK(!places.search("New York", 5).empty());
    {
        // Country names are the join key between four data files.  Every city,
        // capital and state capital must reference a country row, otherwise the
        // label, flag and search metadata silently disappear for that place.
        std::vector<std::string> names;
        names.reserve(places.countries().size());
        for (const nimbus::Country &country : places.countries()) names.push_back(country.name);
        auto known = [&](const std::string &name) {
            return std::find(names.begin(), names.end(), name) != names.end();
        };
        int missing = 0;
        for (const nimbus::City &city : places.cities())
            if (!known(city.country)) ++missing;
        for (const nimbus::Capital &capital : places.capitals())
            if (!known(capital.country)) ++missing;
        for (const nimbus::StateCapital &capital : places.state_capitals())
            if (!known(capital.country)) ++missing;
        std::fprintf(stderr, "[places] %d country references unresolved\n", missing);
        CHECK(missing == 0);
        // Current display names, with the old ones still searchable.
        CHECK(!places.search("Türkiye", 5).empty());
        CHECK(!places.search("Turkey", 5).empty());
        CHECK(!places.search("Ivory Coast", 5).empty());
        CHECK(!places.search("Czech Republic", 5).empty());
    }

    const std::string settings_dir = "/tmp/nimbus_tests_settings";
    ::mkdir(settings_dir.c_str(), 0755);
    nimbus::Settings settings;
    settings.home_name = "Test City";
    settings.celsius = false;
    settings.weather_layer = 2;
    settings.map_style = 2;
    CHECK(settings.save(settings_dir));
    nimbus::Settings reloaded;
    CHECK(reloaded.load(settings_dir));
    CHECK(reloaded.home_name == "Test City");
    CHECK(!reloaded.celsius);
    CHECK(reloaded.weather_layer == 2);
    // The loader deliberately pins the map style to 3 (terrain only) until the
    // other basemaps are judged, so a saved 2 must come back as 3.
    CHECK(reloaded.map_style == 3);

    // ---- Units ----------------------------------------------------------
    CHECK(nimbus::temperature_string(0.0, true) == "0°C");
    CHECK(nimbus::temperature_string(0.0, false) == "32°F");
    CHECK(nimbus::temperature_string(100.0, false) == "212°F");
    CHECK(nimbus::temperature_string(-40.0, false) == "-40°F");
    CHECK(nimbus::wind_string(10.0, nimbus::WindUnit::Kmh) == "36 km/h");
    CHECK(nimbus::wind_string(10.0, nimbus::WindUnit::Mph) == "22 mph");
    CHECK(nimbus::wind_string(10.0, nimbus::WindUnit::Mps) == "10 m/s");
    CHECK(nimbus::wind_string(10.0, nimbus::WindUnit::Knots) == "19 kt");
    CHECK(nimbus::compass_point(0) == "N");
    CHECK(nimbus::compass_point(45) == "NE");
    CHECK(nimbus::compass_point(180) == "S");
    CHECK(nimbus::compass_point(359) == "N");
    // The arrow points where the wind goes: a north wind blows south.
    CHECK(std::fabs(nimbus::wind_arrow_radians(0) - 3.14159265) < 0.001);
    CHECK(nimbus::clock_string(nimbus::unix_from_utc(2026, 12, 1, 15, 5, 0), 0, true) == "15:05");
    CHECK(nimbus::clock_string(nimbus::unix_from_utc(2026, 12, 1, 15, 5, 0), 0, false) == "3:05 PM");
    CHECK(nimbus::clock_string(nimbus::unix_from_utc(2026, 12, 1, 0, 7, 0), 0, false) == "12:07 AM");
    // IST is +5:30.
    CHECK(nimbus::clock_string(nimbus::unix_from_utc(2026, 12, 1, 10, 0, 0), 19800, true) == "15:30");
    CHECK(nimbus::date_string(nimbus::unix_from_utc(2026, 12, 1, 12, 0, 0), 0) ==
          "Tuesday, 1 December");

    // ---- Screensaver state machine -------------------------------------
    {
        using nimbus::SaverInput;
        using nimbus::SaverState;
        using nimbus::UiMode;
        SaverState s;
        double now = 100.0;
        const SaverInput idle;
        CHECK(s.mode() == UiMode::Normal);

        // First Circle: labels hidden, exactly the old toggle.
        CHECK(s.press_circle(now) == UiMode::LabelsHidden);
        CHECK(!s.consume(idle, now));
        s.tick(now, 1.0 / 60.0);
        // Any other input from LabelsHidden restores the interface.
        s.leave_labels();
        CHECK(s.mode() == UiMode::Normal);
        CHECK(s.press_circle(now) == UiMode::LabelsHidden);

        // Second Circle: screensaver, with a 400 ms grace.
        now = 101.0;
        CHECK(s.press_circle(now) == UiMode::Screensaver);
        CHECK(s.active());
        SaverInput press;
        press.pressed = true;
        press.held = true;
        CHECK(s.consume(press, now + 0.05));   // inside the grace window
        CHECK(s.active());
        // Released inside the grace: still in the screensaver.
        SaverInput released;
        CHECK(s.consume(released, now + 0.30));
        CHECK(s.active());
        // After the grace, stick drift is not an exit.
        SaverInput drift;
        drift.held = false;
        CHECK(s.consume(drift, now + 0.60));
        CHECK(s.active());
        // A real button press exits...
        SaverInput cross;
        cross.pressed = true;
        cross.held = true;
        CHECK(s.consume(cross, now + 0.70));
        CHECK(!s.active());
        CHECK(s.mode() == UiMode::LabelsHidden);
        // ...and is swallowed until everything is released + 200 ms.
        now = now + 0.70;
        CHECK(s.consume(cross, now));                 // still held
        CHECK(s.consume(released, now + 0.05));       // just released
        CHECK(s.consume(released, now + 0.24));       // < 200 ms
        CHECK(!s.consume(released, now + 0.30));      // released long enough

        // Analog exit: a trigger past 25 % (a rising edge) leaves.
        SaverState a;
        a.enter(10.0);
        SaverInput analog;
        analog.analog_high = true;
        a.tick(10.0, 0.016);
        CHECK(a.consume(analog, 10.5));
        CHECK(!a.active());

        // Reversing mid-animation: progress follows the spring back down
        // without ever popping past its target.
        SaverState r;
        r.enter(0.0);
        for (int i = 0; i < 120; ++i) r.tick(0.0, 1.0 / 60.0);
        CHECK(r.progress() > 0.95f);
        r.consume(SaverInput{.pressed = true, .held = true}, 1.0);
        float previous = r.progress();
        for (int i = 0; i < 40; ++i) {
            r.tick(1.0, 1.0 / 60.0);
            CHECK(r.progress() <= previous + 0.001f);
            CHECK(r.progress() >= -0.01f && r.progress() <= 1.01f);
            previous = r.progress();
        }
        CHECK(r.progress() < 0.2f);
    }

    // ---- 100 enter/exit cycles leave no residue -------------------------
    {
        using nimbus::SaverInput;
        using nimbus::SaverState;
        using nimbus::UiMode;
        SaverState s;
        SaverInput none;
        SaverInput press;
        press.pressed = true;
        press.held = true;
        for (int cycle = 0; cycle < 100; ++cycle) {
            const double base = 200.0 + cycle * 4.0;
            s.enter(base);
            for (int i = 0; i < 90; ++i) s.tick(base + i / 60.0, 1.0 / 60.0);
            CHECK(s.progress() > 0.99f);
            CHECK(s.consume(none, base + 1.6));          // settled, no input
            CHECK(s.active());
            CHECK(s.consume(press, base + 1.7));         // any input exits
            CHECK(s.mode() == UiMode::Normal);
            for (int i = 0; i < 40; ++i) s.tick(base + 1.8 + i / 60.0, 1.0 / 60.0);
            CHECK(s.progress() < 0.05f);
            // Swallow ends once everything is released and 200 ms have passed.
            CHECK(s.consume(none, base + 2.6));
            CHECK(s.consume(none, base + 3.6) == false);
        }
    }

    // ---- version comparator (GitHub release probe) -----------------------
    {
        using nimbus::compare_versions;
        using nimbus::parse_version_triple;
        using nimbus::version_is_newer;
        std::string out;
        // Equal versions, leading zeros irrelevant.
        CHECK(!version_is_newer("01.200.001", "01.200.001", out));
        CHECK(out == "01.200.001");
        CHECK(!version_is_newer("1.200.1", "01.200.001", out));
        // Older remote.
        CHECK(!version_is_newer("01.200.000", "01.200.001", out));
        CHECK(out == "01.200.000");
        CHECK(!version_is_newer("01.199.999", "01.200.001", out));
        // Newer remote, in each component.
        CHECK(version_is_newer("01.200.002", "01.200.001", out));
        CHECK(version_is_newer("01.201.000", "01.200.001", out));
        CHECK(out == "01.201.000");
        CHECK(version_is_newer("02.000.000", "01.200.001", out));
        // 'v' prefix and a tag wrapped in words.
        CHECK(version_is_newer("v1.2.4", "1.2.3", out));
        CHECK(out == "01.002.004");
        CHECK(version_is_newer("release 1.2.4", "1.2.3", out));
        // Two-component and garbage tags are rejected, not compared as 1.2.0.
        CHECK(!version_is_newer("1.3", "1.2.3", out));
        CHECK(out.empty());
        CHECK(!version_is_newer("v01.200", "01.200.001", out));
        CHECK(!version_is_newer("latest", "1.2.3", out));
        CHECK(!version_is_newer("", "1.2.3", out));
        CHECK(!version_is_newer("01..200.1", "1.2.3", out));
        // A date is not a version, and a fourth component disqualifies the tag.
        CHECK(!version_is_newer("2026-12-07", "1.2.3", out));
        CHECK(!version_is_newer("1.2.3.4", "1.2.3", out));
        // The comparator itself.
        std::array<int, 3> a{1, 2, 3}, b{1, 2, 4};
        CHECK(compare_versions(a, b) < 0 && compare_versions(b, a) > 0 &&
              compare_versions(a, a) == 0);
        CHECK(parse_version_triple("v01.200.001", a) && a[0] == 1 && a[1] == 200 && a[2] == 1);
    }

    std::printf("nimbus tests passed\n");
    return 0;
}
