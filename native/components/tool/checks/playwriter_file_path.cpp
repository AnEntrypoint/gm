#include "gm/tool.hpp"
#include "support.hpp"
#if !defined(_WIN32)

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

namespace gm::tool {
using namespace support;
namespace {

namespace fs = std::filesystem;

struct BrowserGuard {
    fs::path sandbox;
    ~BrowserGuard() {
        std::vector<long long> stray;
        for (const long long pid : process_tree(processes_mentioning(sandbox.string()))) stray.push_back(pid);
        kill_processes(stray);
    }
};

std::string chromium_path() {
    if (const char* given = std::getenv("PLAYWRITER_BROWSER_PATH"); given && fs::exists(given)) return given;
    const char* path_env = std::getenv("PATH");
    std::istringstream dirs(path_env ? path_env : "");
    for (std::string dir; std::getline(dirs, dir, ':');) {
        for (const char* name : {"google-chrome", "chromium", "chromium-browser"}) {
            if (!dir.empty() && fs::exists(fs::path(dir) / name)) return (fs::path(dir) / name).string();
        }
    }
    return {};
}

}

CheckResult check_playwriter_file_path(const std::string& binary) {
    CheckResult result;
    const std::string chromium = chromium_path();
    if (chromium.empty()) {
        result.failures.push_back("no Chromium: set PLAYWRITER_BROWSER_PATH or put one on PATH");
        return result;
    }
    const auto started = std::chrono::steady_clock::now();
    const auto stamp = started.time_since_epoch().count();
    const fs::path sandbox = fs::temp_directory_path() / ("gm-playwriter-file-" + std::to_string(stamp % 1000000));
    const fs::path workspace = sandbox / "ws";
    fs::create_directories(workspace);
    const char* home = std::getenv("HOME");
    const fs::path installed_pw = fs::path(home == nullptr ? "" : home) / ".gmnew" / "pw";
    std::error_code ec;
    fs::create_directories(sandbox / ".gmnew", ec);
    stage_playwriter(installed_pw, sandbox / ".gmnew" / "pw", ec);
    if (ec || !fs::exists(sandbox / ".gmnew" / "pw" / "bin" / "playwriter-project")) {
        result.failures.push_back("no installed playwriter launcher to reuse at " + installed_pw.string());
        fs::remove_all(sandbox, ec);
        return result;
    }
    {
        BrowserGuard browsers{sandbox};
        std::ofstream(workspace / "page-script.js") << "return 'file-script-' + (40 + 2);";
        Session session(binary, workspace, sandbox, 180000, false, {}, {{"PLAYWRITER_BROWSER_PATH", chromium}, {"PLAYWRITER_NO_SANDBOX", "1"}});
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            start_session(session, "check-playwriter-file-path");
            const std::string reply = json::dump(envelope_of(tool_json(session, "run_code", json::Object{{"body", "return JSON.stringify(await gm.playwriter_execute({ code: 'page-script.js' }))"}})));
            if (!contains(reply, "file-script-42")) result.failures.push_back("playwriter_execute did not run the file named by code: " + reply.substr(0, 600));
        }
        session.stop();
    }
    std::error_code ignored;
    fs::remove_all(sandbox, ignored);
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    if (result.failures.empty()) result.summary = "playwriter_execute reads a file named by code and runs it, returning its value (wall " + std::to_string(wall) + " s)";
    return result;
}

}
#else

namespace gm::tool {

CheckResult check_playwriter_file_path(const std::string&) {
    CheckResult result;
    result.summary = "skipped: POSIX-only check, runs on Linux and macOS";
    return result;
}

}
#endif
