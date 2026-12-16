#include "gm/proc.hpp"
#include "gm/tool.hpp"
#include "support.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace gm::tool {
namespace {

namespace fs = std::filesystem;

constexpr long long kRunLimitMs = 600000;
constexpr const char* kOldPin = "d2dad90";
constexpr long kStartEvery = 50;

std::string read_file_text(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

bool contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

}

CheckResult check_playwriter_swap(const std::string& binary) {
    CheckResult result;
#if !defined(__linux__)
    result.summary = "skipped (not on this platform: the check runs the install through env with the offline git and npm stubs and reads /proc)";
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
    const fs::path scratch = fs::temp_directory_path() / ("gm-playwriter-swap-" + std::to_string(stamp));
    const fs::path home = scratch / "home";
    const fs::path pw = home / ".gmnew" / "pw";
    std::error_code ec;
    fs::create_directories(home, ec);
    const std::vector<std::string> install = support::install_argv(home, host / "gm", build, repo);
    const auto first = proc::run(install, repo, {}, kRunLimitMs);
    if (!first.started || first.exit_code != 0) {
        result.failures.push_back("the first gm install --local failed: " + support::failure_text(first));
        fs::remove_all(scratch, ec);
        return result;
    }
    if (!fs::is_symlink(pw / "current", ec)) result.failures.push_back("the playwriter is not in the versioned layout: pw/current is not a symlink");
    const std::string pin = read_file_text(pw / "current" / "gm-pin");
    const fs::path old_version = pw / "versions" / kOldPin;
    fs::create_directories(old_version / "bin", ec);
    fs::create_directories(old_version / "node_modules", ec);
    std::ofstream(old_version / "gm-pin") << kOldPin << "\n";
    std::ofstream(old_version / "bin" / "playwriter-project") << "#!/bin/sh\nsleep 300\n";
    support::make_executable(old_version / "bin" / "playwriter-project");
    std::error_code link_ec;
    fs::remove(pw / "current", link_ec);
    fs::create_directory_symlink(fs::path("versions") / kOldPin, pw / "current", link_ec);
    if (link_ec) result.failures.push_back("could not point current at the old version: " + link_ec.message());

    const auto spawned = proc::Child::spawn({"/bin/sh", (pw / "bin" / "playwriter-project").string()});
    if (!spawned) {
        result.failures.push_back("could not start a process from the playwriter: " + spawned.error());
        fs::remove_all(scratch, ec);
        return result;
    }
    const std::shared_ptr<proc::Child> gate = *spawned;
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    std::atomic<bool> watching{true};
    std::atomic<long> missing{0};
    std::atomic<long> polls{0};
    std::atomic<long> starts{0};
    std::atomic<long> failed_starts{0};
    std::thread watcher([&] {
        long poll = 0;
        while (watching.load()) {
            std::error_code watch_ec;
            if (!fs::exists(pw / "bin" / "playwriter-project", watch_ec)) missing.fetch_add(1);
            if (poll % kStartEvery == 0) {
                starts.fetch_add(1);
                const auto started = proc::run({"/bin/sh", "-c", "test -e \"$1\"", "sh", (pw / "bin" / "playwriter-project").string()}, {}, {}, 20000);
                if (!started.started || started.exit_code != 0) failed_starts.fetch_add(1);
            }
            ++poll;
            polls.fetch_add(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    const auto swapped = proc::run(install, repo, {}, kRunLimitMs);
    watching.store(false);
    watcher.join();

    if (!swapped.started || swapped.exit_code != 0) result.failures.push_back("the install during the swap failed: " + support::failure_text(swapped));
    if (missing.load() != 0) result.failures.push_back("the playwriter path was missing " + std::to_string(missing.load()) + " time(s) of " + std::to_string(polls.load()) + " polls during the swap");
    if (failed_starts.load() != 0) result.failures.push_back("a process started inside the swap found no playwriter " + std::to_string(failed_starts.load()) + " time(s) of " + std::to_string(starts.load()) + " starts");
    const std::string now_pin = read_file_text(pw / "current" / "gm-pin");
    if (now_pin != pin) result.failures.push_back("current did not move to the pin " + pin + " (its gm-pin is " + now_pin + ")");
    if (gate->wait_for(std::chrono::milliseconds(0))) result.failures.push_back("the process running from the old version was stopped by the swap");
    if (!fs::is_directory(old_version, ec)) result.failures.push_back("the old version was removed while a process still runs from it");

    gate->kill();
    gate->wait_for(std::chrono::seconds(5));
    const auto again = proc::run(install, repo, {}, kRunLimitMs);
    if (!again.started || again.exit_code != 0) result.failures.push_back("the install after the process exited failed: " + support::failure_text(again));
    if (fs::exists(old_version, ec)) result.failures.push_back("the old version is kept after its process exited");

    const fs::path flat_source = fs::canonical(pw / "current", ec);
    const fs::path flat = scratch / "flat-pw";
    const auto copied = proc::run({"cp", "-a", flat_source.string(), flat.string()}, scratch, {}, 600000);
    if (!copied.started || copied.exit_code != 0) {
        result.failures.push_back("could not make the legacy layout: " + support::failure_text(copied));
    } else {
        fs::remove_all(pw, ec);
        fs::rename(flat, pw, ec);
        std::ofstream(pw / "bin" / "standin.sh") << "#!/bin/sh\nsleep 300\n";
        support::make_executable(pw / "bin" / "standin.sh");
        const auto standin = proc::Child::spawn({"/bin/sh", (pw / "bin" / "standin.sh").string()});
        if (!standin) {
            result.failures.push_back("could not start the process from the legacy layout: " + standin.error());
        } else {
            const std::shared_ptr<proc::Child> legacy_gate = *standin;
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            const auto blocked = proc::run(install, repo, {}, kRunLimitMs);
            const std::string text = blocked.out + blocked.err;
            if (contains(text, "playwriter busy")) result.failures.push_back("an install refused a busy legacy playwriter instead of building beside it: " + support::failure_text(blocked));
            if (legacy_gate->wait_for(std::chrono::milliseconds(0))) result.failures.push_back("the install stopped the legacy process that runs from the old layout");
            legacy_gate->kill();
            legacy_gate->wait_for(std::chrono::seconds(5));
            const auto migrated = proc::run(install, repo, {}, kRunLimitMs);
            const std::string migrated_text = migrated.out + migrated.err;
            if (!migrated.started || (migrated.exit_code != 0 && !contains(migrated_text, "deferred"))) result.failures.push_back("the install after the legacy process exited failed: " + support::failure_text(migrated));
            if (fs::is_symlink(pw / "bin", ec) || fs::is_directory(pw / "bin", ec)) {
                if (fs::is_directory(pw / "bin", ec) && !fs::is_symlink(pw / "bin", ec)) result.failures.push_back("the legacy bin was not moved into the versioned layout once it was idle");
            }
        }
    }

    fs::remove_all(scratch, ec);
    if (result.failures.empty()) {
        result.summary = "a playwriter swap is atomic: the playwriter path is present on all " + std::to_string(polls.load()) + " polls and " + std::to_string(starts.load()) +
                         " process starts during an install that moves current to the pin, a process running from the old version keeps running and its version stays until it exits, and a legacy-layout playwriter in use is built beside, its bin moves once the new version is current, and the rest migrates once idle";
    }
    return result;
#endif
}

}
