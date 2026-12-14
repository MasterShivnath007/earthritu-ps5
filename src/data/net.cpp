#include "data/net.hpp"

#ifndef NIMBUS_PS5
#include <curl/curl.h>
#else
extern "C" {
int sceNetInit(void);
int sceNetPoolCreate(const char *name, int size, int flags);
int sceSslInit(size_t pool_size);
int sceHttpInit(int net_pool, int ssl_context, size_t pool_size);
int sceHttpCreateTemplate(int context, const char *user_agent, int http_version, int auto_proxy);
int sceHttpSetResponseHeaderMaxSize(int template_id, size_t size);
int sceHttpSetConnectTimeOut(int id, unsigned int usec);
int sceHttpSetResolveTimeOut(int id, unsigned int usec);
int sceHttpSetSendTimeOut(int id, unsigned int usec);
int sceHttpSetRecvTimeOut(int id, unsigned int usec);
int sceHttpCreateConnectionWithURL(int template_id, const char *url, int keep_alive);
int sceHttpDeleteConnection(int connection);
int sceHttpCreateRequestWithURL(int connection, int method, const char *url,
                                unsigned long long content_length);
int sceHttpDeleteRequest(int request);
int sceHttpSendRequest(int request, const void *data, size_t size);
int sceHttpGetStatusCode(int request, int *status);
int sceHttpGetResponseContentLength(int request, int *known, unsigned long long *length);
int sceHttpReadData(int request, void *data, size_t size);
int sceHttpsSetSslCallback(int template_id, void *callback, void *user_arg);
}
static int ps5_ssl_callback(void) { return 0; }
#endif

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <map>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <queue>
#include <thread>
#include <unordered_set>

#include <sys/stat.h>
#include <unistd.h>
#include <ctime>

#include "diag/trace.hpp"
#include "stb_image.h"

namespace nimbus {

namespace {

const char *kUserAgent =
    "EarthRituPS5/1.0 (native PS5 homebrew; +https://github.com/MasterShivnath007/earthritu-ps5)";

#ifndef NIMBUS_PS5
size_t write_body(char *ptr, size_t size, size_t nmemb, void *userdata) {
    auto *body = static_cast<std::vector<uint8_t> *>(userdata);
    const size_t bytes = size * nmemb;
    if (body->size() + bytes > 12 * 1024 * 1024) return 0;
    body->insert(body->end(), reinterpret_cast<uint8_t *>(ptr),
                 reinterpret_cast<uint8_t *>(ptr) + bytes);
    return bytes;
}
#endif

bool http_get(const std::string &url, const std::string &ca_path, std::vector<uint8_t> &body,
              int &status_out, std::string &error) {
#ifndef NIMBUS_PS5
    CURL *curl = curl_easy_init();
    if (!curl) { error = "curl_easy_init failed"; return false; }
    char error_buffer[CURL_ERROR_SIZE] = {0};
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 25L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, kUserAgent);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_body);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, error_buffer);
    if (!ca_path.empty()) curl_easy_setopt(curl, CURLOPT_CAINFO, ca_path.c_str());
    const CURLcode code = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);
    status_out = static_cast<int>(status);
    if (code != CURLE_OK) {
        error = error_buffer[0] ? error_buffer : curl_easy_strerror(code);
        return false;
    }
    if (status < 200 || status >= 300) {
        error = "HTTP " + std::to_string(status);
        return false;
    }
    return !body.empty();
#else
    (void)ca_path;
    // trivially destructible: a thread_local object with a destructor would
    // need __cxa_thread_atexit_impl, which the payload SDK does not export.
    struct Connection {
        char host[80];
        int id;
    };
    struct Session {
        bool ready = false;
        int template_id = -1;
        Connection connections[8]{};
        int connection_count = 0;
    };
    static thread_local Session session;
    if (!session.ready) {
        const int net_pool = sceNetPoolCreate("nimbus-net", 512 * 1024, 0);
        const int ssl_context = sceSslInit(384 * 1024);
        const int http_context = sceHttpInit(net_pool, ssl_context, 256 * 1024);
        if (net_pool < 0 || ssl_context < 0 || http_context < 0) {
            error = "sceHttpInit failed";
            return false;
        }
        session.template_id =
            sceHttpCreateTemplate(http_context, kUserAgent, 2, 1);
        if (session.template_id < 0) {
            error = "sceHttpCreateTemplate failed";
            return false;
        }
        sceHttpSetResponseHeaderMaxSize(session.template_id, 0x4000);
        for (int id : {session.template_id}) {
            sceHttpSetConnectTimeOut(id, 10 * 1000 * 1000);
            sceHttpSetResolveTimeOut(id, 10 * 1000 * 1000);
            sceHttpSetSendTimeOut(id, 25 * 1000 * 1000);
            sceHttpSetRecvTimeOut(id, 25 * 1000 * 1000);
        }
        (void)sceHttpsSetSslCallback(session.template_id, (void *)ps5_ssl_callback, nullptr);
        session.ready = true;
    }
    // Reuse one TLS connection per host.  Creating a connection per tile paid
    // a full handshake for every 256 px image, which is what made the map take
    // minutes on a console connection.
    std::string host;
    const auto scheme = url.find("://");
    if (scheme != std::string::npos) {
        const auto start = scheme + 3;
        const auto slash = url.find('/', start);
        host = url.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
    }
    int connection = -1;
    for (int i = 0; i < session.connection_count; ++i)
        if (host == session.connections[i].host) connection = session.connections[i].id;
    if (connection < 0) {
        connection = sceHttpCreateConnectionWithURL(session.template_id, url.c_str(), 0);
        if (connection < 0) {
            error = "sceHttpCreateConnection failed";
            return false;
        }
        if (session.connection_count < 8 && host.size() < sizeof(session.connections[0].host)) {
            Connection &slot = session.connections[session.connection_count++];
            std::snprintf(slot.host, sizeof(slot.host), "%s", host.c_str());
            slot.id = connection;
        }
    }
    const int request = sceHttpCreateRequestWithURL(connection, 0, url.c_str(), 0);
    if (request < 0) {
        sceHttpDeleteConnection(connection);
        error = "sceHttpCreateRequest failed";
        return false;
    }
    int status = -1;
    bool ok = false;
    if (sceHttpSendRequest(request, nullptr, 0) >= 0 &&
        sceHttpGetStatusCode(request, &status) >= 0) {
        status_out = status;
        if (status >= 200 && status < 300) {
            int known = 1;
            unsigned long long expected = 0;
            if (sceHttpGetResponseContentLength(request, &known, &expected) < 0) {
                known = 1;
                expected = 0;
            }
            // sceHttpGetResponseContentLength() sets known=1 when it has a
            // length, so testing known==0 reserved 64 KiB for every body and
            // grew the vector by doubling: the 11 MB GFS fields reallocated
            // through 16/32 MB peaks.  Reserve the reported length (bounded by
            // the same 12 MB cap enforced on the read loop below) and fall back
            // to a small seed that the vector can still grow from.
            (void)known;
            body.reserve(expected > 0 && expected <= 12 * 1024 * 1024
                             ? static_cast<size_t>(expected)
                             : 65536);
            std::vector<uint8_t> buffer(64 * 1024);
            for (;;) {
                const int got = sceHttpReadData(request, buffer.data(),
                                                static_cast<int>(buffer.size()));
                if (got == 0) break;
                // The SDK contract is "at most size bytes", but a bad return
                // larger than the buffer would make the insert read past the
                // 64 KiB buffer and corrupt the heap - which surfaced as a
                // SIGILL minutes later in an unrelated allocation.
                if (got < 0 || got > static_cast<int>(buffer.size())) {
                    error = "sceHttpReadData failed";
                    body.clear();
                    break;
                }
                body.insert(body.end(), buffer.data(), buffer.data() + got);
                if (body.size() > 12 * 1024 * 1024) {
                    error = "response too large";
                    body.clear();
                    break;
                }
            }
            if (!body.empty() && error.empty()) ok = true;
        } else {
            error = "HTTP " + std::to_string(status);
        }
    } else {
        error = "sceHttpSendRequest failed";
    }
    const bool keep_connection = ok;
    sceHttpDeleteRequest(request);
    if (!keep_connection) {
        sceHttpDeleteConnection(connection);
        for (int i = 0; i < session.connection_count; ++i) {
            if (session.connections[i].id != connection) continue;
            session.connections[i] = session.connections[--session.connection_count];
            break;
        }
    }
    return ok;
#endif
}

void pace_host(const std::string &url) {
    static std::mutex mutex;
    static std::map<std::string, std::chrono::steady_clock::time_point> next_allowed;
    std::string host;
    if (url.find("api.open-meteo.com") != std::string::npos) host = "open-meteo";
    else if (url.find("tiles.maps.eox.at") != std::string::npos) host = "eox";
    else if (url.find("adsb.lol") != std::string::npos) host = "adsb";
    else if (url.find("opensky-network.org") != std::string::npos) host = "opensky";
    if (host.empty()) return;
    const double interval = host == "open-meteo" ? 1.35 : host == "eox" ? 0.05 : 0.6;
    std::unique_lock<std::mutex> lock(mutex);
    for (;;) {
        const auto now = std::chrono::steady_clock::now();
        auto &slot = next_allowed[host];
        if (now >= slot) {
            slot = now + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                              std::chrono::duration<double>(interval));
            return;
        }
        const auto wait = slot - now;
        lock.unlock();
        std::this_thread::sleep_for(wait);
        lock.lock();
    }
}

bool make_dirs(const std::string &path) {
    std::string current;
    for (size_t i = 0; i <= path.size(); ++i) {
        if (i == path.size() || path[i] == '/') {
            if (!current.empty()) ::mkdir(current.c_str(), 0755);
        }
        if (i < path.size()) current.push_back(path[i]);
    }
    return true;
}

}  // namespace

NetClient::~NetClient() { shutdown(); }

bool NetClient::init(std::string data_dir, std::string ca_path, int workers) {
#ifdef NIMBUS_PS5
    if (sceNetInit() < 0) {
        std::fprintf(stderr, "[net] sceNetInit failed\n");
        return false;
    }
#endif
    data_dir_ = std::move(data_dir);
    ca_path_ = std::move(ca_path);
    worker_count_ = std::max(1, std::min(8, workers));
    make_dirs(data_dir_ + "/cache");
#ifndef NIMBUS_PS5
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        std::fprintf(stderr, "[net] curl_global_init failed\n");
        return false;
    }
#endif
    stopping_ = false;
    // The console gives a thread started with default attributes only a
    // 64 KiB stack.  A tile download holds a 64 KiB read buffer on top of the
    // HTTP frames, which overflowed it and killed the title with SIGSEGV, so
    // every worker gets a real stack.
    pthread_attr_t attributes;
    const bool have_attributes = pthread_attr_init(&attributes) == 0;
    if (have_attributes)
        pthread_attr_setstacksize(&attributes, 2u * 1024u * 1024u);
    for (int i = 0; i < worker_count_; ++i) {
        pthread_t thread{};
        if (pthread_create(&thread, have_attributes ? &attributes : nullptr,
                           &NetClient::worker_entry, this) == 0)
            workers_.push_back(thread);
    }
    if (have_attributes)
        pthread_attr_destroy(&attributes);
    return true;
}

void *NetClient::worker_entry(void *self) {
    static_cast<NetClient *>(self)->worker_main();
    return nullptr;
}

void NetClient::shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) return;
        stopping_ = true;
    }
    wake_.notify_all();
    for (pthread_t thread : workers_)
        pthread_join(thread, nullptr);
    workers_.clear();
#ifndef NIMBUS_PS5
    curl_global_cleanup();
#endif
}

std::string NetClient::cache_path(const std::string &key) const {
    std::string clean = key;
    while (!clean.empty() && clean.front() == '/') clean.erase(clean.begin());
    return data_dir_ + "/cache/" + clean;
}

std::string NetClient::pack_path(const std::string &key) const {
    // The offline tile pack rides inside the title folder, next to assets:
    // on the console that is /app0/tilepack, written when the app is installed.
    if (pack_root_.empty()) return {};
    std::string clean = key;
    while (!clean.empty() && clean.front() == '/') clean.erase(clean.begin());
    // Requests use "tiles/<layer>/<z>/<x>_<y>"; the shipped pack is stored as
    // "<layer>/<z>/<x>_<y>" directly under tilepack/.
    if (clean.rfind("tiles/", 0) == 0) clean.erase(0, 6);
    return pack_root_ + "/" + clean;
}

bool NetClient::read_file(const std::string &path, std::vector<uint8_t> &out) const {
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (!file) return false;
    std::fseek(file, 0, SEEK_END);
    const long size = std::ftell(file);
    // A truncated or corrupt cache header must not ask for an unbounded
    // allocation; every real cache entry is under the 16 MiB request cap.
    if (size <= 0 || size > 32L * 1024L * 1024L) { std::fclose(file); return false; }
    std::fseek(file, 0, SEEK_SET);
    out.resize(static_cast<size_t>(size));
    const size_t read = std::fread(out.data(), 1, out.size(), file);
    std::fclose(file);
    out.resize(read);
    return read > 0;
}

double NetClient::file_age(const std::string &path) const {
    struct stat info;
    if (::stat(path.c_str(), &info) != 0) return 1e18;
    return std::max(0.0, std::difftime(std::time(nullptr), info.st_mtime));
}

bool NetClient::write_file(const std::string &path, const std::vector<uint8_t> &data) const {
    const std::string directory = path.substr(0, path.find_last_of('/'));
    if (!directory.empty()) make_dirs(directory);
    const std::string temporary = path + ".tmp";
    std::FILE *file = std::fopen(temporary.c_str(), "wb");
    if (!file) return false;
    const size_t written = std::fwrite(data.data(), 1, data.size(), file);
    std::fclose(file);
    if (written != data.size()) {
        std::remove(temporary.c_str());
        return false;
    }
    std::remove(path.c_str());
    if (std::rename(temporary.c_str(), path.c_str()) != 0) {
        std::remove(temporary.c_str());
        return false;
    }
    return true;
}

bool NetClient::enqueue(FetchRequest request) {
    {
        std::lock_guard<std::mutex> guard(mutex_);
        if (queue_.size() > 256) return false;  // never let a slow link build a backlog
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) return false;
        if (!request.url.empty() && active_urls_.find(request.url) != active_urls_.end())
            return false;
        if (queue_.size() > 300) return false;
        if (!request.url.empty()) active_urls_.insert(request.url);
        queue_.push({std::move(request), next_order_++});
    }
    wake_.notify_one();
    return true;
}

FetchResult NetClient::perform(const FetchRequest &request) const {
    FetchResult result;
    result.token = request.token;
    result.kind = request.kind;
    result.url = request.url;

    std::vector<uint8_t> cached;
    bool have_cache = false;
    bool fresh_cache = false;
    if (!request.cache_key.empty()) {
        have_cache = read_file(cache_path(request.cache_key), cached);
        if (have_cache) {
            const double age = file_age(cache_path(request.cache_key));
            fresh_cache = request.max_cache_age < 0.0 || age <= request.max_cache_age;
        }
        if (!have_cache) {
            // The shipped pack is the second place to look: a packed tile is
            // local storage, so the map never waits on the link for it.  It
            // flows through the same decode path as a network tile.
            const std::string packed_path = pack_path(request.cache_key);
            if (!packed_path.empty() && read_file(packed_path, cached)) {
                have_cache = true;
                fresh_cache = true;
            }
        }
    }
    if (have_cache && fresh_cache) {
        // Move the 11 MiB GFS bodies instead of copying them; two concurrent
        // fields plus the parse copy otherwise triple the peak.
        result.body = std::move(cached);
        result.ok = true;
        result.from_cache = true;
        result.http_status = 200;
    } else {
        if (!online_) {
            if (have_cache) {
                result.body = std::move(cached);
                result.ok = true;
                result.from_cache = true;
                result.http_status = 200;
            } else {
                result.error = "offline";
            }
            return result;
        }
        pace_host(request.url);
        std::vector<uint8_t> body;
        int status = 0;
        std::string http_error;
        if (!http_get(request.url, ca_path_, body, status, http_error)) {
            result.http_status = status;
            result.error = http_error;
            if (have_cache) {
                result.body = std::move(cached);
                result.ok = true;
                result.from_cache = true;
                result.http_status = 200;
            }
            return result;
        }
        if (body.size() > request.max_bytes) {
            result.error = "response too large";
            return result;
        }
        result.body = std::move(body);
        result.ok = true;
        if (!request.cache_key.empty()) write_file(cache_path(request.cache_key), result.body);
    }

    if (request.decode_image && result.ok) {
        diag::ProfileScope scope("tile_decode");
        scope.set_detail("bytes=%zu", result.body.size());
        int width = 0, height = 0, channels = 0;
        unsigned char *pixels = stbi_load_from_memory(
            result.body.data(), static_cast<int>(result.body.size()), &width, &height, &channels, 4);
        if (!pixels) {
            result.ok = false;
            result.error = "image decode failed";
            return result;
        }
        result.width = width;
        result.height = height;
        result.pixels.assign(pixels, pixels + static_cast<size_t>(width) * height * 4);
        stbi_image_free(pixels);
    }
    return result;
}

void NetClient::worker_main() {
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            if (stopping_ && queue_.empty()) return;
            job = queue_.top();
            queue_.pop();
        }
        // A tile job from a level the camera has already left costs a cache
        // read and a full image decode for imagery that can never be drawn.
        // Drop it here, before any of that work, and let the owner re-ask at
        // the current level if it still wants the tile.
        if (job.request.kind == FetchKind::Tile && job.request.epoch != tile_epoch_.load()) {
            std::lock_guard<std::mutex> lock(mutex_);
            active_urls_.erase(job.request.url);
            ++stale_tile_jobs_;
            continue;
        }
        // Large GFS text fetches are the only background work at the 15-minute
        // refresh; log their worker-side start/finish so a crash before the
        // main-thread parse still says which fetch was in flight.
        const bool trace_fetch = job.request.kind != FetchKind::Tile;
        if (trace_fetch)
            diag::eventf("net fetch begin kind=%d", static_cast<int>(job.request.kind));
        FetchResult result = perform(job.request);
        if (trace_fetch)
            diag::eventf("net fetch done kind=%d ok=%d bytes=%zu",
                         static_cast<int>(job.request.kind), result.ok ? 1 : 0,
                         result.body.size());
        {
            std::lock_guard<std::mutex> lock(mutex_);
            active_urls_.erase(job.request.url);
            results_.push_back(std::move(result));
        }
        done_.notify_one();
    }
}

bool NetClient::poll(FetchResult &result, bool allow_tile) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (results_.empty()) return false;
    if (!allow_tile && results_.front().kind == FetchKind::Tile) {
        // Leave the tile in the queue and serve the next non-tile result;
        // the tick that finds room picks the tile up on a later frame.
        for (size_t i = 0; i < results_.size(); ++i) {
            if (results_[i].kind == FetchKind::Tile) continue;
            result = std::move(results_[i]);
            results_.erase(results_.begin() + static_cast<std::ptrdiff_t>(i));
            return true;
        }
        return false;
    }
    result = std::move(results_.front());
    results_.erase(results_.begin());
    return true;
}

int NetClient::pending() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<int>(queue_.size() + results_.size());
}

}  // namespace nimbus
