#include "gm/json.hpp"
#include "gm/tool.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <system_error>
#include <thread>

#if defined(_WIN32)
#include <process.h>
#define GM_PID _getpid()
#else
#include <unistd.h>
#define GM_PID ::getpid()
#endif

namespace gm::tool {
namespace fs = std::filesystem;
namespace {

constexpr int kDefaultCiWaitMinutes = 0;
constexpr int kPhaseBShards = 8;
constexpr const char* kCopyOnlyChecks = "check-update-checkout check-update-checked check-handover-in-flight check-relay-reexec";
constexpr int kRunIdSettleSeconds = 30;
constexpr std::uintmax_t kMinFreeGb = 4;
constexpr std::uint64_t kGhTimeoutMs = 120000;
constexpr const char* kShipWorkflow = "ship.yml";
constexpr const char* kShipGateJob = "gate";

proc::Outcome run_in(const fs::path& dir, const std::vector<std::string>& argv, std::uint64_t timeout_ms = 0) {
    return proc::run(argv, dir, {}, timeout_ms);
}

bool succeeded(const proc::Outcome& outcome) { return outcome.started && outcome.exit_code == 0; }

std::string trim_line(std::string text) {
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    return text;
}

std::string git_line(const fs::path& root, const std::vector<std::string>& args) { return trim_line(git_output(root, args).value_or("")); }

bool origin_main_contains_head(const fs::path& root) {
    constexpr int kFetchAttempts = 4;
    bool fetched = false;
    for (int attempt = 1; attempt <= kFetchAttempts && !fetched; ++attempt) {
        if (attempt > 1) {
            std::printf("ship: fetching origin main failed; attempt %d of %d in %d s\n", attempt, kFetchAttempts, attempt * 5);
            std::fflush(stdout);
            std::this_thread::sleep_for(std::chrono::seconds(attempt * 5));
        }
        fetched = git_output(root, {"fetch", "-q", "origin", "main"}).has_value();
    }
    if (!fetched) return false;
    return git_output(root, {"merge-base", "--is-ancestor", "origin/main", "HEAD"}).has_value();
}

fs::path marker_path(const fs::path& root) { return root / "build" / "release" / "phase-b.pass"; }

fs::path shard_directory(const fs::path& root) {
    const char* given = std::getenv("GM_SHIP_SHARD_DIR");
    return given != nullptr && *given != '\0' ? fs::path(given) : marker_path(root).parent_path();
}

bool marker_names_tree(const fs::path& root, const std::string& tree, const std::string& key) {
    std::ifstream in(marker_path(root));
    std::string commit;
    std::string marked_tree;
    std::string marked_key;
    std::getline(in, commit);
    std::getline(in, marked_tree);
    std::getline(in, marked_key);
    if (!key.empty() && trim_line(marked_key) == key) return true;
    return !tree.empty() && trim_line(marked_tree) == tree;
}

void write_marker(const fs::path& root, const std::string& commit, const std::string& tree, const std::string& key) {
    std::error_code ec;
    fs::create_directories(marker_path(root).parent_path(), ec);
    std::ofstream(marker_path(root)) << commit << "\n" << tree << "\n" << key << "\n";
}

bool make_copy(const fs::path& root, const fs::path& copy, const std::string& commit) {
    std::error_code ec;
    fs::remove_all(copy, ec);
    fs::create_directories(copy, ec);
    const fs::path archive = copy.string() + ".tar";
    const bool made = succeeded(run_in(root, {"git", "archive", "--format=tar", "-o", archive.string(), "HEAD"})) && succeeded(run_in(copy, {"tar", "-xf", archive.string(), "-C", copy.string()}));
    fs::remove(archive, ec);
    if (!made) return false;
    return succeeded(run_in(copy, {"git", "init", "-q", "."})) && succeeded(run_in(copy, {"git", "add", "-A"})) &&
           succeeded(run_in(copy, {"git", "-c", "user.name=gm-tool", "-c", "user.email=gm-tool@localhost", "commit", "-q", "-m", "tar copy of " + commit}));
}

void carry_durations(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    const fs::path file = fs::path("build") / "release" / "phase-b-durations.txt";
    if (!fs::exists(from / file, ec)) return;
    fs::create_directories((to / file).parent_path(), ec);
    fs::copy_file(from / file, to / file, fs::copy_options::overwrite_existing, ec);
}

bool enough_space(const fs::path& where) {
    const char* floor_env = std::getenv("GM_SHIP_MIN_FREE_GB");
    const std::uintmax_t floor_gb = floor_env != nullptr && *floor_env != '\0' ? static_cast<std::uintmax_t>(std::atoll(floor_env)) : kMinFreeGb;
    std::error_code ec;
    const auto space = fs::space(where, ec);
    if (ec) return true;
    const std::uintmax_t free_gb = space.available / (1024ULL * 1024ULL * 1024ULL);
    if (free_gb >= floor_gb) return true;
    std::printf("refused: Phase B on a copy builds about 2 GB and needs %ju GB free in %s, which has %ju GB; free space or set TMPDIR; nothing pushed\n", static_cast<std::uintmax_t>(floor_gb), where.string().c_str(), static_cast<std::uintmax_t>(free_gb));
    return false;
}

std::vector<std::string> copy_cache_arguments(const fs::path& copy) {
#if defined(_WIN32)
    static_cast<void>(copy);
    return {};
#else
    const char* launcher = std::getenv("GM_SHIP_CCACHE");
    std::error_code ec;
    if (launcher == nullptr || *launcher == '\0' || !fs::exists(launcher, ec)) return {};
    setenv("CCACHE_BASEDIR", copy.string().c_str(), 1);
    setenv("CCACHE_NOHASHDIR", "1", 1);
    return {"-DCMAKE_C_COMPILER_LAUNCHER=" + std::string(launcher), "-DCMAKE_CXX_COMPILER_LAUNCHER=" + std::string(launcher)};
#endif
}

void set_process_env(const char* name, const std::string& value) {
#if defined(_WIN32)
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

fs::path shard_dir_naming(const fs::path& root, const std::string& key) {
    std::vector<fs::path> candidates;
    if (const char* given = std::getenv("GM_SHIP_SHARD_DIR"); given != nullptr && *given != '\0') candidates.push_back(given);
    candidates.push_back(root / "build" / "release");
    candidates.push_back(root / "build" / "rel-edge");
    for (const fs::path& dir : candidates) {
        if (phase_b_shards_name(dir, key, kPhaseBShards)) return dir;
    }
    return {};
}

bool phase_b_on_copy(const fs::path& root, const std::string& commit, const fs::path& reuse_shards) {
    const char* seam = std::getenv("GM_SHIP_PHASE_B");
    const bool seamed = seam != nullptr && *seam != '\0';
    const std::size_t swept = sweep_dead_scratch(fs::temp_directory_path());
    if (swept != 0) std::printf("phase-b: removed %zu leftover scratch director%s of runs that ended without cleaning up\n", swept, swept == 1 ? "y" : "ies");
    if (!seamed && !enough_space(fs::temp_directory_path())) return false;
    const fs::path copy = fs::temp_directory_path() / ("gm-ship-" + commit.substr(0, 8) + "-" + std::to_string(GM_PID));
    std::ofstream(copy.string() + kShipCopyMarkerSuffix) << GM_PID << "\n";
    std::printf("phase-b: building and running Phase B on a tar copy of HEAD %s at %s\n", commit.c_str(), copy.string().c_str());
    if (!make_copy(root, copy, commit)) {
        std::puts("phase-b: could not make the tar copy of HEAD");
        return false;
    }
    carry_durations(root, copy);
    std::error_code resume_ec;
    fs::create_directories(root / "build" / "release", resume_ec);
    set_process_env("GM_PHASE_B_RESUME_DIR", (root / "build" / "release").string());
    bool ok = false;
    if (seamed) {
        const auto outcome = run_in(copy, {"sh", "-c", seam});
        ok = succeeded(outcome);
        std::printf("phase-b: GM_SHIP_PHASE_B ran in the copy and %s\n", ok ? "passed" : "failed");
    } else {
        if (!reuse_shards.empty()) {
            set_process_env("GM_SHIP_SHARD_DIR", reuse_shards.string());
            set_process_env("GM_PHASE_B_ONLY", kCopyOnlyChecks);
            std::printf("phase-b: the %d shard markers in %s name this build key, so the copy runs only the update rows: %s\n", kPhaseBShards, reuse_shards.string().c_str(), kCopyOnlyChecks);
        }
        const std::string version = git_line(copy, {"rev-parse", "--short=7", "HEAD"}) + "-1";
        std::vector<std::string> argv{"cmake", "--preset", "release", "-DGMNEW_VERSION=" + version};
        for (const std::string& argument : copy_cache_arguments(copy)) argv.push_back(argument);
        const auto configured = run_in(copy, argv);
        if (!succeeded(configured)) std::printf("phase-b: configure of the copy failed: %s\n", configured.err.substr(0, 400).c_str());
        ok = succeeded(configured) && phase_b_command(copy, copy / "build" / "release") == 0;
    }
    std::error_code ec;
    if (ok) {
        carry_durations(copy, root);
        fs::remove_all(copy, ec);
        fs::remove(copy.string() + kShipCopyMarkerSuffix, ec);
    } else {
        const fs::path kept = root / "build" / "release" / "phase-b-logs-failed";
        fs::remove_all(kept, ec);
        fs::create_directories(kept.parent_path(), ec);
        fs::copy(copy / "build" / "release" / "phase-b-logs", kept, fs::copy_options::recursive, ec);
        std::printf("phase-b: the logs of the failed run are kept at %s; the copy %s is removed\n", kept.string().c_str(), copy.string().c_str());
        fs::remove_all(copy, ec);
        fs::remove(copy.string() + kShipCopyMarkerSuffix, ec);
    }
    return ok;
}

enum class CiState { green, pending, red, unknown };

struct CiReport {
    CiState state = CiState::unknown;
    std::string detail;
};

CiReport ci_report(const fs::path& root, const std::string& sha) {
    CiReport report;
    const auto reply = run_in(root, {"gh", "run", "list", "--commit", sha, "--limit", "30", "--json", "name,status,conclusion,databaseId", "--jq", ".[] | .name + \" \" + .status + \" \" + (.databaseId | tostring) + \" \" + .conclusion"}, 120000);
    if (!succeeded(reply)) {
        report.detail = "gh run list failed: " + reply.err.substr(0, 200);
        return report;
    }
    std::map<std::string, std::pair<std::string, std::string>> newest;
    std::map<std::string, std::string> ids;
    std::istringstream lines(reply.out);
    std::string line;
    while (std::getline(lines, line)) {
        std::istringstream words(line);
        std::string name, status, id, conclusion;
        words >> name >> status >> id >> conclusion;
        if (newest.emplace(name, std::make_pair(status, conclusion)).second) ids[name] = id;
    }
    report.state = CiState::green;
    for (const char* name : {"release"}) {
        const auto found = newest.find(name);
        const std::string shown = found == newest.end() ? "no run yet" : "run " + ids[name] + " " + found->second.first + (found->second.second.empty() ? "" : " " + found->second.second);
        report.detail += (report.detail.empty() ? "" : "; ") + std::string(name) + " " + shown;
        if (found == newest.end() || found->second.first != "completed") {
            if (report.state == CiState::green) report.state = CiState::pending;
        } else if (found->second.second != "success") {
            report.state = CiState::red;
        }
    }
    return report;
}

std::string update_lock_failure(const fs::path& root, const std::string& sha) {
    const auto listed = run_in(root, {"gh", "run", "list", "--commit", sha, "--workflow", "ship", "--limit", "5", "--json", "databaseId,url", "--jq", ".[] | (.databaseId | tostring) + \" \" + .url"}, 120000);
    if (!succeeded(listed)) return "CI: RED on " + sha + ": gh run list for the ship workflow failed: " + listed.err.substr(0, 200);
    std::istringstream rows(listed.out);
    std::string id;
    std::string url;
    rows >> id >> url;
    if (id.empty()) return "CI: RED on " + sha + ": no ship run exists for it, so job update-lock is missing";
    const auto viewed = run_in(root, {"gh", "run", "view", id, "--json", "jobs", "--jq", ".jobs[] | select(.name == \"update-lock\") | (if (.conclusion // \"\") == \"\" then \"not finished\" else .conclusion end)"}, 120000);
    if (!succeeded(viewed)) return "CI: RED on " + sha + ": gh run view " + id + " failed: " + viewed.err.substr(0, 200);
    std::istringstream states(viewed.out);
    std::string state;
    states >> state;
    if (state == "success") return "";
    return "CI: RED on " + sha + ": job update-lock of ship run " + url + " is " + (state.empty() ? std::string("missing") : state) + ", not success";
}

std::string text_field(const json::Value& value, std::string_view key) {
    const json::Value* found = value.find(key);
    return found != nullptr && found->is_string() ? found->as_string() : std::string();
}

std::string finished_state(const json::Value& value) {
    const std::string status = text_field(value, "status");
    if (status != "completed") return status.empty() ? std::string("without a status") : status;
    const std::string conclusion = text_field(value, "conclusion");
    return conclusion.empty() ? std::string("completed without a conclusion") : conclusion;
}

std::optional<json::Value> gh_json(const fs::path& root, std::vector<std::string> argv, std::string& failure) {
    const std::string asked = argv[1] + " " + argv[2];
    const auto reply = run_in(root, argv, kGhTimeoutMs);
    if (reply.timed_out || !succeeded(reply)) {
        failure = "GitHub could not be read (gh " + asked + (reply.timed_out ? std::string(" timed out") : " failed: " + trim_line(reply.err.substr(0, 200))) + ")";
        return std::nullopt;
    }
    auto parsed = json::parse(reply.out);
    if (!parsed) {
        failure = "GitHub could not be read (gh " + asked + " did not answer JSON)";
        return std::nullopt;
    }
    return *parsed;
}

std::string hosted_ship_refusal(const fs::path& root, const std::string& sha) {
    std::string failure;
    const auto runs = gh_json(root, {"gh", "run", "list", "--commit", sha, "--workflow", kShipWorkflow, "--limit", "20", "--json", "databaseId,headSha,status,conclusion"}, failure);
    if (!runs) return failure;
    if (!runs->is_array()) return "GitHub could not be read (gh run list did not answer a list)";
    const json::Value* newest = nullptr;
    double newest_id = 0;
    for (const json::Value& run : runs->as_array()) {
        const json::Value* id = run.find("databaseId");
        if (text_field(run, "headSha") != sha || id == nullptr || !id->is_number() || id->as_number() <= newest_id) continue;
        newest = &run;
        newest_id = id->as_number();
    }
    if (newest == nullptr) return "no hosted ship run exists for this commit";
    const std::string id = std::to_string(static_cast<long long>(newest_id));
    if (const std::string state = finished_state(*newest); state != "success") return "hosted ship run " + id + " is " + state + ", not success";
    const auto view = gh_json(root, {"gh", "run", "view", id, "--json", "jobs"}, failure);
    if (!view) return failure;
    const json::Value* jobs = view->find("jobs");
    if (jobs == nullptr || !jobs->is_array()) return "hosted ship run " + id + " lists no jobs";
    bool gate_seen = false;
    for (const json::Value& job : jobs->as_array()) {
        const std::string name = text_field(job, "name");
        if (const std::string state = finished_state(job); state != "success") return "job " + name + " of hosted ship run " + id + " is " + state + ", not success";
        gate_seen = gate_seen || name == kShipGateJob;
    }
    return gate_seen ? std::string() : "hosted ship run " + id + " has no job " + kShipGateJob;
}

int ci_after_push(const fs::path& root, const std::string& sha) {
    const char* seam_url = std::getenv("GM_SHIP_CI_ORIGIN_URL");
    const std::string url = seam_url != nullptr && *seam_url != '\0' ? std::string(seam_url) : git_line(root, {"remote", "get-url", "origin"});
    if (url.find("github.com") == std::string::npos) {
        std::printf("CI: not applicable: origin is not a GitHub remote (%s)\n", url.c_str());
        return 0;
    }
    if (!succeeded(run_in(root, {"gh", "--version"}, 20000))) {
        std::puts("CI: not applicable: gh is not installed, so the release run cannot be read");
        return 0;
    }
    const char* wait_env = std::getenv("GM_SHIP_CI_WAIT_MINUTES");
    const int minutes = wait_env != nullptr && *wait_env != '\0' ? std::atoi(wait_env) : kDefaultCiWaitMinutes;
    const char* poll_env = std::getenv("GM_SHIP_CI_POLL_SECONDS");
    const int poll_seconds = poll_env != nullptr && *poll_env != '\0' ? std::max(1, std::atoi(poll_env)) : (minutes > 0 ? 60 : 5);
    const std::string reading = "gh run list --commit " + sha + " --json name,status,conclusion,databaseId";
    const auto began = std::chrono::steady_clock::now();
    const auto deadline = began + std::chrono::minutes(minutes);
    const auto settle = began + std::chrono::seconds(kRunIdSettleSeconds);
    for (;;) {
        const CiReport report = ci_report(root, sha);
        if (report.state == CiState::green) {
            const std::string lock = update_lock_failure(root, sha);
            if (!lock.empty()) {
                std::printf("%s\n", lock.c_str());
                return 1;
            }
            std::printf("CI: release is green on %s (%s); ship job update-lock is success\n", sha.c_str(), report.detail.c_str());
            return 0;
        }
        if (report.state == CiState::red) {
            std::printf("CI: RED on %s: %s\n", sha.c_str(), report.detail.c_str());
            return 1;
        }
        if (report.state == CiState::unknown) {
            std::printf("CI: could not be read on %s: %s; read it with: %s\n", sha.c_str(), report.detail.c_str(), reading.c_str());
            return 0;
        }
        const bool runs_missing = report.detail.find("no run yet") != std::string::npos;
        const auto now = std::chrono::steady_clock::now();
        const bool waiting = now < deadline || (runs_missing && now < settle);
        if (!waiting) {
            if (minutes > 0) std::printf("CI: unconfirmed on %s after %d minutes: %s; read it with: %s\n", sha.c_str(), minutes, report.detail.c_str(), reading.c_str());
            else std::printf("CI: unconfirmed on %s, not waited for (GM_SHIP_CI_WAIT_MINUTES=n waits): %s; read it with: %s\n", sha.c_str(), report.detail.c_str(), reading.c_str());
            return 0;
        }
        std::this_thread::sleep_for(std::chrono::seconds(poll_seconds));
    }
}

}

void ensure_hooks_path(const fs::path& root) {
    std::error_code ec;
    if (!fs::exists(root / ".githooks" / "pre-push", ec)) return;
    if (git_line(root, {"config", "--get", "core.hooksPath"}) == ".githooks") return;
    git_output(root, {"config", "core.hooksPath", ".githooks"});
}

int pre_push_command(const fs::path& root) {
    int status = 0;
    for (std::string refs; std::getline(std::cin, refs);) {
        std::istringstream words(refs);
        std::string local_ref, local_sha, remote_ref, remote_sha;
        words >> local_ref >> local_sha >> remote_ref >> remote_sha;
        if (remote_ref != "refs/heads/main") continue;
        if (local_sha.find_first_not_of('0') == std::string::npos) {
            std::fputs("refused: main is not deleted from this checkout\n", stderr);
            status = 1;
            continue;
        }
        const std::string tree = git_line(root, {"rev-parse", local_sha + "^{tree}"});
        if (marker_names_tree(root, tree, build_key_of(root, local_sha))) continue;
        const std::string hosted = hosted_ship_refusal(root, local_sha);
        if (hosted.empty()) {
            std::fprintf(stderr, "pre-push: every job of the hosted ship run for %.12s succeeded\n", local_sha.c_str());
            continue;
        }
        const std::string who = git_line(root, {"log", "-1", "--format=%an: %s", local_sha});
        std::fprintf(stderr, "refused: main at %.12s (%s) has no passing Phase B: %s names no run of tree %s, and %s.\nPush the commit to a branch, run the ship workflow on it (gh workflow run ship.yml --ref <branch>) and push main once every job is green, or push with gm-tool ship --push (Phase B on a tar copy of HEAD, then the push)\n",
                     local_sha.c_str(), who.c_str(), marker_path(root).string().c_str(), tree.c_str(), hosted.c_str());
        status = 1;
    }
    return status;
}

int ship_push(const fs::path& root) {
    ensure_hooks_path(root);
    if (git_line(root, {"symbolic-ref", "--short", "-q", "HEAD"}) != "main") {
        std::puts("refused: ship pushes main only");
        return 1;
    }
    const auto dirty = git_output(root, {"status", "--porcelain", "--untracked-files=no"});
    if (!dirty || !dirty->empty()) {
        std::puts("refused: tracked changes are uncommitted or git failed; commit them with ship first; nothing pushed");
        return 1;
    }
    const std::string commit = git_line(root, {"rev-parse", "HEAD"});
    const std::string tree = git_line(root, {"rev-parse", "HEAD^{tree}"});
    if (commit.empty() || tree.empty()) return 1;
    if (!origin_main_contains_head(root)) {
        std::printf("refused: origin main moved or could not be fetched; HEAD %s is not on top of it; nothing pushed, nothing forced\n", commit.c_str());
        return 1;
    }
    if (git_line(root, {"rev-parse", "origin/main"}) == commit) {
        std::printf("nothing to push: HEAD %s is origin/main\n", commit.c_str());
        return 0;
    }
    const auto checks = run_gate(root);
    for (const auto& check : checks) std::printf("gate: %s %s: %s\n", check.name.c_str(), check.ok ? "ok" : "FAILED", check.detail.c_str());
    for (const auto& check : checks) {
        if (!check.ok) {
            std::puts("refused: the gate is red; nothing pushed");
            return 1;
        }
    }
    const std::string key = build_key_of(root, "HEAD");
    const fs::path named = shard_dir_naming(root, key);
    if (marker_names_tree(root, tree, key)) {
        std::printf("phase-b: the marker names tree %s, so Phase B is not rerun (delete %s to force it)\n", tree.c_str(), marker_path(root).string().c_str());
    } else {
        if (!phase_b_on_copy(root, commit, named)) {
            std::puts("refused: Phase B did not pass on the copy; nothing marked, nothing pushed");
            return 1;
        }
        write_marker(root, commit, tree, key);
        std::printf("phase-b: pass for tree %s; marker written for HEAD %s\n", tree.c_str(), commit.c_str());
    }
    if (!origin_main_contains_head(root)) {
        std::printf("refused: origin main moved during Phase B; HEAD %s is not on top of it; nothing pushed, nothing forced\n", commit.c_str());
        return 1;
    }
    const fs::path shards = named.empty() ? shard_directory(root) : named;
    if (!phase_b_shards_name(shards, key, kPhaseBShards)) {
        std::printf("refused: the %d shard files phase-b-shard-k-of-%d.pass in %s do not all name HEAD %s; nothing pushed\n", kPhaseBShards, kPhaseBShards, shards.string().c_str(), commit.c_str());
        return 1;
    }
    const auto pushed = run_in(root, {"env", "GM_TOOL=" + proc::current_executable().string(), "git", "push", "-q", "origin", "main"});
    if (!succeeded(pushed)) {
        std::printf("refused: git push failed; nothing was forced\n%s", pushed.err.substr(0, 400).c_str());
        return 1;
    }
    std::printf("PUSHED %s\n", commit.c_str());
    return ci_after_push(root, commit);
}

int shard_check_command(const fs::path& root, const fs::path& dir) {
    const std::string commit = git_line(root, {"rev-parse", "HEAD"});
    const std::string tree = git_line(root, {"rev-parse", "HEAD^{tree}"});
    if (commit.empty() || tree.empty()) return 1;
    const std::string key = build_key_of(root, "HEAD");
    if (!phase_b_shards_name(dir, key, kPhaseBShards)) {
        std::printf("refused: the %d shard files phase-b-shard-k-of-%d.pass in %s do not all name HEAD %s\n", kPhaseBShards, kPhaseBShards, dir.string().c_str(), commit.c_str());
        return 1;
    }
    std::printf("shard files in %s all name HEAD %s\n", dir.string().c_str(), commit.c_str());
    return 0;
}

}
