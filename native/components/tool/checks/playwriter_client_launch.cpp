#include "gm/proc.hpp"
#include "gm/tool.hpp"
#include "support.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace gm::tool {
namespace {

namespace fs = std::filesystem;

constexpr long long kRunLimitMs = 600000;
constexpr const char* kOldPin = "0ld0ld0";
constexpr const char* kOldMarker = "gm-old-version-launched";

std::string read_file_text(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

}

CheckResult check_playwriter_client_launch(const std::string& binary) {
    CheckResult result;
#if defined(_WIN32)
    result.summary = "skipped (not on this platform: a client config launches pw/bin through a POSIX link)";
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
    const fs::path scratch = fs::temp_directory_path() / ("gm-client-launch-" + std::to_string(stamp));
    const fs::path home = scratch / "home";
    const fs::path pw = home / ".gmnew" / "pw";
    const fs::path client = pw / "bin" / "playwriter-project";
    std::error_code ec;
    fs::create_directories(home, ec);
    const std::vector<std::string> install = support::install_argv(home, host / "gm", build, repo);
    const auto first = proc::run(install, repo, {}, kRunLimitMs);
    if (!first.started || first.exit_code != 0) {
        result.failures.push_back("the first gm install --local failed: " + support::failure_text(first));
        fs::remove_all(scratch, ec);
        return result;
    }
    const fs::path pinned = fs::canonical(client, ec);
    if (ec) {
        result.failures.push_back("the client path " + client.string() + " does not resolve after the install: " + ec.message());
        fs::remove_all(scratch, ec);
        return result;
    }
    const std::string pin = read_file_text(pw / "current" / "gm-pin");

    const fs::path old_version = pw / "versions" / kOldPin;
    fs::create_directories(old_version / "bin", ec);
    std::ofstream(old_version / "gm-pin") << kOldPin << "\n";
    std::ofstream(old_version / "bin" / "playwriter-project") << "console.log(\"" << kOldMarker << "\");\n";
    fs::remove(pw / "current", ec);
    fs::create_directory_symlink(fs::path("versions") / kOldPin, pw / "current", ec);
    if (ec) result.failures.push_back("could not point current at the old version: " + ec.message());

    const auto before = proc::run({"node", client.string()}, pw, {}, 120000);
    if (!before.started || before.exit_code != 0 || before.out.find(kOldMarker) == std::string::npos)
        result.failures.push_back("a client launch through pw/bin did not run the version current pointed at: " + support::failure_text(before));

    std::atomic<bool> watching{true};
    std::atomic<long> missing{0};
    std::thread watcher([&] {
        while (watching.load()) {
            std::error_code watch_ec;
            if (!fs::exists(client, watch_ec)) missing.fetch_add(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });
    const auto swapped = proc::run(install, repo, {}, kRunLimitMs);
    watching.store(false);
    watcher.join();
    if (!swapped.started || swapped.exit_code != 0) result.failures.push_back("the install that swaps the version failed: " + support::failure_text(swapped));
    if (missing.load() != 0) result.failures.push_back("the client path pw/bin was missing " + std::to_string(missing.load()) + " time(s) during the swap");

    const auto after = proc::run({"node", client.string()}, pw, {}, 120000);
    if (!after.started || after.exit_code != 0) result.failures.push_back("a client launch through pw/bin after the swap failed: " + support::failure_text(after));
    if (after.out.find(kOldMarker) != std::string::npos) result.failures.push_back("a client launch after the swap still ran the old version");
    const fs::path now = fs::canonical(client, ec);
    if (ec || now != pinned) result.failures.push_back("pw/bin does not resolve to the pinned version after the swap (" + now.string() + ")");
    if (read_file_text(pw / "current" / "gm-pin") != pin) result.failures.push_back("current does not point at the pin " + pin + " after the swap");

    fs::remove_all(scratch, ec);
    if (result.failures.empty()) {
        result.summary = "a client config that launches pw/bin runs the old version before the swap, sees the path present on every poll during it, and runs the pinned version after it (pw/bin resolves to versions/" + pinned.parent_path().parent_path().filename().string() + ")";
    }
    return result;
#endif
}

}
