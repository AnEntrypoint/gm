#include "gm/tool.hpp"
#include "support.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <regex>
#include <string>
#include <system_error>
#include <thread>

namespace gm::tool {
using namespace support;

#if !defined(_WIN32)
namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

constexpr std::int64_t kCallMs = 180000;
constexpr const char* kOpenPopup =
    "const pop = async (from, name, features) => { const [child] = await Promise.all([from.waitForEvent('popup'), from.evaluate(([n, f]) => { window.open('about:blank#' + n, '_blank', f); }, [name, features || ''])]); return child; }; ";
constexpr const char* kListTabs =
    "const cdp = await browser.newBrowserCDPSession(); const { targetInfos } = await cdp.send('Target.getTargets'); await cdp.detach(); return 'TABS ' + targetInfos.filter((t) => t.type === 'page').map((t) => t.url).join(' ');";

json::Value run_body(Session& session, const std::string& body) {
    return envelope_of(session.rpc("tools/call", json::Object{{"name", "run_code"}, {"arguments", json::Object{{"format", "esm"}, {"timeoutMs", kCallMs}, {"body", body}}}}));
}

std::string in_browser(Session& session, const std::string& code) {
    return json::dump(run_body(session, "return await gm.playwriter_execute({ code: " + json::quote(code) + " });"));
}

}
#endif

CheckResult check_browser_close_popups([[maybe_unused]] const std::string& binary) {
    CheckResult result;
#if defined(_WIN32)
    result.summary = "skipped (not on this platform: the tab-owner checks run a playwriter gate this platform does not stage)";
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
    const fs::path sandbox = fresh_sandbox("browser-close-popups");
    const fs::path workspace = sandbox / "ws";
    fs::create_directories(sandbox / ".gmnew", ec);
    stage_playwriter(installed, sandbox / ".gmnew" / "pw", ec);
    expect(!ec, "could not stage playwriter: " + ec.message());
    long long gate = 0;
    {
        Session alpha({binary, "serve", "--workspace", workspace.string(), "--run-dir", (workspace / "runs" / "alpha").string()}, workspace, sandbox, 300000);
        Session beta({binary, "serve", "--workspace", workspace.string(), "--run-dir", (workspace / "runs" / "beta").string()}, workspace, sandbox, 300000);
        expect(alpha.started() && beta.started(), "a gm serve did not start from " + binary);
        if (result.failures.empty()) {
            connect(alpha);
            connect(beta);
            const auto expect_tabs = [&](const std::string& when, const std::vector<std::string>& open, const std::vector<std::string>& closed) {
                const std::string tabs = in_browser(beta, kListTabs);
                expect(contains(tabs, "TABS "), when + ": the tabs could not be listed: " + cause_of(tabs, 400));
                for (const std::string& name : open) expect(contains(tabs, name), when + ": the tab " + name + " is not open: " + cause_of(tabs, 600));
                for (const std::string& name : closed) expect(!contains(tabs, name), when + ": the tab " + name + " is still open: " + cause_of(tabs, 600));
            };

            const std::string beta_open = in_browser(beta, std::string(kOpenPopup) + "state.own = await context.newPage(); await state.own.goto('data:text/html,<title>beta-own</title>'); await pop(state.own, 'beta-child'); "
                                                               "const cdp = await browser.newBrowserCDPSession(); await cdp.send('Target.createTarget', { url: 'about:blank#user-tab' }); await cdp.detach(); "
                                                               "let user = null; for (let i = 0; i < 50 && !user; i += 1) { user = browser.contexts()[0].pages().find((p) => p.url().endsWith('#user-tab')); if (!user) await new Promise((done) => setTimeout(done, 100)); } "
                                                               "await pop(user, 'user-child'); return 'OPENED';");
            std::smatch found;
            if (std::regex_search(beta_open, found, std::regex("gate pid ([0-9]+)"))) gate = std::stoll(found[1].str());
            expect(contains(beta_open, "OPENED"), "beta and the user's tabs did not open: " + cause_of(beta_open, 600));
            const std::string adopted = in_browser(alpha, "return 'ADOPTED ' + page.url();");
            expect(contains(adopted, "ADOPTED about:blank#user-"), "alpha did not pick up a tab it did not open: " + cause_of(adopted, 600));
            const std::string alpha_open = in_browser(alpha, std::string(kOpenPopup) + "state.own = await context.newPage(); await state.own.goto('data:text/html,<title>alpha-own</title>'); "
                                                                 "const child = await pop(state.own, 'alpha-child'); await pop(child, 'alpha-grandchild'); await pop(state.own, 'alpha-noopener', 'noopener'); "
                                                                 "const middle = await pop(state.own, 'alpha-middle'); await pop(middle, 'alpha-orphan'); await middle.close(); return 'OPENED';");
            expect(contains(alpha_open, "OPENED"), "alpha's tabs did not open: " + cause_of(alpha_open, 600));

            const std::vector<std::string> alpha_tabs{"alpha-own", "alpha-child", "alpha-grandchild", "alpha-noopener", "alpha-orphan"};
            const std::vector<std::string> beta_tabs{"beta-own", "beta-child"};
            const std::vector<std::string> user_tabs{"user-tab", "user-child"};
            if (result.failures.empty()) {
                expect_tabs("before a close", alpha_tabs, {});
                const std::string alpha_closed = json::dump(run_body(alpha, "return await gm.browser_close_run({});"));
                expect(contains(alpha_closed, "closedPages"), "alpha's browser_close_run did not finish: " + alpha_closed.substr(0, 300));
                expect_tabs("after alpha closed its run", beta_tabs, alpha_tabs);
                expect_tabs("after alpha closed its run", user_tabs, {});
                const std::string beta_closed = json::dump(run_body(beta, "return await gm.browser_close_run({});"));
                expect(contains(beta_closed, "closedPages"), "beta's browser_close_run did not finish: " + beta_closed.substr(0, 300));
                expect_tabs("after beta closed its run", user_tabs, beta_tabs);
            }
        }
        alpha.stop();
        beta.stop();
    }
    const auto deadline = Clock::now() + std::chrono::seconds(30);
    while (gate > 0 && !has_exited(gate) && Clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (gate > 0 && !has_exited(gate)) kill_processes(process_tree({gate}));
    kill_processes(processes_mentioning(sandbox.string()));
    fs::remove_all(sandbox, ec);
    result.summary = "closing a run closes the tabs its pages opened with window.open, also a popup of a popup, a noopener popup and one whose opener is gone, and leaves another run's tabs and the user's tabs open, one of which the run had used (wall " +
                     std::to_string(std::chrono::duration<double>(Clock::now() - started).count()) + " s)";
    return result;
#endif
}

}
