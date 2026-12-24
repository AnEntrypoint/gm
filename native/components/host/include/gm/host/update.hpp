#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>

#include "deoxidene/result.hpp"
#include "gm/json.hpp"
#include "gmnew_build_info.hpp"

namespace gm::host {

inline constexpr bool build_is_clean() { return kBuildState == "clean"; }
inline constexpr std::string_view kDefaultUpdateUrl =
    "https://github.com/AnEntrypoint/gm/releases/latest/download/manifest.json";
inline constexpr std::string_view kLegacyUpdateUrl =
    "https://github.com/AnEntrypoint/gm/releases/download/latest/manifest.json";
inline constexpr std::chrono::minutes kUpdateInterval{15};

struct ManifestAsset {
    std::string file;
    std::string sha256;
    std::string version;
    std::uintmax_t size = 0;
    std::optional<std::int64_t> committed;
};

struct Manifest {
    std::string version;
    std::string commit;
    std::string built;
    std::string repo;
    std::map<std::string, ManifestAsset> assets;
};

struct ManifestReply {
    bool not_modified = false;
    std::string body;
    std::string etag;
};

using ManifestFetcher = std::function<deoxidene::Result<ManifestReply, std::string>(
    const std::string& url, const std::string& etag, const std::filesystem::path& scratch)>;

deoxidene::Result<ManifestReply, std::string> fetch_manifest_over_http(const std::string& url, const std::string& etag,
                                                                       const std::filesystem::path& scratch);

using UpdateLog = std::function<void(std::string_view)>;

struct UpdatePolicy {
    std::string url = std::string(kDefaultUpdateUrl);
    std::filesystem::path install_dir;
    std::string current_version = std::string(kBuildVersion);
    std::optional<std::int64_t> committed;
    std::chrono::minutes interval = kUpdateInterval;
    bool enabled = true;
    std::string disabled_reason;
    bool force = false;
    ManifestFetcher fetch = fetch_manifest_over_http;
    UpdateLog log;
};

struct UpdateState {
    std::int64_t checked_ms = 0;
    std::string etag;
    std::string version;
    std::string manifest;
    std::string asset_sha;
};

struct UpdateResult {
    bool ok = false;
    bool updated = false;
    std::string from;
    std::string to;
    std::string commit;
    std::string manifest;
    std::string status;
    std::string error;
    std::string pruned;

    json::Value to_json() const;
};

std::string target_name();
std::string executable_name();
std::string core_executable_name();
deoxidene::Result<Manifest, std::string> parse_manifest(std::string_view text);
UpdatePolicy policy_from_environment(const std::filesystem::path& install_dir);
UpdateResult update_now(const UpdatePolicy& policy);
void cancel_download();
UpdateState read_update_state(const std::filesystem::path& install_dir);
bool write_update_state(const std::filesystem::path& install_dir, const UpdateState& state);
bool checked_recently(const UpdateState& state, std::int64_t now_ms, std::chrono::minutes interval);
std::chrono::milliseconds next_check_delay(const UpdatePolicy& policy);
std::optional<std::string> etag_from_headers(std::string_view headers);
class UpdateLock {
public:
    UpdateLock() = default;
    explicit UpdateLock(std::intptr_t handle) : handle_(handle) {}
    UpdateLock(UpdateLock&& other) noexcept : handle_(other.handle_) { other.handle_ = kNone; }
    UpdateLock& operator=(UpdateLock&& other) noexcept {
        if (this != &other) {
            release();
            handle_ = other.handle_;
            other.handle_ = kNone;
        }
        return *this;
    }
    UpdateLock(const UpdateLock&) = delete;
    UpdateLock& operator=(const UpdateLock&) = delete;
    ~UpdateLock() { release(); }
    bool valid() const { return handle_ != kNone; }

private:
    static constexpr std::intptr_t kNone = -1;
    void release();
    std::intptr_t handle_ = kNone;
};

std::optional<UpdateLock> acquire_file_lock(const std::filesystem::path& file);
std::optional<UpdateLock> acquire_update_lock(const std::filesystem::path& install_dir);
std::optional<std::string> install_staged(const std::filesystem::path& staged_root,
                                          const std::filesystem::path& install_dir,
                                          const std::function<bool(std::string_view)>& allow = {});
std::optional<std::filesystem::path> install_root_of(const std::filesystem::path& version_dir);
std::string linked_version(const std::filesystem::path& root);
std::filesystem::path stable_executable(const std::filesystem::path& executable);
struct PruneResult {
    std::vector<std::string> removed;
    std::vector<std::string> in_use;
    std::uintmax_t bytes = 0;
    std::string skipped;
};

PruneResult prune_versions(const std::filesystem::path& root, const std::string& current, const std::string& previous);
std::optional<std::string> switch_version(const std::filesystem::path& staged_root, const std::filesystem::path& root, const std::string& version, PruneResult* pruned = nullptr);
std::string describe_prune(const PruneResult& pruned);
int run_update_command(bool automatic);
struct PlaywriterFollow {
    bool deferred = false;
    std::optional<std::string> error;
};

PlaywriterFollow follow_playwriter(const std::filesystem::path& root);

}
