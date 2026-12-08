#include "gm/tool.hpp"
#include "support.hpp"
#if !defined(_WIN32)

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <regex>
#include <system_error>

namespace gm::tool {
namespace fs = std::filesystem;

namespace {

const char* const kTabScript =
    "const port = process.argv[1]; const mark = process.argv[2];"
    "(async () => {"
    "  await fetch('http://127.0.0.1:' + port + '/json/new?about:blank', { method: 'PUT' });"
    "  const list = await (await fetch('http://127.0.0.1:' + port + '/json/list')).json();"
    "  console.log(list.filter((t) => t.type === 'page').map((t) => t.id).join(' '));"
    "})().catch((e) => { console.log('error ' + e.message); });";

std::string first_number(const std::string& text, const std::string& pattern) {
    std::smatch match;
    if (std::regex_search(text, match, std::regex(pattern))) return match[1].str();
    return {};
}

}

CheckResult check_browser_port_files(const std::string&) {
    CheckResult result;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path sandbox = fs::temp_directory_path() / ("gm-port-files-" + std::to_string(stamp % 1000000));
    const char* home = std::getenv("HOME");
    const fs::path installed_pw = fs::path(home == nullptr ? "" : home) / ".gmnew" / "pw";
    std::error_code ec;
    fs::create_directories(sandbox / ".gmnew", ec);
    stage_playwriter(installed_pw, sandbox / ".gmnew" / "pw", ec);
    const fs::path launcher = sandbox / ".gmnew" / "pw" / "bin" / "playwriter-project";
    if (ec || !fs::exists(launcher)) {
        result.failures.push_back("no installed playwriter launcher to copy from " + installed_pw.string());
        fs::remove_all(sandbox, ec);
        return result;
    }
    const std::vector<std::string> projects{"alpha", "beta"};
    std::vector<std::string> gates, debugs, browsers, tabs;
    for (const std::string& name : projects) {
        const fs::path dir = sandbox / name;
        fs::create_directories(dir / ".playwriter", ec);
        std::vector<std::string> env{"env", "HOME=" + sandbox.string(), "PLAYWRITER_PROJECT_DIR=" + dir.string(), "PLAYWRITER_TELEMETRY=0", "PLAYWRITER_IDLE_MS=120000", "PLAYWRITER_NO_SANDBOX=1"};
        if (const char* chromium = std::getenv("PLAYWRITER_BROWSER_PATH")) env.push_back(std::string("PLAYWRITER_BROWSER_PATH=") + chromium);
        std::vector<std::string> start = env;
        start.push_back("node");
        start.push_back(launcher.string());
        start.push_back("start");
        const auto started = proc::run(start, dir, {}, 150000);
        if (!started.started || started.exit_code != 0) {
            result.failures.push_back(name + ": the launcher did not start a browser: " + started.err.substr(0, 200));
            continue;
        }
        std::vector<std::string> status = env;
        status.push_back("node");
        status.push_back(launcher.string());
        status.push_back("status");
        const std::string report = proc::run(status, dir, {}, 60000).out;
        const std::string gate = first_number(report, "gate pid [0-9]+ port ([0-9]+)");
        const std::string debug = first_number(report, "debug port ([0-9]+)");
        const std::string browser = first_number(report, "browser running pid ([0-9]+)");
        gates.push_back(first_number(report, "gate pid ([0-9]+)"));
        browsers.push_back(browser);
        const std::string port_file = read_text(dir / ".playwriter" / "port");
        const std::string debug_file = read_text(dir / ".playwriter" / "debug-port");
        if (gate.empty() || port_file.find(gate) == std::string::npos) result.failures.push_back(name + ": the gate port " + gate + " is not the port file " + port_file.substr(0, 20));
        if (debug.empty() || debug_file.find(debug) == std::string::npos) result.failures.push_back(name + ": the debug port " + debug + " is not the debug-port file " + debug_file.substr(0, 20));
        debugs.push_back(debug);
    }
    if (result.failures.empty()) {
        for (std::size_t i = 0; i < debugs.size(); ++i) {
            const auto reply = proc::run({"node", "-e", kTabScript, debugs[i], projects[i]}, sandbox, {}, 60000);
            tabs.push_back(reply.out);
        }
        if (tabs.size() == 2) {
            const std::string alpha = tabs[0];
            const std::string beta = tabs[1];
            if (alpha.find("error") != std::string::npos || beta.find("error") != std::string::npos) result.failures.push_back("a project's browser did not list its pages: " + alpha.substr(0, 120) + " / " + beta.substr(0, 120));
            else {
                std::istringstream a(alpha), b(beta);
                std::string id;
                bool shared = false;
                while (a >> id) if (beta.find(id) != std::string::npos) shared = true;
                if (shared || alpha.empty() || beta.empty()) result.failures.push_back("the two projects do not each have their own tab (alpha: " + alpha.substr(0, 80) + "; beta: " + beta.substr(0, 80) + ")");
            }
        }
    }
    for (const std::string& pid : gates) if (!pid.empty()) proc::run({"kill", pid}, sandbox, {}, 10000);
    for (const std::string& pid : browsers) if (!pid.empty()) proc::run({"kill", pid}, sandbox, {}, 10000);
    std::this_thread::sleep_for(std::chrono::seconds(2));
    fs::remove_all(sandbox, ec);
    if (result.failures.empty()) result.summary = "two projects started through the launcher each have a gate and browser whose ports are the project's port and debug-port files, and each project's browser lists only its own tab";
    return result;
}

}
#else

namespace gm::tool {

CheckResult check_browser_port_files(const std::string&) {
    CheckResult result;
    result.summary = "skipped: POSIX-only check, runs on Linux and macOS";
    return result;
}

}
#endif
