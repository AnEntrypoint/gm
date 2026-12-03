#include "gm/tool.hpp"
#include "support.hpp"

#if !defined(_WIN32)

#include <chrono>
#include <filesystem>
#include <map>
#include <regex>
#include <system_error>
#include <thread>
#include <vector>

namespace gm::tool {
namespace fs = std::filesystem;

namespace {

constexpr int kRuns = 3;
const char* const kRun = "return JSON.stringify(await gm.playwriter_execute({ code: \"state.bt = await context.newPage(); await state.bt.goto('data:text/html,<title>blank-tabs</title>'); return 'ran';\" }));";
const char* const kCount = "return JSON.stringify(await gm.playwriter_execute({ code: \"return context.pages().filter((p) => p.url() === 'about:blank').length;\" }));";

}

CheckResult check_browser_blank_tabs(const std::string& binary) {
    CheckResult result;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path sandbox = fs::temp_directory_path() / ("gm-blank-tabs-" + std::to_string(stamp % 1000000));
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
    std::vector<long long> reported;
    long long blank = -1;
    for (int run = 1; run <= kRuns + 1; ++run) {
        Session session(binary, workspace, sandbox, 180000, false);
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
            break;
        }
        initialize_session(session, "gm-tool");
        session.rpc("resources/read", json::Object{{"uri", "skill://gm/SKILL.md"}});
        session.rpc("tools/call", json::Object{{"name", "next_context"}, {"arguments", json::Object{}}});
        if (run <= kRuns) {
            session.body(kRun);
        } else {
            const std::string counted = session.body(kCount);
            const std::regex count("\\[return value\\] ([0-9]+)");
            std::smatch found;
            if (std::regex_search(counted, found, count)) blank = std::stoll(found[1].str());
            else result.failures.push_back("the blank-page count did not come back: " + counted.substr(0, 300));
        }
        mine = session.descendants();
        session.stop();
    }
    if (blank > 1) {
        result.failures.push_back("after " + std::to_string(kRuns) + " runs the project browser holds " + std::to_string(blank) + " about:blank pages; a run must reuse the blank page, not add one");
    }
    std::vector<long long> roots = mine;
    for (const long long pid : reported) roots.push_back(pid);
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
    result.summary = "after " + std::to_string(kRuns) + " runs the project browser holds at most one about:blank page (" + std::to_string(blank) + " counted)";
    return result;
}

}
#else

namespace gm::tool {

CheckResult check_browser_blank_tabs(const std::string&) {
    CheckResult result;
    result.summary = "skipped: POSIX-only check, runs on Linux and macOS";
    return result;
}

}
#endif
