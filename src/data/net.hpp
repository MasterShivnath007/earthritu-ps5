#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <pthread.h>
#include <queue>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace nimbus {

enum class FetchKind : int {
    WeatherGrid = 1,
    WeatherPoint = 2,
    Flights = 3,
    Cyclones = 4,
    TleGroup = 5,
    Satcat = 6,
    Tile = 7,
    WorldFlights = 8,
    Geocode = 9,
    WeatherMet = 10,
    WeatherGfs = 11,
    WeatherGfsField = 12,
    WeatherGfsCloud = 18,
    WeatherGfsPressure = 21,
    VersionCheck = 22,
    // The 2 m temperature field from the NCSS NetCDF service: the OPeNDAP "Best"
    // aggregation behind WeatherGfsTemp served a run weeks out of date.
    CurrentTemp = 24,
    GisCloudIodc = 19,
    GisCloud = 13,
    GisRain = 14,
    GisCloudWest = 15,
    GisCloudHimawari = 16,
    GisCloudMeteosat = 17,
};

struct FetchRequest {
    uint64_t token = 0;
    FetchKind kind = FetchKind::WeatherGrid;
    std::string url;
    std::string cache_key;  // relative to <data>/cache, empty = no cache
    bool decode_image = false;
    int priority = 10;
    size_t max_bytes = 8 * 1024 * 1024;
    double max_cache_age = -1.0;  // seconds; <0 = cache never expires
    // Tiles only: the tile level generation this request belongs to.  The
    // worker drops a tile job whose epoch is behind the latest one before it
    // spends a read_file / decode on imagery the camera has already left.
    uint32_t epoch = 0;
};

struct FetchResult {
    uint64_t token = 0;
    FetchKind kind = FetchKind::WeatherGrid;
    int http_status = 0;
    bool ok = false;
    bool from_cache = false;
    std::vector<uint8_t> body;
    std::vector<uint8_t> pixels;
    int width = 0;
    int height = 0;
    std::string url;
    std::string error;
};

class NetClient {
public:
    NetClient() = default;
    ~NetClient();
    NetClient(const NetClient &) = delete;
    NetClient &operator=(const NetClient &) = delete;

    bool init(std::string data_dir, std::string ca_path, int workers = 3);
    void shutdown();
    bool enqueue(FetchRequest request);
    // allow_tile=false leaves tile results in the queue and serves the next
    // non-tile one, so a burst of decoded tiles cannot all land in one frame.
    bool poll(FetchResult &result, bool allow_tile = true);
    // Bumped by the tile owner whenever the level changes; tile jobs carrying
    // an older epoch are discarded by the worker before any decode work.
    void set_tile_epoch(uint32_t epoch) { tile_epoch_.store(epoch); }
    void set_online(bool online) { online_ = online; }
    // Root of the shipped tile pack (/app0/tilepack on the console).
    void set_pack_root(std::string root) { pack_root_ = std::move(root); }
    bool online() const { return online_; }
    int pending() const;

private:
    struct Job {
        FetchRequest request;
        uint64_t order = 0;
    };
    struct Compare {
        bool operator()(const Job &a, const Job &b) const {
            if (a.request.priority != b.request.priority) return a.request.priority < b.request.priority;
            return a.order > b.order;
        }
    };

    void worker_main();
    static void *worker_entry(void *self);
    FetchResult perform(const FetchRequest &request) const;
    std::string cache_path(const std::string &key) const;
    std::string pack_path(const std::string &key) const;
    bool read_file(const std::string &path, std::vector<uint8_t> &out) const;
    double file_age(const std::string &path) const;
    bool write_file(const std::string &path, const std::vector<uint8_t> &data) const;

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable done_;
    std::priority_queue<Job, std::vector<Job>, Compare> queue_;
    std::vector<FetchResult> results_;
    std::atomic<uint32_t> tile_epoch_{0};
    int stale_tile_jobs_ = 0;   // tile jobs dropped at pop, for the trace
    std::vector<pthread_t> workers_;
    std::unordered_set<std::string> active_urls_;
    bool stopping_ = false;
    bool online_ = true;
    uint64_t next_order_ = 0;
    std::string data_dir_;
    std::string pack_root_;
    std::string ca_path_;
    int worker_count_ = 3;
};

}  // namespace nimbus
