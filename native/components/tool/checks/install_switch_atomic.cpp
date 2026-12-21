#include "gm/proc.hpp"
#include "gm/tool.hpp"
#include "support.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace gm::tool {
namespace {

namespace fs = std::filesystem;

constexpr long long kRunLimitMs = 600000;

}

CheckResult check_install_switch_atomic(const std::string& binary) {
    CheckResult result;
#if defined(_WIN32)
    result.summary = "skipped (not on this platform: the switch is witnessed through a POSIX symlink)";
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
    const fs::path scratch = fs::temp_directory_path() / ("gm-install-switch-atomic-" + std::to_string(stamp));
    const fs::path home = scratch / "home";
    const fs::path root = home / ".gmnew";
    std::error_code ec;
    fs::create_directories(home, ec);
    const std::vector<std::string> install = support::install_argv(home, host / "gm", build, repo);
    const auto first = proc::run(install, repo, {}, kRunLimitMs);
    if (!first.started || first.exit_code != 0) {
        result.failures.push_back("the first gm install --local failed: " + support::failure_text(first));
        fs::remove_all(scratch, ec);
        return result;
    }
    const fs::path probe = root / "current" / "gm";
    if (!fs::exists(probe, ec)) result.failures.push_back("after the first install current does not reach gm");

    std::atomic<bool> watching{true};
    std::atomic<long> missing{0};
    std::atomic<long> polls{0};
    std::thread watcher([&] {
        while (watching.load()) {
            std::error_code watch_ec;
            if (!fs::exists(probe, watch_ec)) missing.fetch_add(1);
            polls.fetch_add(1);
            std::this_thread::yield();
        }
    });
    const auto again = proc::run(install, repo, {}, kRunLimitMs);
    watching.store(false);
    watcher.join();
    if (!again.started || again.exit_code != 0) result.failures.push_back("the reinstall failed: " + support::failure_text(again));
    if (missing.load() != 0) result.failures.push_back("current did not reach gm " + std::to_string(missing.load()) + " time(s) of " + std::to_string(polls.load()) + " polls while a complete version was reinstalled");

    fs::path target;
    for (const fs::directory_entry& entry : fs::directory_iterator(root / "versions", ec)) {
        if (fs::is_regular_file(entry.path() / "gm", ec)) target = entry.path();
    }
    if (target.empty()) {
        result.failures.push_back("no installed version with a gm binary");
    } else {
        fs::remove(target / "gm", ec);
        std::atomic<bool> repairing{true};
        std::atomic<long> gone{0};
        std::atomic<long> seen{0};
        std::thread repair_watch([&] {
            while (repairing.load()) {
                std::error_code watch_ec;
                if (!fs::is_directory(root / "current", watch_ec)) gone.fetch_add(1);
                seen.fetch_add(1);
                std::this_thread::yield();
            }
        });
        const auto repaired = proc::run(install, repo, {}, kRunLimitMs);
        repairing.store(false);
        repair_watch.join();
        if (!repaired.started || repaired.exit_code != 0) result.failures.push_back("the install over a broken version failed: " + support::failure_text(repaired));
        if (gone.load() != 0) result.failures.push_back("current reached no version directory " + std::to_string(gone.load()) + " time(s) of " + std::to_string(seen.load()) + " polls while a broken version was replaced by the only version");
        if (!fs::exists(probe, ec)) result.failures.push_back("after the install over a broken version current does not reach gm");
    }
    fs::remove_all(scratch, ec);
    if (result.failures.empty()) {
        result.summary = "a reinstall of a complete version keeps current reaching gm on every poll, and an install over a broken version leaves current reaching a complete gm";
    }
    return result;
#endif
}

}
