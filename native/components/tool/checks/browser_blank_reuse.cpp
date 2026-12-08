#include "gm/tool.hpp"
#include "support.hpp"
#if !defined(_WIN32)

#include <chrono>
#include <filesystem>
#include <map>
#include <system_error>
#include <thread>

namespace gm::tool {
namespace fs = std::filesystem;

namespace {

constexpr int kRuns = 3;

std::string execute(Session& session, const std::string& code) {
    return session.body("return JSON.stringify(await gm.playwriter_execute({ code: " + json::dump(json::Value(code)) + ", timeout: 60000 }));");
}

long long number_after(const std::string& text, const std::string& mark) {
    const auto at = text.find(mark);
    if (at == std::string::npos) return -1;
    return std::atoll(text.c_str() + at + mark.size());
}

}

CheckResult check_browser_blank_reuse(const std::string& binary) {
    CheckResult result;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path sandbox = fs::temp_directory_path() / ("gm-browser-blank-reuse-" + std::to_string(stamp % 1000000));
    const fs::path workspace = sandbox / "ws";
    fs::create_directories(workspace);
    const char* home = std::getenv("HOME");
    const fs::path installed_pw = fs::path(home == nullptr ? "" : home) / ".gmnew" / "pw";
    std::error_code ec;
    fs::create_directories(sandbox / ".gmnew", ec);
    fs::create_directory_symlink(installed_pw, sandbox / ".gmnew" / "pw", ec);
    const fs::path launcher = sandbox / ".gmnew" / "pw" / "bin" / "playwriter-project";
    if (ec || !fs::exists(launcher)) {
        result.failures.push_back("no installed playwriter launcher to reuse at " + installed_pw.string());
        fs::remove_all(sandbox, ec);
        return result;
    }
    std::map<long long, long long> before;
    for (const auto& row : proc::process_table()) before[row.pid] = proc::start_time_of(row.pid);
    auto fresh = [&before](long long pid) {
        const auto known = before.find(pid);
        return known == before.end() || known->second != proc::start_time_of(pid);
    };
    std::vector<long long> mine;
    auto runs = [&](const std::string& tag) {
        for (int run = 1; run <= kRuns; ++run) {
            Session session(binary, workspace, sandbox, 180000, false);
            if (!session.started()) {
                result.failures.push_back("gm serve did not start from " + binary + " (" + tag + ")");
                return;
            }
            initialize_session(session, "gm-tool");
            session.rpc("resources/read", json::Object{{"uri", "skill://gm/SKILL.md"}});
            session.rpc("tools/call", json::Object{{"name", "next_context"}, {"arguments", json::Object{}}});
            const std::string label = tag + " " + std::to_string(run);
            const std::string opened = execute(session, "return 'opened " + label + "';");
            if (opened.find("opened " + label) == std::string::npos) result.failures.push_back("run " + label + " did not answer: " + opened.substr(0, 300));
            const auto descendants = session.descendants();
            mine.insert(mine.end(), descendants.begin(), descendants.end());
            session.stop();
        }
    };
    auto count_blank = [&]() -> long long {
        Session counter(binary, workspace, sandbox, 180000, false);
        if (!counter.started()) {
            result.failures.push_back("gm serve did not start for the count from " + binary);
            return -1;
        }
        initialize_session(counter, "gm-tool");
        counter.rpc("resources/read", json::Object{{"uri", "skill://gm/SKILL.md"}});
        counter.rpc("tools/call", json::Object{{"name", "next_context"}, {"arguments", json::Object{}}});
        const std::string counted = execute(counter, "return 'blank ' + browser.contexts().flatMap((c) => c.pages()).filter((p) => p.url() === 'about:blank').length;");
        const auto counter_tree = counter.descendants();
        mine.insert(mine.end(), counter_tree.begin(), counter_tree.end());
        counter.stop();
        const long long blanks = number_after(counted, "blank ");
        if (blanks < 0) result.failures.push_back("the count of about:blank pages did not answer: " + counted.substr(0, 300));
        return blanks;
    };
    runs("first");
    long long first = result.failures.empty() ? count_blank() : -1;
    if (first > 1) result.failures.push_back("after " + std::to_string(kRuns) + " runs the browser has " + std::to_string(first) + " about:blank pages; a run must reuse the blank page and at most the gate's anchor may stay");
    long long restored = -1;
    if (result.failures.empty()) {
        const auto status = proc::run({"env", "HOME=" + sandbox.string(), "PLAYWRITER_PROJECT_DIR=" + workspace.string(), "PLAYWRITER_TELEMETRY=0", "node", launcher.string(), "status"}, workspace, {}, 30000).out;
        const long long gate = number_after(status, "gate pid ");
        if (gate <= 0) result.failures.push_back("no gate to restart: " + status.substr(0, 200));
        else {
            proc::run({"kill", "-TERM", std::to_string(gate)}, workspace, {}, 10000);
            const auto ended = std::chrono::steady_clock::now();
            while (proc::start_time_of(gate) > 0 && std::chrono::steady_clock::now() - ended < std::chrono::seconds(20)) std::this_thread::sleep_for(std::chrono::milliseconds(200));
            const auto started = proc::run({"env", "HOME=" + sandbox.string(), "PLAYWRITER_PROJECT_DIR=" + workspace.string(), "PLAYWRITER_TELEMETRY=0", "PLAYWRITER_IDLE_MS=120000", "PLAYWRITER_NO_SANDBOX=1", "node", launcher.string(), "start"}, workspace, {}, 150000);
            if (started.exit_code != 0) result.failures.push_back("the launcher did not restart the browser after its gate stopped: " + started.err.substr(0, 300));
            runs("restored");
            if (result.failures.empty()) {
                restored = count_blank();
                if (restored > 1) result.failures.push_back("after a restart and " + std::to_string(kRuns) + " more runs the browser has " + std::to_string(restored) + " about:blank pages; the restored session must not add blank tabs");
            }
        }
    }
    std::vector<long long> roots = mine;
    for (const long long pid : processes_mentioning(sandbox.string())) roots.push_back(pid);
    std::vector<long long> stopped;
    for (const long long pid : process_tree(roots)) {
        if (proc::start_time_of(pid) > 0 && fresh(pid)) stopped.push_back(pid);
    }
    kill_processes(stopped);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const auto survivors = alive_of(stopped);
    if (!survivors.empty()) result.failures.push_back(std::to_string(survivors.size()) + " process(es) started by this check are still alive");
    fs::remove_all(sandbox, ec);
    if (result.failures.empty()) result.summary = "about:blank pages: " + std::to_string(first) + " after " + std::to_string(kRuns) + " runs, " + std::to_string(restored) + " after a gate restart and " + std::to_string(kRuns) + " more runs (at most one each: the gate's anchor)";
    return result;
}

}
#else

namespace gm::tool {

CheckResult check_browser_blank_reuse(const std::string&) {
    CheckResult result;
    result.summary = "skipped: POSIX-only check, runs on Linux and macOS";
    return result;
}

}
#endif
