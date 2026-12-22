#include "gm/proc.hpp"
#include "gm/tool.hpp"
#include "support.hpp"

#include <chrono>
#include <cstdlib>
#include <memory>
#include <optional>
#include <sstream>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace gm::tool {
namespace {

namespace fs = std::filesystem;

constexpr long long kRunLimitMs = 600000;
constexpr const char* kLockFile = ".gmnew-update.flock";

bool wait_for_file(const fs::path& file, std::chrono::seconds limit) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    std::error_code ec;
    while (!fs::exists(file, ec)) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return true;
}

}

std::vector<long> children_of(long pid, bool elevated) {
    const std::string path = "/proc/" + std::to_string(pid) + "/task/" + std::to_string(pid) + "/children";
    std::string text;
    if (elevated) {
        text = proc::run({"sudo", "-n", "cat", path}, {}, {}, 10000).out;
    } else {
        std::ifstream in(path);
        std::stringstream body;
        body << in.rdbuf();
        text = body.str();
    }
    std::istringstream kids(text);
    std::vector<long> out;
    long kid = 0;
    while (kids >> kid) out.push_back(kid);
    return out;
}

long leaf_of(long pid, bool elevated) {
    long current = pid;
    for (int depth = 0; depth < 8; ++depth) {
        const std::vector<long> kids = children_of(current, elevated);
        if (kids.empty()) break;
        current = kids.front();
    }
    return current == pid ? -1 : current;
}

void kill_pid(long pid, bool elevated) {
    if (elevated) {
        proc::run({"sudo", "-n", "kill", "-KILL", std::to_string(pid)}, {}, {}, 10000);
    } else {
        proc::run({"kill", "-KILL", std::to_string(pid)}, {}, {}, 10000);
    }
}

CheckResult check_update_lock(const std::string& binary) {
    CheckResult result;
#if !defined(__linux__)
    result.summary = "skipped (not on this platform: the holder is a shell flock(1) process)";
    return result;
#else
    const fs::path host = fs::path(binary).parent_path();
    const fs::path build = host.parent_path().parent_path().parent_path();
    fs::path repo;
    for (fs::path dir = fs::current_path();; dir = dir.parent_path()) {
        std::error_code exists_ec;
        if (fs::exists(dir / "skills" / "gm" / "SKILL.md", exists_ec)) {
            repo = dir;
            break;
        }
        if (dir == dir.parent_path()) break;
    }
    if (repo.empty()) {
        result.failures.push_back("run from the checkout: no skills/gm/SKILL.md in the working directory or its parents");
        return result;
    }
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path scratch = fs::temp_directory_path() / ("gm-update-lock-" + std::to_string(stamp));
    const fs::path home = scratch / "home";
    const fs::path root = home / ".gmnew";
    const fs::path lock = root / kLockFile;
    const fs::path ready = scratch / "holder-ready";
    const fs::path manifest = scratch / "manifest.json";
    std::error_code ec;
    fs::create_directories(home, ec);
    const std::vector<std::string> install = support::install_argv(home, host / "gm", build, repo);
    const auto first = proc::run(install, repo, {}, kRunLimitMs);
    if (!first.started || first.exit_code != 0) {
        result.failures.push_back("the gm install --local failed: " + support::failure_text(first));
        fs::remove_all(scratch, ec);
        return result;
    }
    std::ofstream(lock) << "999999\n";
    std::ofstream(manifest) << R"({"version":"ffff111-1","commit":"ffff111aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","built":"2026-01-01T00:00:00Z","repo":"AnEntrypoint/gm","assets":{}})";
    const fs::path updater = root / "current" / "gm";
    const std::vector<std::string> update = {"env", "-u", "GMNEW_AUTO_UPDATE", "HOME=" + home.string(), "GMNEW_UPDATE_URL=file://" + manifest.string(), updater.string(), "update"};

    const auto holder = proc::Child::spawn({"/bin/sh", "-c", "exec 9>>\"$1\"; flock -n 9 || exit 3; : > \"$2\"; exec sleep 600", "sh", lock.string(), ready.string()});
    if (!holder) {
        result.failures.push_back("could not start the lock holder: " + holder.error());
        fs::remove_all(scratch, ec);
        return result;
    }
    if (!wait_for_file(ready, std::chrono::seconds(10))) {
        result.failures.push_back("the lock holder did not take the flock within 10 s");
        (*holder)->kill();
        fs::remove_all(scratch, ec);
        return result;
    }
    const auto held = proc::run(update, repo, {}, kRunLimitMs);
    if (held.out.find("another update is running") == std::string::npos)
        result.failures.push_back("an updater refused by a live flock holder was not refused as busy (a stale pid in the lock file must not decide): " + support::failure_text(held));

    (*holder)->kill();
    (*holder)->wait_for(std::chrono::seconds(5));
    const auto freed = proc::run(update, repo, {}, kRunLimitMs);
    if (freed.out.find("another update is running") != std::string::npos)
        result.failures.push_back("the updater stayed refused after the holder died: the lock was not released with the process: " + freed.out.substr(0, 200));

    std::string namespace_result;
    const fs::path nested_ready = scratch / "nested-ready";
    const std::string holder_script = "exec 9>>\"$1\"; flock -n 9 || exit 3; : > \"$2\"; exec sleep 600";
    const std::vector<std::string> unprivileged = {"unshare", "--user", "--map-root-user", "--pid", "--fork", "--mount-proc", "/bin/sh", "-c", holder_script, "sh", lock.string(), nested_ready.string()};
    const std::vector<std::string> elevated_argv = {"sudo", "-n", "unshare", "--pid", "--fork", "--mount-proc", "/bin/sh", "-c", holder_script, "sh", lock.string(), nested_ready.string()};
    std::string launch_reason;
    const auto launch = [&](const std::vector<std::string>& argv) -> std::shared_ptr<proc::Child> {
        std::error_code cleanup_ec;
        fs::remove(nested_ready, cleanup_ec);
        auto spawned = proc::Child::spawn(argv);
        if (!spawned) {
            launch_reason = spawned.error();
            return nullptr;
        }
        const std::shared_ptr<proc::Child> child = *spawned;
        if (!wait_for_file(nested_ready, std::chrono::seconds(10))) {
            const std::optional<int> exited = child->wait_for(std::chrono::milliseconds(0));
            launch_reason = exited ? "exit " + std::to_string(*exited) : "the holder did not take the flock within 10 s";
            child->kill();
            child->wait_for(std::chrono::seconds(5));
            return nullptr;
        }
        return child;
    };
    std::shared_ptr<proc::Child> nested = launch(unprivileged);
    const std::string unprivileged_reason = launch_reason;
    bool elevated = false;
    if (!nested) {
        nested = launch(elevated_argv);
        elevated = nested != nullptr;
    }
    if (!nested) {
        namespace_result = "no second pid namespace could be started (unprivileged: " + unprivileged_reason + "; sudo -n: " + launch_reason + ")";
        const char* required = std::getenv("GM_REQUIRE_NAMESPACE_PHASE");
        if (required != nullptr && std::string(required) == "1") result.failures.push_back("the second pid namespace phase is required (GM_REQUIRE_NAMESPACE_PHASE=1) and did not run: " + namespace_result);
    } else {
        const auto refused_across_ns = proc::run(update, repo, {}, kRunLimitMs);
        if (refused_across_ns.out.find("another update is running") == std::string::npos)
            result.failures.push_back("an updater refused by a flock holder in a second pid namespace was not refused as busy: " + support::failure_text(refused_across_ns));
        const long init = leaf_of(static_cast<long>(nested->pid()), elevated);
        if (init > 0) kill_pid(init, elevated);
        nested->wait_for(std::chrono::seconds(5));
        const auto freed_across_ns = proc::run(update, repo, {}, kRunLimitMs);
        if (freed_across_ns.out.find("another update is running") != std::string::npos)
            result.failures.push_back("an updater stayed refused after the holder in the second pid namespace was killed (init " + std::to_string(init) + "): " + freed_across_ns.out.substr(0, 200));
        namespace_result = std::string("a holder in a second pid namespace (") + (elevated ? "sudo -n unshare --pid" : "unshare --user --map-root-user --pid") + ") refused the host updater and released it when its init was killed";
    }

    fs::remove_all(scratch, ec);
    if (result.failures.empty()) {
        const std::string flock_part = "an update lock held by a live process is respected whatever pid the lock file names (a stale pid 999999 was written), and is released when that process dies";
        result.summary = namespace_result.rfind("a holder in a second", 0) == 0 ? flock_part + "; and a holder in a second pid namespace (unshare) refuses the host updater and releases it when killed" : "skipped (" + flock_part + "; the second pid namespace did not run: " + namespace_result + ")";
    }
    return result;
#endif
}

}
