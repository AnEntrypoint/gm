#include "gm/tool.hpp"
#include "support.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <regex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace gm::tool {
using namespace support;

#if !defined(_WIN32)
namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

constexpr std::int64_t kCallMs = 180000;
constexpr const char* kOpenPopup =
    "const pop = async (name) => { const [child] = await Promise.all([context.waitForEvent('page'), state.b.evaluate((n) => { window.open('about:blank#' + n, '_blank', 'noopener'); }, name)]); return child; }; ";
constexpr const char* kListTabs =
    "const cdp = await browser.newBrowserCDPSession(); const { targetInfos } = await cdp.send('Target.getTargets'); await cdp.detach(); return 'TABS ' + targetInfos.filter((t) => t.type === 'page').map((t) => '<' + t.url.replace(/^(data:.*title>|about:blank#)(.+?)(<.*)?$/, '$2') + '>').sort().join(' ') + ' END';";

std::string at_title(const std::string& title) {
    return ".goto('data:text/html,<title>" + title + "</title>'); ";
}

json::Value run_body(Session& session, const std::string& body) {
    return envelope_of(session.rpc("tools/call", json::Object{{"name", "run_code"}, {"arguments", json::Object{{"format", "esm"}, {"timeoutMs", kCallMs}, {"body", body}}}}));
}

std::string in_browser(Session& session, const std::string& code) {
    return json::dump(run_body(session, "return await gm.playwriter_execute({ code: " + json::quote(code) + " });"));
}

}
#endif

CheckResult check_browser_spare_tabs([[maybe_unused]] const std::string& binary) {
    CheckResult result;
#if defined(_WIN32)
    result.summary = "skipped (not on this platform: the tab checks run a playwriter gate this platform does not stage)";
    return result;
#else
    const auto started = Clock::now();
    const auto expect = [&result](bool condition, const std::string& text) {
        if (!condition) result.failures.push_back(text);
    };
    const char* real_home = std::getenv("HOME");
    const fs::path installed = fs::path(real_home == nullptr ? "" : real_home) / ".gmnew" / "pw";
    std::error_code ec;
    if (!fs::is_directory(installed, ec)) {
        result.failures.push_back("no installed playwriter package at " + installed.string() + "; this check reuses it and never installs one");
        return result;
    }
    const fs::path sandbox = fresh_sandbox("browser-spare-tabs");
    const fs::path workspace = sandbox / "ws";
    fs::create_directories(sandbox / ".gmnew", ec);
    stage_playwriter(installed, sandbox / ".gmnew" / "pw", ec);
    expect(!ec, "could not stage playwriter: " + ec.message());
    long long gate = 0;
    {
        Session session({binary, "serve", "--workspace", workspace.string(), "--run-dir", (workspace / "runs" / "players").string()}, workspace, sandbox, 300000);
        expect(session.started(), "gm serve did not start from " + binary);
        if (result.failures.empty()) {
            connect(session);
            const auto step = [&](const std::string& code) {
                const std::string reply = in_browser(session, code + " return 'STEPPED';");
                std::smatch found;
                if (gate == 0 && std::regex_search(reply, found, std::regex("gate pid ([0-9]+)"))) gate = std::stoll(found[1].str());
                expect(contains(reply, "STEPPED"), "a step failed: " + cause_of(reply, 500));
            };
            const auto expect_tabs = [&](const std::string& when, const std::string& tabs) {
                const std::string listed = in_browser(session, kListTabs);
                expect(contains(listed, "TABS " + tabs + " END"), when + ": expected exactly " + tabs + ", got " + cause_of(listed, 500));
            };

            step("state.a = await context.newPage(); await state.a" + at_title("first"));
            step("state.b = await context.newPage(); await state.b" + at_title("host") + "await state.a.close(); delete state.a;");
            step(std::string(kOpenPopup) + "state.c = await pop('one');");
            expect_tabs("a body that only waits for the 'page' event", "<host> <one>");
            step(std::string(kOpenPopup) + "state.c = await pop('two');");
            step(std::string(kOpenPopup) + "state.c = await pop('three');");
            expect_tabs("after the run replaced its popup twice", "<host> <three> <two>");
            step("const p = await context.newPage(); await p" + at_title("loose"));
            step("const p = await context.newPage(); await p" + at_title("latest"));
            const std::string named = in_browser(session, "return 'NAMED ' + page.url();");
            expect(contains(named, "NAMED data:") && contains(named, "latest"), "page is not the run's open tab after newPage closed the one it named: " + cause_of(named, 400));
            expect_tabs("after a body named page", "<host> <latest> <three>");
            for (const std::string title : {"match-1", "match-2", "match-3"}) step("page = await context.newPage(); state.match = page; await page" + at_title(title));
            expect_tabs("after three bodies set page from newPage", "<host> <match-2> <match-3> <three>");
            const std::string closed = json::dump(run_body(session, "return await gm.browser_close_run({});"));
            expect(contains(closed, "closedPages"), "browser_close_run did not finish: " + closed.substr(0, 300));
        }
        session.stop();
    }
    const auto deadline = Clock::now() + std::chrono::seconds(30);
    while (gate > 0 && !has_exited(gate) && Clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (gate > 0 && !has_exited(gate)) kill_processes(process_tree({gate}));
    kill_processes(processes_mentioning(sandbox.string()));
    fs::remove_all(sandbox, ec);
    result.summary = "waiting for the 'page' event opens no tab, a popup the run replaced is closed, page follows the run's open tab, and setting page from newPage leaves no older tab (wall " +
                     std::to_string(std::chrono::duration<double>(Clock::now() - started).count()) + " s)";
    return result;
#endif
}

}
