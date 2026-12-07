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
    for (int run = 1; run <= kRuns; ++run) {
        Session session(binary, workspace, sandbox, 180000, false);
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
            break;
        }
        initialize_session(session, "gm-tool");
        session.rpc("resources/read", json::Object{{"uri", "skill://gm/SKILL.md"}});
        session.rpc("tools/call", json::Object{{"name", "next_context"}, {"arguments", json::Object{}}});
        const std::string opened = execute(session, "return 'opened " + std::to_string(run) + "';");
        if (opened.find("opened " + std::to_string(run)) == std::string::npos) result.failures.push_back("run " + std::to_string(run) + " did not open its page: " + opened.substr(0, 400));
        const auto descendants = session.descendants();
        mine.insert(mine.end(), descendants.begin(), descendants.end());
        session.stop();
    }
    if (result.failures.empty()) {
        Session counter(binary, workspace, sandbox, 180000, false);
        if (!counter.started()) {
            result.failures.push_back("gm serve did not start for the count from " + binary);
        } else {
            initialize_session(counter, "gm-tool");
            counter.rpc("resources/read", json::Object{{"uri", "skill://gm/SKILL.md"}});
            counter.rpc("tools/call", json::Object{{"name", "next_context"}, {"arguments", json::Object{}}});
            const std::string counted = execute(counter, "return 'blank ' + browser.contexts().flatMap((c) => c.pages()).filter((p) => p.url() === 'about:blank').length;");
            const long long blanks = number_after(counted, "blank ");
            if (blanks >= 0) result.summary = "the browser has " + std::to_string(blanks) + " about:blank page(s) after " + std::to_string(kRuns) + " runs";
            if (blanks < 0) result.failures.push_back("the count of about:blank pages did not answer: " + counted.substr(0, 400));
            else if (blanks > 1) result.failures.push_back("after " + std::to_string(kRuns) + " runs the browser has " + std::to_string(blanks) + " about:blank pages; a run must reuse the blank page and at most the gate's anchor may stay");
            const auto counter_tree = counter.descendants();
            mine.insert(mine.end(), counter_tree.begin(), counter_tree.end());
            counter.stop();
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
    if (result.failures.empty() && result.summary.empty()) result.summary = "after " + std::to_string(kRuns) + " runs the browser has at most one about:blank page";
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
