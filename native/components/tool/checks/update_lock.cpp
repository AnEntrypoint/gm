#include "gm/proc.hpp"
#include "gm/tool.hpp"
#include "support.hpp"

#include <chrono>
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

    fs::remove_all(scratch, ec);
    if (result.failures.empty()) {
        result.summary = "an update lock held by a live process is respected whatever pid the lock file names (a stale pid 999999 was written), and is released when that process dies";
    }
    return result;
#endif
}

}
