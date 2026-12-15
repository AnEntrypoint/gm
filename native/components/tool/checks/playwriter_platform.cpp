#include "gm/proc.hpp"
#include "gm/tool.hpp"
#include "support.hpp"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace gm::tool {
namespace {

namespace fs = std::filesystem;

constexpr long long kInstallMs = 1500000;
constexpr long long kShortMs = 120000;
constexpr const char* kOldPin = "d2dad90";

std::string gm_name() {
#if defined(_WIN32)
    return "gm.exe";
#else
    return "gm";
#endif
}

std::string core_name() {
#if defined(_WIN32)
    return "gm-core.exe";
#else
    return "gm-core";
#endif
}

std::vector<std::string> environment_for(const fs::path& home) {
    std::vector<std::string> env;
    for (const char* key : {"PATH", "SystemRoot", "SYSTEMROOT", "TEMP", "TMP", "TMPDIR", "PATHEXT", "COMSPEC", "APPDATA", "LOCALAPPDATA", "PROGRAMFILES", "PROGRAMDATA", "LANG", "LC_ALL"}) {
        if (const char* value = std::getenv(key)) env.push_back(std::string(key) + "=" + value);
    }
    env.push_back("HOME=" + home.string());
    env.push_back("USERPROFILE=" + home.string());
    return env;
}

proc::RunOptions options_for(const fs::path& home, const fs::path& cwd, std::uint64_t timeout_ms) {
    proc::RunOptions options;
    options.cwd = cwd;
    options.env = environment_for(home);
    options.timeout_ms = timeout_ms;
    return options;
}

std::string read_file_text(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

}

CheckResult check_playwriter_platform(const std::string& binary) {
    CheckResult result;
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
    const fs::path scratch = fs::temp_directory_path() / ("gm-playwriter-platform-" + std::to_string(stamp));
    const fs::path home = scratch / "home";
    const fs::path pw = home / ".gmnew" / "pw";
    std::error_code ec;
    fs::create_directories(home, ec);
    const std::vector<std::string> install_argv = {(host / gm_name()).string(), "install", "--local", build.string(), "--source", repo.string()};
    const auto install = [&] { return proc::run(install_argv, options_for(home, repo, kInstallMs)); };

    const auto first = install();
    if (!first.started || first.exit_code != 0) {
        result.failures.push_back("the first install (clone, npm ci, patches) failed: " + support::failure_text(first));
        fs::remove_all(scratch, ec);
        return result;
    }
    if (!fs::is_symlink(pw / "current", ec)) {
        result.failures.push_back("the playwriter has no pw/current link after the install");
        fs::remove_all(scratch, ec);
        return result;
    }
    const std::string pin = read_file_text(pw / "current" / "gm-pin");

    const fs::path old_version = pw / "versions" / kOldPin;
    fs::create_directories(old_version / "bin", ec);
    fs::create_directories(old_version / "node_modules", ec);
    std::ofstream(old_version / "gm-pin") << kOldPin << "\n";
    std::ofstream(old_version / "bin" / "playwriter-project") << "setTimeout(() => {}, 300000);\n";
    std::error_code link_ec;
    fs::remove(pw / "current", link_ec);
    fs::create_directory_symlink(fs::path("versions") / kOldPin, pw / "current", link_ec);
    if (link_ec) result.failures.push_back("could not point current at the old version: " + link_ec.message());

    const auto spawned = proc::Child::spawn({"node", (old_version / "bin" / "playwriter-project").string()}, proc::SpawnOptions(old_version));
    if (!spawned) {
        result.failures.push_back("could not start node from the old version (node must be on PATH): " + spawned.error());
    } else {
        const std::shared_ptr<proc::Child> runner = *spawned;
        std::this_thread::sleep_for(std::chrono::milliseconds(1000));

        std::atomic<bool> watching{true};
        std::atomic<long> missing{0};
        std::atomic<long> polls{0};
        std::thread watcher([&] {
            while (watching.load()) {
                std::error_code watch_ec;
                if (!fs::exists(pw / "bin" / "playwriter-project", watch_ec)) missing.fetch_add(1);
                polls.fetch_add(1);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });
        const auto swapped = install();
        watching.store(false);
        watcher.join();

        if (!swapped.started || swapped.exit_code != 0) result.failures.push_back("the install that swaps current failed: " + support::failure_text(swapped));
        if (missing.load() != 0) result.failures.push_back("the playwriter path was missing " + std::to_string(missing.load()) + " time(s) of " + std::to_string(polls.load()) + " polls during the swap");
        if (read_file_text(pw / "current" / "gm-pin") != pin) result.failures.push_back("current did not move to the pin " + pin);
        if (runner->wait_for(std::chrono::milliseconds(0))) result.failures.push_back("the node process running from the old version exited during the swap");
        if (!fs::is_directory(old_version, ec)) result.failures.push_back("the old version was removed while a process runs from it");

        runner->kill();
        runner->wait_for(std::chrono::seconds(10));
        const auto after = install();
        if (!after.started || after.exit_code != 0) result.failures.push_back("the install after the process exited failed: " + support::failure_text(after));
        if (fs::exists(old_version, ec)) result.failures.push_back("the old version is kept after its process exited");
    }

#if !defined(_WIN32)
    const fs::path stale_home = scratch / "stale-home";
    const fs::path stale_pw = stale_home / ".gmnew" / "pw";
    fs::create_directories(stale_pw / "versions", ec);
    const fs::path pin_version = fs::canonical(pw / "current", ec);
    const auto copied = proc::run({"cp", "-a", pin_version.string(), (stale_pw / "versions" / "stale").string()}, scratch, {}, kInstallMs);
    if (!copied.started || copied.exit_code != 0) {
        result.failures.push_back("could not copy the playwriter for the stale case: " + support::failure_text(copied));
    } else {
        fs::remove_all(stale_pw / "versions" / "stale" / "node_modules", ec);
        std::ofstream(stale_pw / "versions" / "stale" / "gm-pin") << kOldPin << "\n";
        fs::create_directory_symlink(fs::path("versions") / "stale", stale_pw / "current", ec);
        const fs::path version_dir = stale_home / ".gmnew" / "versions" / "relaytest";
        fs::create_directories(version_dir, ec);
        fs::copy_file(host / gm_name(), version_dir / gm_name(), fs::copy_options::overwrite_existing, ec);
        fs::copy_file(host / core_name(), version_dir / core_name(), fs::copy_options::overwrite_existing, ec);
        fs::create_directory_symlink(fs::path("versions") / "relaytest", stale_home / ".gmnew" / "current", ec);
        const fs::path manifest = scratch / "manifest.json";
        std::ofstream(manifest) << R"({"version":"ffff999-1","commit":"dddddddddddddddddddddddddddddddddddddddd","built":"2026-12-14T00:00:00Z","repo":"AnEntrypoint/gm","assets":{}})";
        const auto update = proc::run({(stale_home / ".gmnew" / "current" / gm_name()).string(), "update"},
                                      [&] { auto o = options_for(stale_home, scratch, kShortMs); o.env->push_back("GMNEW_UPDATE_URL=file://" + manifest.string()); return o; }());
        if (!update.started) result.failures.push_back("the update did not start");
        const fs::path modules = stale_pw / "modules";
        bool cached = false;
        for (int i = 0; i < 600 && !cached; ++i) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            for (const fs::directory_entry& entry : fs::directory_iterator(modules, ec)) {
                const std::string name = entry.path().filename().string();
                if (name.size() == 16 && fs::is_directory(entry.path() / "node_modules", ec)) cached = true;
            }
        }
        if (!cached) {
            const std::string log = read_file_text(modules / "cache.log");
            result.failures.push_back("no node_modules cache appeared after the update process exited (the background build did not survive it): " + log.substr(0, 400));
        }
    }
#endif

    fs::remove_all(scratch, ec);
    if (result.failures.empty()) {
        result.summary = "on this platform the playwriter current swap keeps the path present and a running process's version until it exits; the install runs for real (clone, npm ci, patches)" +
#if defined(_WIN32)
                         std::string("; the background cache build is not started on Windows (the next gm install builds the cache)");
#else
                         std::string("; an update with no cache leaves a node_modules cache behind after the update process exits");
#endif
    }
    return result;
}

}
