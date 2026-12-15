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
#include <cerrno>
#include <cstring>
#include <sstream>
#if defined(__APPLE__)
#include <libproc.h>
#include <sys/proc_info.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#endif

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


std::string busy_scan_view(const fs::path& pwdir, long runner_pid) {
#if defined(__APPLE__)
    std::ostringstream out;
    out << "busy scan view (libproc/sysctl as the install's scan sees it) for " << pwdir.string() << "; runner pid " << runner_pid << "\n";
    std::vector<pid_t> pids(static_cast<std::size_t>(proc_listallpids(nullptr, 0)) + 256);
    const int count = proc_listallpids(pids.data(), static_cast<int>(pids.size() * sizeof(pid_t)));
    out << "proc_listallpids returned " << count << " pids (errno " << errno << ")\n";
    for (int i = 0; i < count; ++i) {
        const pid_t pid = pids[static_cast<std::size_t>(i)];
        out << "pid " << pid;
        proc_vnodepathinfo info{};
        const int got = proc_pidinfo(pid, PROC_PIDVNODEPATHINFO, 0, &info, sizeof info);
        if (got == static_cast<int>(sizeof info)) out << " cwd=" << info.pvi_cdir.vip_path;
        else out << " cwd=<proc_pidinfo returned " << got << " errno " << errno << ">";
        int mib[3] = {CTL_KERN, KERN_PROCARGS2, static_cast<int>(pid)};
        std::size_t size = 0;
        if (sysctl(mib, 3, nullptr, &size, nullptr, 0) != 0 || size <= sizeof(int)) {
            out << " args=<sysctl size failed errno " << errno << ">\n";
            continue;
        }
        std::vector<char> buffer(size);
        if (sysctl(mib, 3, buffer.data(), &size, nullptr, 0) != 0) {
            out << " args=<sysctl read failed errno " << errno << ">\n";
            continue;
        }
        int argc = 0;
        std::memcpy(&argc, buffer.data(), sizeof argc);
        std::size_t at = sizeof argc;
        while (at < size && buffer[at] != '\0') ++at;
        while (at < size && buffer[at] == '\0') ++at;
        out << " args=";
        for (int a = 0; a < argc && at < size; ++a) {
            const std::string arg(buffer.data() + at);
            out << "[" << arg << "] ";
            at += arg.size() + 1;
        }
        out << "\n";
    }
    return out.str();
#else
    std::ostringstream out;
    out << "proc view for " << pwdir.string() << "; runner pid " << runner_pid << "\n";
    std::error_code ec;
    for (const fs::directory_entry& entry : fs::directory_iterator("/proc", ec)) {
        const std::string name = entry.path().filename().string();
        if (name.empty() || !std::all_of(name.begin(), name.end(), [](unsigned char c) { return std::isdigit(c) != 0; })) continue;
        std::error_code cwd_ec;
        const std::string cwd = fs::read_symlink(entry.path() / "cwd", cwd_ec).string();
        std::ifstream cmdline(entry.path() / "cmdline", std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(cmdline)), std::istreambuf_iterator<char>());
        std::string args;
        for (char c : text) args += (c == '\0') ? std::string(" ") : std::string(1, c);
        if (cwd.find("pw") == std::string::npos && args.find("pw") == std::string::npos && args.find("node") == std::string::npos) continue;
        out << "pid " << name << " cwd=" << cwd << " args=" << args.substr(0, 300) << "\n";
    }
    return out.str();
#endif
}

std::string current_pin(const fs::path& pw) {
    std::error_code ec;
    fs::path dir = pw / "current";
    if (fs::is_regular_file(dir, ec)) {
        std::ifstream in(dir);
        std::string name;
        std::getline(in, name);
        while (!name.empty() && (name.back() == '\r' || name.back() == ' ')) name.pop_back();
        dir = pw / "versions" / name;
    }
    return read_file_text(dir / "gm-pin");
}

std::string npm_view() {
    std::string out;
    for (const std::vector<std::string>& argv : std::vector<std::vector<std::string>>{{"npm", "--version"}, {"cmd.exe", "/c", "npm", "--version"}}) {
        const auto probe = proc::run(argv, {}, {}, 60000);
        out += "[";
        for (const std::string& part : argv) out += part + " ";
        out += "] started=" + std::to_string(probe.started) + " exit=" + std::to_string(probe.exit_code) + " timed_out=" + std::to_string(probe.timed_out) +
               " out=" + probe.out.substr(0, 200) + " err=" + probe.err.substr(0, 400) + "; ";
    }
    return out;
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
        result.failures.push_back("the first install (clone, npm ci, patches) failed: " + support::failure_text(first) + " stderr: " + first.err.substr(0, 4000) + " | npm view: " + npm_view());
        fs::remove_all(scratch, ec);
        return result;
    }
    if (!fs::exists(pw / "current", ec)) {
        result.failures.push_back("the playwriter has no pw/current after the install");
        fs::remove_all(scratch, ec);
        return result;
    }
    const std::string pin = current_pin(pw);

    const fs::path old_version = pw / "versions" / kOldPin;
    fs::create_directories(old_version / "bin", ec);
    fs::create_directories(old_version / "node_modules", ec);
    std::ofstream(old_version / "gm-pin") << kOldPin << "\n";
    std::ofstream(old_version / "bin" / "playwriter-project") << "setTimeout(() => {}, 300000);\n";
    std::error_code link_ec;
    fs::remove(pw / "current", link_ec);
#if defined(_WIN32)
    std::ofstream(pw / "current") << kOldPin << "\n";
#else
    fs::create_directory_symlink(fs::path("versions") / kOldPin, pw / "current", link_ec);
#endif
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
#if defined(_WIN32)
                if (!fs::exists(pw / "current", watch_ec)) missing.fetch_add(1);
#else
                if (!fs::exists(pw / "bin" / "playwriter-project", watch_ec)) missing.fetch_add(1);
#endif
                polls.fetch_add(1);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });
        const auto swapped = install();
        watching.store(false);
        watcher.join();

        if (!swapped.started || swapped.exit_code != 0) result.failures.push_back("the install that swaps current failed: " + support::failure_text(swapped) + " stderr: " + swapped.err.substr(0, 4000));
        if (missing.load() != 0) result.failures.push_back("the playwriter path was missing " + std::to_string(missing.load()) + " time(s) of " + std::to_string(polls.load()) + " polls during the swap");
        if (current_pin(pw) != pin) result.failures.push_back("current did not move to the pin " + pin);
        if (runner->wait_for(std::chrono::milliseconds(0))) result.failures.push_back("the node process running from the old version exited during the swap");
        if (!fs::is_directory(old_version, ec)) result.failures.push_back("the old version was removed while a process runs from it; " + busy_scan_view(pw, static_cast<long>(runner->pid())));

        runner->kill();
        for (int waited = 0; waited < 100 && !runner->wait_for(std::chrono::milliseconds(100)); ++waited) {}
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        const auto after = install();
        if (!after.started || after.exit_code != 0) result.failures.push_back("the install after the process exited failed: " + support::failure_text(after) + " stderr: " + after.err.substr(0, 4000));
        if (fs::exists(old_version, ec)) result.failures.push_back("the old version is kept after its process exited; " + busy_scan_view(pw, 0));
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
