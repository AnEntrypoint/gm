#include "gm/target.hpp"
#include "gm/host/update.hpp"
#include "gm/file.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <array>
#include <condition_variable>
#include <cstring>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <system_error>
#include <vector>

#include "gm/host/child.hpp"
#include "gm/mcp.hpp"
#include "gm/proc.hpp"

#if defined(_WIN32)
#include <process.h>
#include <windows.h>
#else
#include <signal.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace gm::host {

namespace {

namespace fs = std::filesystem;

constexpr std::uint64_t kManifestTimeoutMs = 90000;
constexpr std::uint64_t kArchiveTimeoutMs = 900000;
constexpr std::uint64_t kVerifyTimeoutMs = 30000;
constexpr std::string_view kStagingName = ".gmnew-staging";
constexpr std::string_view kDownloadsName = ".gmnew-downloads";
constexpr std::string_view kPreviousName = ".gmnew-previous";
constexpr std::string_view kCurrentName = "current";
constexpr std::string_view kStateName = ".gmnew-update.json";
constexpr std::string_view kLockName = ".gmnew-update.lock";
constexpr std::string_view kLockFileName = ".gmnew-update.flock";
constexpr std::chrono::minutes kLockStale{30};
constexpr std::string_view kEtagHeader = "etag:";
constexpr std::string_view kSharedDirectories[] = {"leaves", "skills", "defaults"};

struct Rename {
    fs::path from;
    fs::path to;
};

class ScopedRemoval {
public:
    explicit ScopedRemoval(fs::path path) : path_(std::move(path)) {}
    ~ScopedRemoval() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }
    ScopedRemoval(const ScopedRemoval&) = delete;
    ScopedRemoval& operator=(const ScopedRemoval&) = delete;

private:
    fs::path path_;
};

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

std::string text_member(const json::Value& object, std::string_view key) {
    const json::Value* value = object.find(key);
    return value != nullptr && value->is_string() ? value->as_string() : std::string{};
}

std::string url_base(const std::string& url) {
    const std::size_t slash = url.rfind('/');
    return slash == std::string::npos ? url : url.substr(0, slash);
}

bool plain_file_name(std::string_view name) {
    return !name.empty() && name != "." && name != ".." && name.find_first_of("/\\") == std::string_view::npos;
}

std::string failure_of(const std::string& what, const proc::Outcome& outcome) {
    if (!outcome.started) return what + ": the tool did not start";
    if (outcome.timed_out) return what + ": timed out";
    std::string detail = outcome.err.empty() ? outcome.out : outcome.err;
    while (!detail.empty() && std::isspace(static_cast<unsigned char>(detail.back()))) detail.pop_back();
    if (detail.size() > 240) detail.resize(240);
    return what + " failed (exit " + std::to_string(outcome.exit_code) + ")" + (detail.empty() ? std::string{} : ": " + detail);
}

std::string_view trimmed(std::string_view text) {
    const std::size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    const std::size_t last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::optional<std::int64_t> parse_int64(std::string_view text) {
    std::int64_t number = 0;
    const char* last = text.data() + text.size();
    const auto [end, error] = std::from_chars(text.data(), last, number);
    if (error != std::errc{} || end != last) return std::nullopt;
    return number;
}

std::optional<std::int64_t> build_number(std::string_view version) {
    const std::size_t dash = version.rfind('-');
    if (dash == std::string_view::npos) return std::nullopt;
    return parse_int64(version.substr(dash + 1));
}

enum class Order { Newer, Same, Older, Unordered };

template <typename T>
Order order_of(T published, T installed) {
    if (published > installed) return Order::Newer;
    return published == installed ? Order::Same : Order::Older;
}

Order order_against(const UpdatePolicy& policy, const ManifestAsset& asset) {
    if (policy.committed && asset.committed) return order_of(*asset.committed, *policy.committed);
    const std::optional<std::int64_t> installed = build_number(policy.current_version);
    const std::optional<std::int64_t> published = build_number(asset.version);
    if (!installed || !published || *installed == 1) return Order::Unordered;
    return order_of(*published, *installed);
}

std::mutex download_mutex;
std::condition_variable download_finished;
std::vector<std::shared_ptr<proc::Child>> active_downloads;

struct Transfer {
    std::shared_ptr<proc::Child> child;
    fs::path out;
    std::uint64_t base;
    fs::path part;
};

std::string megabytes(std::uint64_t bytes) {
    std::ostringstream text;
    text << std::fixed << std::setprecision(1) << static_cast<double>(bytes) / 1048576.0 << " MB";
    return text.str();
}

struct TransferRegistration {
    std::vector<std::shared_ptr<proc::Child>> children;

    explicit TransferRegistration(const std::vector<Transfer>& transfers) {
        std::lock_guard lock(download_mutex);
        for (const Transfer& transfer : transfers) {
            children.push_back(transfer.child);
            active_downloads.push_back(transfer.child);
        }
    }

    ~TransferRegistration() {
        {
            std::lock_guard lock(download_mutex);
            for (const auto& child : children) std::erase(active_downloads, child);
        }
        download_finished.notify_all();
    }
};

std::optional<std::uint64_t> probe_size(const std::string& url, const fs::path& scratch) {
    const fs::path probe = scratch / "size.probe";
    const fs::path headers = scratch / "size.headers";
    std::error_code ec;
    fs::remove(headers, ec);
    auto spawned = proc::Child::spawn({"curl", "-fsSL", "--max-time", "60", "-r", "0-0", "-o", probe.string(), "-D", headers.string(), url});
    if (!spawned) return std::nullopt;
    const TransferRegistration registration(std::vector<Transfer>{Transfer{*spawned, probe, 0, probe}});
    const std::optional<int> exit_code = (*spawned)->wait_for(std::chrono::seconds(90));
    fs::remove(probe, ec);
    if (!exit_code) {
        (*spawned)->kill();
        (*spawned)->wait_for(std::chrono::seconds(10));
        fs::remove(headers, ec);
        return std::nullopt;
    }
    const std::string header_text = gm::read_binary(headers);
    fs::remove(headers, ec);
    if (*exit_code != 0) return std::nullopt;
    std::optional<std::uint64_t> total;
    std::istringstream lines(header_text);
    for (std::string line; std::getline(lines, line);) {
        if (lower(line).rfind("content-range:", 0) != 0) continue;
        const std::size_t slash = line.rfind('/');
        if (slash == std::string::npos) continue;
        const std::string digits(trimmed(line.substr(slash + 1)));
        std::uint64_t value = 0;
        const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), value);
        if (error == std::errc() && end == digits.data() + digits.size()) total = value;
    }
    return total;
}

std::string rate_text(double megabytes_received, double seconds) {
    std::ostringstream text;
    text << std::fixed << std::setprecision(1) << megabytes_received / (std::max)(seconds, 0.001) << " MB/s";
    return text.str();
}

constexpr std::chrono::seconds kStallTimeout{120};
constexpr std::uint64_t kDownloadAttempts = 3;

std::optional<std::string> run_transfers(std::vector<Transfer>& transfers, std::uint64_t total, const std::string& label, const UpdateLog& log) {
    const TransferRegistration registration(transfers);
    const auto began = std::chrono::steady_clock::now();
    auto reported = began;
    auto progress_at = began;
    std::uint64_t progress_bytes = 0;
    std::vector<std::optional<int>> exited(transfers.size());
    const auto bytes_so_far = [&] {
        std::uint64_t sum = 0;
        for (const Transfer& transfer : transfers) {
            std::error_code ec;
            const auto size = fs::file_size(transfer.out, ec);
            if (!ec) sum += static_cast<std::uint64_t>(size) + transfer.base;
        }
        return sum;
    };
    const std::uint64_t held = bytes_so_far();
    const auto stop_all = [&] {
        for (Transfer& transfer : transfers) transfer.child->kill();
    };
    for (;;) {
        bool all_done = true;
        for (std::size_t i = 0; i < transfers.size(); ++i) {
            if (exited[i]) continue;
            exited[i] = transfers[i].child->wait_for(std::chrono::milliseconds(0));
            if (!exited[i]) {
                all_done = false;
            } else if (*exited[i] != 0) {
                stop_all();
                return label + " failed: a transfer exited with " + std::to_string(*exited[i]);
            }
        }
        if (all_done) break;
        const auto now = std::chrono::steady_clock::now();
        const std::uint64_t done = bytes_so_far();
        if (done != progress_bytes) {
            progress_bytes = done;
            progress_at = now;
        } else if (now - progress_at >= kStallTimeout) {
            stop_all();
            return label + " stalled: no bytes for " + std::to_string(kStallTimeout.count()) + " s";
        }
        if (log && now - reported >= std::chrono::seconds(10)) {
            reported = now;
            const double seconds = std::chrono::duration<double>(now - began).count();
            const std::string rate = rate_text(static_cast<double>(done - held) / 1048576.0, seconds);
            if (total > 0) {
                log("update: " + label + " " + std::to_string(done * 100 / total) + "% (" + megabytes(done) + " of " + megabytes(total) + ", " + rate + ")");
            } else {
                log("update: " + label + " " + megabytes(done) + " received, " + rate + " (size unknown)");
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    if (log) {
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
        const std::uint64_t got = bytes_so_far();
        log("update: " + label + " finished: " + megabytes(got) + " in " + std::to_string(static_cast<int>(seconds + 0.5)) + " s (" + rate_text(static_cast<double>(got - held) / 1048576.0, seconds) + ")");
    }
    return std::nullopt;
}

std::optional<std::string> download(const std::string& url, const fs::path& destination, const UpdateLog& log, const fs::path& parts_dir) {
    const std::string name = destination.filename().string();
    std::error_code ec;
    fs::remove(destination, ec);
    const auto total = probe_size(url, destination.parent_path());
    constexpr std::uint64_t kParallelMin = 8u << 20;
    constexpr std::uint64_t kStreams = 8;
    if (total && *total >= kParallelMin) {
        fs::create_directories(parts_dir, ec);
        const std::uint64_t chunk = (*total + kStreams - 1) / kStreams;
        std::vector<Transfer> transfers;
        std::vector<fs::path> parts;
        std::vector<Transfer> resumed;
        for (std::uint64_t i = 0; i < kStreams; ++i) {
            const std::uint64_t first = i * chunk;
            if (first >= *total) break;
            const std::uint64_t last = (std::min)(*total, first + chunk) - 1;
            const std::uint64_t expected = last - first + 1;
            const fs::path part = parts_dir / (name + ".part" + std::to_string(i));
            parts.push_back(part);
            const fs::path leftover = parts_dir / (name + ".part" + std::to_string(i) + ".tail");
            if (fs::exists(leftover, ec)) {
                std::ofstream grow(part, std::ios::binary | std::ios::app);
                std::ifstream tail(leftover, std::ios::binary);
                grow << tail.rdbuf();
                grow.close();
                tail.close();
                fs::remove(leftover, ec);
            }
            std::uint64_t have = fs::exists(part, ec) ? static_cast<std::uint64_t>(fs::file_size(part, ec)) : 0;
            if (have > expected) {
                fs::remove(part, ec);
                have = 0;
            }
            if (have == expected) continue;
            const fs::path tail = parts_dir / (name + ".part" + std::to_string(i) + ".tail");
            fs::remove(tail, ec);
            auto spawned = proc::Child::spawn({"curl", "-fsSL", "--speed-limit", "1024", "--speed-time", "120", "-r", std::to_string(first + have) + "-" + std::to_string(last), "-o", tail.string(), url});
            if (!spawned) {
                for (Transfer& transfer : transfers) transfer.child->kill();
                return "download " + url + ": " + spawned.error();
            }
            transfers.push_back(Transfer{*spawned, tail, have, part});
        }
        if (log) {
            std::uint64_t already = 0;
            for (const fs::path& part : parts) already += fs::exists(part, ec) ? static_cast<std::uint64_t>(fs::file_size(part, ec)) : 0;
            log("update: downloading " + name + " (" + megabytes(*total) + " in " + std::to_string(parts.size()) + " ranges; " + megabytes(already) + " already held)");
        }
        if (!transfers.empty()) {
            const auto error = run_transfers(transfers, *total, name, log);
            for (const Transfer& transfer : transfers) {
                std::ofstream grow(transfer.part, std::ios::binary | std::ios::app);
                std::ifstream tail(transfer.out, std::ios::binary);
                grow << tail.rdbuf();
                grow.close();
                tail.close();
                fs::remove(transfer.out, ec);
            }
            if (error) return "download " + url + ": " + *error;
        }
        for (std::size_t i = 0; i < parts.size(); ++i) {
            const std::uint64_t first = i * chunk;
            const std::uint64_t expected = (std::min)(*total, first + chunk) - first;
            std::error_code size_ec;
            if (static_cast<std::uint64_t>(fs::file_size(parts[i], size_ec)) != expected || size_ec) return "download " + url + ": range " + std::to_string(i) + " is short; the next attempt resumes it";
        }
        {
            std::ofstream joined(destination, std::ios::binary | std::ios::trunc);
            for (const fs::path& part : parts) {
                std::ifstream in(part, std::ios::binary);
                joined << in.rdbuf();
            }
            if (!joined) return "download " + url + ": cannot write " + destination.string();
        }
        std::error_code size_ec;
        if (fs::file_size(destination, size_ec) != *total || size_ec) return "download " + url + ": the joined archive is not " + std::to_string(*total) + " bytes";
        for (const fs::path& part : parts) fs::remove(part, ec);
        return std::nullopt;
    }
    auto spawned = proc::Child::spawn({"curl", "-fsSL", "--speed-limit", "1024", "--speed-time", "120", "-o", destination.string(), url});
    if (!spawned) return "download " + url + ": " + spawned.error();
    std::vector<Transfer> single{Transfer{*spawned, destination, 0, destination}};
    if (log) log("update: downloading " + name + (total ? " (" + megabytes(*total) + ", one stream)" : std::string(" (size unknown, one stream)")));
    const auto error = run_transfers(single, total.value_or(0), name, log);
    if (error) return "download " + url + ": " + *error;
    return std::nullopt;
}

std::optional<std::string> verify_archive(const fs::path& archive, const ManifestAsset& asset) {
    std::error_code ec;
    const std::uintmax_t size = fs::file_size(archive, ec);
    if (ec) return "the archive " + asset.file + " is missing";
    if (asset.size != 0 && size != asset.size)
        return "the archive " + asset.file + " is " + std::to_string(size) + " bytes, the manifest says " +
               std::to_string(asset.size);
    const std::string bytes = gm::read_binary(archive);
    if (asset.sha256.empty() || lower(mcp::sha256_hex(bytes)) != lower(asset.sha256))
        return "sha256 of " + asset.file + " does not match the manifest; the installed build is kept";
    return std::nullopt;
}

std::optional<std::string> unpack(const fs::path& archive, const fs::path& destination) {
    fs::create_directories(destination);
    const proc::Outcome outcome =
        proc::run({"tar", "-xf", archive.string(), "-C", destination.string()}, {}, {}, kArchiveTimeoutMs);
    if (!outcome.started || outcome.timed_out || outcome.exit_code != 0) return failure_of("unpack " + archive.filename().string(), outcome);
    return std::nullopt;
}

std::optional<std::string> move_recorded(const fs::path& from, const fs::path& to, std::vector<Rename>& done) {
    std::error_code ec;
    fs::rename(from, to, ec);
    if (ec) return "rename " + from.string() + " to " + to.string() + " failed: " + ec.message();
    done.push_back({from, to});
    return std::nullopt;
}

void undo_renames(std::vector<Rename>& done) {
    for (auto step = done.rbegin(); step != done.rend(); ++step) {
        std::error_code ignored;
        fs::rename(step->to, step->from, ignored);
    }
    done.clear();
}

fs::path retired_path(const fs::path& previous_dir, const std::string& name) {
    return previous_dir / name;
}

}

json::Value UpdateResult::to_json() const {
    json::Value out(json::Object{});
    out.set("ok", ok).set("updated", updated).set("from", from).set("to", to).set("commit", commit).set("target", target_name());
    if (!status.empty()) out.set("status", status);
    if (!error.empty()) out.set("error", error);
    if (!pruned.empty()) out.set("pruned", pruned);
    return out;
}

std::string describe_prune(const PruneResult& pruned) {
    std::string text;
    if (!pruned.removed.empty()) {
        text = "pruned " + std::to_string(pruned.removed.size()) + " old version(s), freed " + std::to_string(pruned.bytes) + " bytes:";
        for (const std::string& name : pruned.removed) text += " " + name;
    }
    if (!pruned.in_use.empty()) {
        text += (text.empty() ? "" : "; ") + std::string("kept because a process uses or holds them:");
        for (const std::string& name : pruned.in_use) text += " " + name;
    }
    if (!pruned.skipped.empty()) text += (text.empty() ? "" : "; ") + std::string("pruning skipped: ") + pruned.skipped;
    return text;
}

std::string target_name() {
    return gm::platform_target();
}

std::string executable_name() {
#if defined(_WIN32)
    return "gm.exe";
#else
    return "gm";
#endif
}

std::string core_executable_name() {
#if defined(_WIN32)
    return "gm-core.exe";
#else
    return "gm-core";
#endif
}

deoxidene::Result<Manifest, std::string> parse_manifest(std::string_view text) {
    auto parsed = json::parse(text);
    if (!parsed) return deoxidene::Err<std::string>("the manifest is not JSON: " + parsed.error());
    if (!parsed->is_object()) return deoxidene::Err<std::string>("the manifest is not an object");
    Manifest manifest;
    manifest.version = text_member(*parsed, "version");
    manifest.commit = text_member(*parsed, "commit");
    manifest.built = text_member(*parsed, "built");
    manifest.repo = text_member(*parsed, "repo");
    if (manifest.version.empty()) return deoxidene::Err<std::string>("the manifest has no version");
    const json::Value* assets = parsed->find("assets");
    if (assets == nullptr || !assets->is_object()) return deoxidene::Err<std::string>("the manifest has no assets");
    for (const auto& [target, entry] : assets->as_object()) {
        if (!entry.is_object()) continue;
        ManifestAsset asset;
        asset.file = text_member(entry, "file");
        asset.sha256 = text_member(entry, "sha256");
        asset.version = text_member(entry, "version");
        if (asset.version.empty()) asset.version = manifest.version;
        const json::Value* size = entry.find("size");
        if (size != nullptr && size->is_number()) asset.size = static_cast<std::uintmax_t>(size->as_number());
        const json::Value* committed = entry.find("committed");
        if (committed != nullptr && committed->is_number()) asset.committed = static_cast<std::int64_t>(committed->as_number());
        manifest.assets[target] = std::move(asset);
    }
    return manifest;
}

deoxidene::Result<ManifestReply, std::string> fetch_manifest_over_http(const std::string& url, const std::string& etag,
                                                                       const fs::path& scratch) {
    std::error_code ec;
    fs::create_directories(scratch, ec);
    const fs::path headers = scratch / "manifest.headers";
    const fs::path body = scratch / "manifest.json";
    std::vector<std::string> argv = {"curl", "-fsSL", "--max-time", "60", "-D", headers.string(),
                                     "-o", body.string(), "-w", "%{http_code}"};
    if (!etag.empty()) argv.insert(argv.end(), {"-H", "If-None-Match: " + etag});
    argv.push_back(url);
    const proc::Outcome outcome = proc::run(argv, {}, {}, kManifestTimeoutMs);
    if (!outcome.started || outcome.timed_out || outcome.exit_code != 0)
        return deoxidene::Err<std::string>(failure_of("fetch " + url, outcome));
    ManifestReply reply;
    reply.not_modified = trimmed(outcome.out) == "304";
    if (reply.not_modified) return reply;
    reply.body = gm::read_binary(body);
    reply.etag = etag_from_headers(gm::read_binary(headers)).value_or("");
    return reply;
}

UpdateState read_update_state(const fs::path& install_dir) {
    UpdateState state;
    const auto parsed = json::parse(gm::read_binary(install_dir / kStateName));
    if (!parsed || !parsed->is_object()) return state;
    const json::Value* checked = parsed->find("checked_ms");
    if (checked != nullptr && checked->is_number()) state.checked_ms = static_cast<std::int64_t>(checked->as_number());
    state.etag = text_member(*parsed, "etag");
    state.version = text_member(*parsed, "version");
    state.manifest = text_member(*parsed, "manifest");
    state.asset_sha = text_member(*parsed, "assetSha");
    return state;
}

bool write_update_state(const fs::path& install_dir, const UpdateState& state) {
    json::Value out(json::Object{});
    out.set("checked_ms", state.checked_ms).set("etag", state.etag).set("version", state.version).set("manifest", state.manifest).set("assetSha", state.asset_sha);
    const fs::path target = install_dir / kStateName;
    const fs::path temp = install_dir / (std::string(kStateName) + ".tmp");
    {
        std::ofstream file(temp, std::ios::binary | std::ios::trunc);
        file << json::dump(out);
        file.close();
        if (!file) {
            std::error_code ignored;
            fs::remove(temp, ignored);
            return false;
        }
    }
    std::error_code ec;
    fs::rename(temp, target, ec);
    if (ec) {
        std::error_code ignored;
        fs::remove(temp, ignored);
    }
    return !ec;
}

bool checked_recently(const UpdateState& state, std::int64_t now, std::chrono::minutes interval) {
    const std::int64_t age = now - state.checked_ms;
    return state.checked_ms > 0 && age >= 0 && age < std::chrono::duration_cast<std::chrono::milliseconds>(interval).count();
}

std::optional<std::string> etag_from_headers(std::string_view headers) {
    std::optional<std::string> etag;
    while (!headers.empty()) {
        const std::size_t end = headers.find('\n');
        const std::string_view line = trimmed(headers.substr(0, end));
        headers = end == std::string_view::npos ? std::string_view{} : headers.substr(end + 1);
        if (line.starts_with("HTTP/")) {
            etag.reset();
        } else if (lower(std::string(line.substr(0, kEtagHeader.size()))) == kEtagHeader) {
            etag = std::string(trimmed(line.substr(kEtagHeader.size())));
        }
    }
    return etag;
}

long current_process_id() {
#if defined(_WIN32)
    return _getpid();
#else
    return ::getpid();
#endif
}

void record_lock_owner(const fs::path& lock) {
    std::ofstream(lock) << current_process_id() << '\n';
}

void UpdateLock::release() {
    if (handle_ == kNone) return;
#if defined(_WIN32)
    CloseHandle(reinterpret_cast<HANDLE>(handle_));
#else
    ::close(static_cast<int>(handle_));
#endif
    handle_ = kNone;
}

namespace {

UpdateLock lock_file_exclusive(const fs::path& file) {
#if defined(_WIN32)
    HANDLE handle = CreateFileW(file.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return UpdateLock{};
    return UpdateLock{reinterpret_cast<std::intptr_t>(handle)};
#else
    const int fd = ::open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return UpdateLock{};
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        ::close(fd);
        return UpdateLock{};
    }
    return UpdateLock{static_cast<std::intptr_t>(fd)};
#endif
}

}

std::optional<UpdateLock> acquire_file_lock(const fs::path& file) {
    UpdateLock held = lock_file_exclusive(file);
    if (!held.valid()) return std::nullopt;
    record_lock_owner(file);
    return held;
}

std::optional<UpdateLock> acquire_update_lock(const fs::path& install_dir) {
    const fs::path lock = install_dir / kLockName;
    std::error_code ec;
    if (fs::is_directory(lock, ec)) {
        const fs::file_time_type modified = fs::last_write_time(lock, ec);
        if (ec || fs::file_time_type::clock::now() - modified < kLockStale) return std::nullopt;
        fs::remove_all(lock, ec);
    }
    return acquire_file_lock(install_dir / kLockFileName);
}

UpdatePolicy policy_from_environment(const fs::path& install_dir) {
    UpdatePolicy policy;
    std::error_code canon_ec;
    const fs::path canonical = fs::weakly_canonical(install_dir, canon_ec);
    policy.install_dir = canon_ec ? install_dir : canonical;
    const char* url = std::getenv("GMNEW_UPDATE_URL");
    if (url != nullptr && *url != '\0') policy.url = url;
    const char* auto_update = std::getenv("GMNEW_AUTO_UPDATE");
    const bool installed = install_dir.parent_path().filename() == "versions";
    if (!build_is_clean() && !(installed && kBuildState == "unpushed")) {
        const std::string_view state = kBuildState;
        const std::string why = state == "dirty" ? "it has uncommitted changes (" + std::string(kBuildDirty) + ")" : state == "unpushed" ? std::string("HEAD is not origin/main") : std::string("its git state is unknown");
        policy.disabled_reason = "this build is " + std::string(state) + ": " + why + ", so it never replaces itself";
    } else if (auto_update != nullptr && std::string_view(auto_update) == "0") {
        policy.disabled_reason = "GMNEW_AUTO_UPDATE is 0";
    }
    policy.enabled = policy.disabled_reason.empty();
    policy.committed = parse_int64(kBuildCommitTime);
    return policy;
}

std::optional<std::string> install_staged(const fs::path& staged_root, const fs::path& install_dir,
                                          const std::function<bool(std::string_view)>& allow) {
    std::vector<std::string> names = {executable_name(), core_executable_name()};
    for (std::string_view name : kSharedDirectories) names.emplace_back(name);
    for (const std::string& name : names) {
        std::error_code ec;
        if (!fs::exists(staged_root / name, ec)) return "the build has no " + name;
    }

    const fs::path previous = install_dir / kPreviousName;
    std::error_code ec;
    fs::remove_all(previous, ec);
    fs::create_directories(previous, ec);
    if (ec) return "cannot create " + previous.string() + ": " + ec.message();

    std::vector<Rename> done;
    for (const std::string& name : names) {
        const fs::path installed = install_dir / name;
        if (!fs::exists(installed, ec)) continue;
        const fs::path retired = retired_path(previous, name);
        fs::remove_all(retired, ec);
        if (auto error = move_recorded(installed, retired, done)) {
            undo_renames(done);
            return error;
        }
    }
    for (const std::string& name : names) {
        if (allow && !allow(name)) {
            undo_renames(done);
            return "the swap stopped before " + name;
        }
        if (auto error = move_recorded(staged_root / name, install_dir / name, done)) {
            undo_renames(done);
            return error;
        }
    }
    return std::nullopt;
}

std::optional<fs::path> install_root_of(const fs::path& version_dir) {
    const fs::path versions = version_dir.parent_path();
    if (versions.filename() != "versions") return std::nullopt;
    return versions.parent_path();
}

std::string linked_version(const fs::path& root) {
    std::error_code ec;
    if (!fs::is_symlink(root / kCurrentName, ec)) return {};
    return fs::read_symlink(root / kCurrentName, ec).filename().string();
}

fs::path stable_executable(const fs::path& executable) {
    const auto root = install_root_of(executable.parent_path());
    if (!root) return executable;
    return *root / kCurrentName / executable.filename();
}

std::optional<std::string> verify_installed(const fs::path& dir) {
    std::error_code ec;
    for (const std::string& name : {executable_name(), core_executable_name()}) {
        const fs::path file = dir / name;
        if (!fs::is_regular_file(file, ec)) return "the build in " + dir.string() + " has no " + name;
        if (fs::file_size(file, ec) == 0 || ec) return "the build in " + dir.string() + " has an empty " + name;
        const fs::file_status status = fs::status(file, ec);
        if ((status.permissions() & fs::perms::owner_exec) == fs::perms::none) return name + " in " + dir.string() + " is not executable";
    }
    for (std::string_view name : kSharedDirectories) {
        if (!fs::is_directory(dir / name, ec)) return "the build in " + dir.string() + " has no " + std::string(name) + " directory";
    }
    const proc::Outcome run = proc::run({(dir / executable_name()).string(), "--version"}, {}, {}, kVerifyTimeoutMs);
    if (!run.started || run.timed_out || run.exit_code != 0 || trimmed(run.out).empty())
        return "the build in " + dir.string() + " does not run: " + failure_of("gm --version", run);
    return std::nullopt;
}

bool same_bytes(const fs::path& left, const fs::path& right) {
    std::error_code ec;
    if (!fs::is_regular_file(left, ec) || !fs::is_regular_file(right, ec)) return false;
    if (fs::file_size(left, ec) != fs::file_size(right, ec)) return false;
    std::ifstream first(left, std::ios::binary);
    std::ifstream second(right, std::ios::binary);
    std::array<char, 65536> one{};
    std::array<char, 65536> two{};
    for (;;) {
        first.read(one.data(), static_cast<std::streamsize>(one.size()));
        second.read(two.data(), static_cast<std::streamsize>(two.size()));
        if (first.gcount() != second.gcount()) return false;
        if (std::memcmp(one.data(), two.data(), static_cast<std::size_t>(first.gcount())) != 0) return false;
        if (first.eof() || second.eof()) return first.eof() && second.eof();
    }
}

bool same_build_tree(const fs::path& left, const fs::path& right) {
    return same_bytes(left / executable_name(), right / executable_name()) && same_bytes(left / core_executable_name(), right / core_executable_name());
}

std::optional<std::string> repoint_current(const fs::path& root, const std::string& name) {
    const fs::path current = root / kCurrentName;
    const fs::path next = root / (std::string(kCurrentName) + ".next");
    std::error_code ec;
    fs::remove(next, ec);
    fs::create_directory_symlink(fs::path("versions") / name, next, ec);
    if (ec) return "cannot link " + next.string() + ": " + ec.message();
    fs::rename(next, current, ec);
    if (ec) {
        std::error_code undo;
        fs::remove(next, undo);
        return "cannot switch " + current.string() + ": " + ec.message();
    }
    return std::nullopt;
}

std::optional<std::string> complete_alternative(const fs::path& root, const std::string& excluded) {
    std::error_code ec;
    for (const fs::directory_entry& entry : fs::directory_iterator(root / "versions", ec)) {
        const std::string name = entry.path().filename().string();
        if (name == excluded || name.find(".retired-") != std::string::npos || name.find(".incoming") != std::string::npos) continue;
        if (!verify_installed(entry.path())) return name;
    }
    return std::nullopt;
}

std::optional<std::string> switch_version(const fs::path& staged_root, const fs::path& root, const std::string& version, PruneResult* pruned) {
    if (!plain_file_name(version)) return "the version " + version + " is not a file name";
    if (auto error = verify_installed(staged_root)) return "the new version " + version + " was not installed: " + *error;
    const fs::path versions = root / "versions";
    const fs::path target = versions / version;
    const std::string staged_name = version + ".incoming";
    const fs::path incoming = versions / staged_name;
    const fs::path current = root / kCurrentName;
    std::error_code ec;
    fs::create_directories(versions, ec);
    if (ec) return "cannot create " + versions.string() + ": " + ec.message();
    fs::remove_all(incoming, ec);
    fs::rename(staged_root, incoming, ec);
    if (ec) {
        fs::copy(staged_root, incoming, fs::copy_options::recursive, ec);
        if (ec) {
            std::error_code undo;
            fs::remove_all(incoming, undo);
            return "cannot place " + version + " in " + versions.string() + ": " + ec.message();
        }
        fs::remove_all(staged_root, ec);
    }
    const auto discard = [&incoming] {
        std::error_code undo;
        fs::remove_all(incoming, undo);
    };
    if (auto error = verify_installed(incoming)) {
        discard();
        return "the new version " + version + " failed its check: " + *error;
    }

    std::string previous = linked_version(root);
    std::string landed = version;
    const bool target_present = fs::exists(target, ec);
    const bool identical = target_present && !verify_installed(target) && same_build_tree(incoming, target);
    if (identical) {
        discard();
    } else if (target_present) {
        const std::string retired = version + ".retired-" + std::to_string(now_ms());
        if (previous == version) {
            if (const auto alternative = complete_alternative(root, version)) {
                if (auto error = repoint_current(root, *alternative)) {
                    discard();
                    return error;
                }
                previous = *alternative;
            } else {
                if (auto error = repoint_current(root, staged_name)) {
                    discard();
                    return error;
                }
                previous.clear();
            }
        }
        fs::rename(target, versions / retired, ec);
        if (ec) {
            discard();
            return "cannot retire " + target.string() + ": " + ec.message();
        }
        if (previous.empty()) {
            if (auto error = repoint_current(root, retired)) return error;
        }
    }
    if (landed == version && !fs::exists(target, ec)) {
        fs::rename(incoming, target, ec);
        if (ec) {
            discard();
            return "cannot place " + version + " in " + versions.string() + ": " + ec.message();
        }
    }

    if (previous.empty() && fs::is_directory(current, ec) && !fs::is_symlink(current, ec)) {
        previous = read_update_state(current).version;
        if (previous.empty()) previous = "legacy-" + std::to_string(now_ms());
        fs::rename(current, versions / previous, ec);
        if (ec) return "cannot move the install into " + (versions / previous).string() + ": " + ec.message();
    }
    if (!previous.empty() && previous != landed) {
        const fs::path link = root / ("previous-" + previous);
        fs::remove(link, ec);
        fs::create_directory_symlink(fs::path("versions") / previous, link, ec);
        if (ec) return "cannot link " + link.string() + ": " + ec.message();
    }
    if (auto error = repoint_current(root, landed)) return error;
    const PruneResult result = prune_versions(root, landed, previous);
    if (pruned != nullptr) *pruned = result;
    return std::nullopt;
}

namespace {

UpdateResult failed(UpdateResult result, std::string error) {
    result.ok = false;
    result.error = std::move(error);
    return result;
}

UpdateResult current_build(UpdateResult result, const UpdatePolicy& policy, std::string status) {
    result.ok = true;
    result.to = policy.current_version;
    result.status = std::move(status);
    return result;
}

UpdateResult update_once(const UpdatePolicy& policy, UpdateResult result) {
    fs::path base = policy.install_dir;
    if (base.parent_path().filename() == "versions") base = base.parent_path().parent_path();
    const fs::path staging = base / kStagingName;

    UpdateState state = read_update_state(policy.install_dir);
    result.manifest = state.manifest;
    if (!policy.force && !state.manifest.empty() && checked_recently(state, now_ms(), policy.interval))
        return current_build(std::move(result), policy, "already current");
    const std::optional<UpdateLock> update_lock = acquire_update_lock(base);
    if (!update_lock) return current_build(std::move(result), policy, "another update is running");
    const ScopedRemoval cleanup(staging);

    state = read_update_state(policy.install_dir);
    result.manifest = state.manifest;
    if (!policy.force && !state.manifest.empty() && checked_recently(state, now_ms(), policy.interval))
        return current_build(std::move(result), policy, "already current");

    auto reply = policy.fetch(policy.url, state.manifest.empty() ? std::string() : state.etag, staging);
    if (!reply && policy.url == kDefaultUpdateUrl) reply = policy.fetch(std::string(kLegacyUpdateUrl), state.manifest.empty() ? std::string() : state.etag, staging);
    if (!reply) return failed(std::move(result), reply.error());
    if (reply->not_modified) {
        state.checked_ms = now_ms();
        write_update_state(policy.install_dir, state);
        return current_build(std::move(result), policy, "already current");
    }
    auto manifest = parse_manifest(reply->body);
    if (!manifest) return failed(std::move(result), manifest.error());
    result.commit = manifest->commit;
    result.manifest = manifest->version;
    state.manifest = manifest->version;
    result.ok = true;
    state.etag = reply->etag;
    if (kBuildHead != "unknown" && manifest->commit.starts_with(kBuildHead)) {
        state.checked_ms = now_ms();
        write_update_state(policy.install_dir, state);
        result.status = "already current";
        return result;
    }

    const std::string target = target_name();
    const auto asset = manifest->assets.find(target);
    if (asset == manifest->assets.end()) return failed(std::move(result), "the manifest has no build for " + target);
    if (!plain_file_name(asset->second.file))
        return failed(std::move(result), "the manifest names " + asset->second.file + ", which is not a file name");
    result.to = asset->second.version;
    const Order order = order_against(policy, asset->second);
    if (order != Order::Newer) {
        state.checked_ms = now_ms();
        write_update_state(policy.install_dir, state);
        const std::string published = "the published " + asset->second.version;
        result.status = order == Order::Unordered
                            ? "refused " + policy.current_version + ": " + published + " cannot be ordered against this build"
                            : "kept " + policy.current_version + ": " + published + (order == Order::Older ? " is older" : " is not newer than this build");
        return result;
    }
    const bool asset_unchanged = !state.asset_sha.empty() && lower(state.asset_sha) == lower(asset->second.sha256);
    const auto install_root = install_root_of(policy.install_dir);
    const std::string on_disk = install_root ? linked_version(*install_root) : policy.current_version;
    const bool same_build = !on_disk.empty() && asset->second.version == on_disk;
    if (asset_unchanged || same_build) {
        state.checked_ms = now_ms();
        state.version = asset->second.version;
        state.asset_sha = asset->second.sha256;
        write_update_state(policy.install_dir, state);
        result.status = "already current";
        return result;
    }

    fs::create_directories(staging);
    const fs::path archive = staging / asset->second.file;
    const fs::path downloads = base / kDownloadsName;
    const std::string archive_url = url_base(policy.url) + "/" + asset->second.file;
    std::optional<std::string> failure;
    for (std::uint64_t attempt = 1; attempt <= kDownloadAttempts; ++attempt) {
        failure = download(archive_url, archive, policy.log, downloads);
        if (!failure) failure = verify_archive(archive, asset->second);
        if (!failure) break;
        if (policy.log && attempt < kDownloadAttempts) policy.log("update: " + *failure + "; attempt " + std::to_string(attempt) + " of " + std::to_string(kDownloadAttempts) + " failed, retrying");
    }
    if (failure) return failed(std::move(result), *failure);
    const fs::path unpacked = staging / "unpacked";
    if (auto error = unpack(archive, unpacked)) return failed(std::move(result), *error);
    fs::path installed = policy.install_dir;
    if (const auto root = install_root_of(policy.install_dir)) {
        PruneResult pruned;
        if (auto error = switch_version(unpacked / ("gmnew-" + target), *root, asset->second.version, &pruned))
            return failed(std::move(result), *error);
        result.pruned = describe_prune(pruned);
        installed = *root / "versions" / asset->second.version;
    } else if (auto error = verify_installed(unpacked / ("gmnew-" + target))) {
        return failed(std::move(result), "the new build was not installed: " + *error);
    } else if (auto error = install_staged(unpacked / ("gmnew-" + target), policy.install_dir)) {
        return failed(std::move(result), *error);
    }
    state.checked_ms = now_ms();
    state.version = asset->second.version;
    state.asset_sha = asset->second.sha256;
    write_update_state(installed, state);
    result.updated = true;
    result.status = "updated";
    return result;
}

}

void cancel_download() {
    std::unique_lock lock(download_mutex);
    if (active_downloads.empty()) return;
    for (const auto& child : active_downloads) child->kill();
    download_finished.wait_for(lock, std::chrono::seconds(5), [] { return active_downloads.empty(); });
}

std::chrono::milliseconds next_check_delay(const UpdatePolicy& policy) {
    const UpdateState state = read_update_state(policy.install_dir);
    const std::int64_t interval = std::chrono::duration_cast<std::chrono::milliseconds>(policy.interval).count();
    const std::int64_t elapsed = now_ms() - state.checked_ms;
    if (state.checked_ms <= 0 || elapsed < 0 || elapsed >= interval) return std::chrono::milliseconds(0);
    return std::chrono::milliseconds(interval - elapsed);
}

UpdateResult update_now(const UpdatePolicy& policy) {
    UpdateResult result;
    result.from = policy.current_version;
    try {
        UpdateResult done = update_once(policy, result);
        const auto root = install_root_of(policy.install_dir);
        const std::string linked = root ? linked_version(*root) : std::string();
        if (root && (linked.empty() || linked == policy.install_dir.filename().string())) {
            const PlaywriterFollow follow = follow_playwriter(*root);
            if (follow.error) {
                done.ok = false;
                done.error = "playwriter did not follow the pin: " + *follow.error;
            } else if (follow.deferred) {
                done.status += done.status.empty() ? "playwriter follow deferred: its node_modules is being cached in the background; the next update switches to it" : "; playwriter follow deferred: its node_modules is being cached in the background; the next update switches to it";
            }
        }
        return done;
    } catch (const std::exception& error) {
        return failed(std::move(result), error.what());
    }
}

int run_update_command(bool automatic) {
    UpdatePolicy policy = policy_from_environment(current_executable().parent_path());
    policy.force = !automatic;
    policy.log = [](std::string_view message) { std::cerr << message << '\n'; };
    UpdateResult result;
    if (automatic && !policy.enabled) {
        result.ok = true;
        result.from = policy.current_version;
        result.to = policy.current_version;
        result.status = "auto update off: " + policy.disabled_reason;
    } else {
        result = update_now(policy);
    }
    std::cout << json::dump(result.to_json()) << '\n';
    return result.ok ? 0 : 1;
}

}
