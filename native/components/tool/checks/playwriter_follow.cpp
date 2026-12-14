#include "gm/proc.hpp"
#include "gm/tool.hpp"
#include "support.hpp"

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

constexpr long long kRunLimitMs = 120000;
constexpr const char* kStalePin = "d2dad90";

std::string read_file_text(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string trim_text(std::string text) {
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.pop_back();
    return text;
}

std::vector<std::string> update_argv(const std::vector<std::string>& install_argv, const fs::path& host_gm, const fs::path& installed_gm, const std::string& url) {
    std::vector<std::string> argv;
    for (const std::string& part : install_argv) {
        if (part == host_gm.string()) break;
        argv.push_back(part);
    }
    argv.push_back("GMNEW_UPDATE_URL=" + url);
    argv.push_back(installed_gm.string());
    argv.push_back("update");
    return argv;
}

}

CheckResult check_playwriter_follow(const std::string& binary) {
    CheckResult result;
#if !defined(__linux__)
    result.summary = "skipped (not on this platform: the check runs the installed gm through env with the offline git and npm stubs)";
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
    const fs::path scratch = fs::temp_directory_path() / ("gm-playwriter-follow-" + std::to_string(stamp));
    const fs::path home = scratch / "home";
    const fs::path pw = home / ".gmnew" / "pw";
    std::error_code ec;
    fs::create_directories(home, ec);
    const std::vector<std::string> install = support::install_argv(home, host / "gm", build, repo);
    const auto installed = proc::run(install, repo, {}, kRunLimitMs);
    if (!installed.started || installed.exit_code != 0) {
        result.failures.push_back("gm install --local failed: " + support::failure_text(installed));
        fs::remove_all(scratch, ec);
        return result;
    }
    const std::string pin = read_file_text(pw / "gm-pin");
    const std::string installed_gm = (home / ".gmnew" / "current" / "gm").string();
    const fs::path manifest_dir = scratch / "published";
    fs::create_directories(manifest_dir, ec);
    const fs::path manifest = manifest_dir / "manifest.json";
    std::ofstream(manifest) << R"({"version":"ffff999-1","commit":"dddddddddddddddddddddddddddddddddddddddd","built":"2026-12-14T00:00:00Z","repo":"AnEntrypoint/gm","assets":{}})";
    const std::string url = "file://" + manifest.string();
    const std::vector<std::string> argv = update_argv(install, host / "gm", home / ".gmnew" / "current" / "gm", url);

    std::ofstream(pw / "gm-pin") << kStalePin << "\n";
    const fs::path busy = pw / "bin" / "playwriter-project";
    std::ofstream(busy) << "#!/bin/sh\nsleep 300\n";
    support::make_executable(busy);
    auto spawned = proc::Child::spawn({busy.string()});
    if (!spawned) {
        result.failures.push_back("could not start the process that runs from the playwriter: " + spawned.error());
        fs::remove_all(scratch, ec);
        return result;
    }
    const std::shared_ptr<proc::Child> user = *spawned;
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    const auto first = proc::run(argv, repo, {}, kRunLimitMs);
    const auto first_reply = support::reply_of(first.out);
    const std::string first_status = first_reply ? support::text_of(*first_reply, "status") : std::string{};
    if (trim_text(read_file_text(pw / "gm-pin")) != kStalePin) result.failures.push_back("the update rewrote the playwriter while a process ran from it");
    if (user->wait_for(std::chrono::milliseconds(0))) result.failures.push_back("the process that runs from the playwriter was stopped by the update");
    if (first_status.find("deferred") == std::string::npos) result.failures.push_back("the update did not report the playwriter follow as deferred (started " + std::to_string(first.started) + ", exit " + std::to_string(first.exit_code) + "): " + first.out.substr(0, 300) + " stderr: " + first.err.substr(0, 300));

    user->kill();
    user->wait_for(std::chrono::seconds(5));
    const auto second = proc::run(argv, repo, {}, kRunLimitMs);
    const auto second_reply = support::reply_of(second.out);
    const std::string second_status = second_reply ? support::text_of(*second_reply, "status") : std::string{};
    if (trim_text(read_file_text(pw / "gm-pin")) != trim_text(pin)) result.failures.push_back("with no process left, the update did not install the pin " + trim_text(pin) + ": gm-pin is " + trim_text(read_file_text(pw / "gm-pin")) + " (exit " + std::to_string(second.exit_code) + ") " + second.out.substr(0, 200) + second.err.substr(0, 200));
    if (second_status.find("deferred") != std::string::npos) result.failures.push_back("the update still defers with no process left: " + second_status);
    if (!support::succeeded(proc::run({installed_gm, "--version"}, {}, {}, kRunLimitMs))) result.failures.push_back("the installed gm does not run after the follow");

    fs::remove_all(scratch, ec);
    if (result.failures.empty()) {
        result.summary = "a playwriter that a process runs from is not rewritten by an update: the update reports the follow as deferred, leaves gm-pin and the process alone, and once the process is gone the next update installs the pin " + pin;
    }
    return result;
#endif
}

}
