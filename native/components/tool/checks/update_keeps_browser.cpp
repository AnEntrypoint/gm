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

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

#if defined(__linux__)
constexpr std::int64_t kCallMs = 180000;
constexpr const char* kReexecMarker = "re-executing the relay on the new build";
constexpr const char* kBothMarker = "re-executing waits for an open browser and 1 running job(s)";
constexpr const char* kJobMarker = "re-executing waits for 1 running job(s)";
constexpr auto kMarkerLimit = std::chrono::seconds(15);
constexpr auto kPastGateGrace = std::chrono::seconds(20);
constexpr auto kJobHold = std::chrono::seconds(5);
constexpr auto kHandoverLimit = std::chrono::seconds(40);

json::Value run_body(Session& session, const std::string& body) {
    return envelope_of(session.rpc("tools/call", json::Object{{"name", "run_code"}, {"arguments", json::Object{{"format", "esm"}, {"timeoutMs", kCallMs}, {"body", body}}}}));
}

std::string in_page(Session& session, const std::string& code) {
    return json::dump(run_body(session, "return await gm.playwriter_execute({ code: " + json::quote(code) + " });"));
}

template <typename Condition>
bool reached(std::chrono::milliseconds limit, Condition condition) {
    const auto deadline = Clock::now() + limit;
    while (!condition()) {
        if (Clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return true;
}
#endif

}

CheckResult check_update_keeps_browser([[maybe_unused]] const std::string& binary) {
    CheckResult result;
#if !defined(__linux__)
    result.summary = "skipped (not on this platform: the check watches /proc for the worker, which this platform lacks)";
    return result;
#else
    const auto started = Clock::now();
    const auto expect = [&result](bool condition, const std::string& text) {
        if (!condition) result.failures.push_back(text);
    };
    const fs::path host = fs::path(binary).parent_path();
    const std::string stamp = first_word(proc::run({binary, "--version"}, {}, {}, 30000).out);
    const fs::path repo = checkout_root();
    const char* real_home = std::getenv("HOME");
    const fs::path installed = fs::path(real_home == nullptr ? "" : real_home) / ".gmnew" / "pw";
    std::error_code ec;
    expect(!stamp.empty(), "the build reports no stamp");
    expect(!repo.empty(), "run from the checkout: no skills/gm/SKILL.md in the working directory or its parents");
    expect(fs::is_directory(installed, ec), "no installed playwriter package at " + installed.string() + "; this check reuses it and never installs one");
    if (!result.failures.empty()) return result;

    const std::string second = std::string(1, stamp[0] == '0' ? '1' : '0') + stamp.substr(1);
    const std::string token = std::to_string(started.time_since_epoch().count());
    const fs::path scratch = fs::temp_directory_path() / ("gm-update-browser-" + token);
    const fs::path install = scratch / ".gmnew";
    const fs::path workspace = scratch / "ws";
    fs::create_directories(workspace, ec);
    std::string error;
    if (!stage_build(install / "versions" / stamp, host, repo, stamp, stamp, error) || !stage_build(install / "versions" / second, host, repo, stamp, second, error)) {
        result.failures.push_back("could not stage the builds: " + error);
        fs::remove_all(scratch, ec);
        return result;
    }
    stage_playwriter(installed, install / "pw", ec);
    expect(!ec, "could not stage playwriter: " + ec.message());
    fs::create_directory_symlink(fs::path("versions") / stamp, install / "current", ec);

    long long gate = 0;
    long long handover_ms = -1;
    {
        Session session(std::vector<std::string>{"env", "GMNEW_AUTO_UPDATE=0", (install / "current" / "gm").string(), "serve", "--workspace", workspace.string(),
                                                 "--run-dir", (workspace / "runs" / "live").string()},
                        workspace, scratch, 420000);
        expect(session.started(), "the relay did not start from " + (install / "current" / "gm").string());
        if (session.started()) {
            start_session(session, "check-update-keeps-browser");
            const std::string opened = in_page(session, "state.live = await context.newPage(); await state.live.goto('data:text/html,<title>live match</title>'); await state.live.evaluate(() => { window.match = '" + token + "'; }); return 'OPENED';");
            std::smatch found;
            if (std::regex_search(opened, found, std::regex("gate pid ([0-9]+)"))) gate = std::stoll(found[1].str());
            expect(contains(opened, "OPENED") && gate > 0, "the live page did not open: " + cause_of(opened, 400));
            const std::string job = json::dump(run_body(session, "return await gm.job_start({ job: 'held', command: 'sleep 600' });"));
            const long long worker = worker_under(session.pid(), stamp);
            expect(worker != 0, "no worker of " + stamp + " runs under the relay before the update: " + job.substr(0, 200));

            if (result.failures.empty()) {
                point(install, second);
                expect(reached(kMarkerLimit, [&] { return contains(session.stderr_text(), kBothMarker); }), "the relay did not say that the update waits for the browser and the job: " + tail_of(session.stderr_text(), 600));
                std::this_thread::sleep_for(kPastGateGrace);
                expect(!contains(session.stderr_text(), kReexecMarker) && worker_under(session.pid(), stamp) == worker, "the update replaced worker " + std::to_string(worker) + " while the run held a live page and a job");
                const std::string kept = in_page(session, "return 'MATCH ' + (state.live && !state.live.isClosed() ? await state.live.evaluate(() => window.match) : 'gone');");
                expect(contains(kept, "MATCH " + token), "the live page did not keep its state across the update: " + cause_of(kept, 400));

                const std::string closed = json::dump(run_body(session, "return await gm.browser_close_run({});"));
                expect(reached(kMarkerLimit, [&] { return contains(session.stderr_text(), kJobMarker); }), "the relay did not say that the update still waits for the job after " + closed.substr(0, 200) + ": " + tail_of(session.stderr_text(), 600));
                std::this_thread::sleep_for(kJobHold);
                expect(worker_under(session.pid(), stamp) == worker, "the update replaced the worker while the run's job was still running");

                const std::string stopped = json::dump(run_body(session, "return await gm.job_stop({ job: 'held' });"));
                const auto free_at = Clock::now();
                const bool moved = reached(kHandoverLimit, [&] { return worker_under(session.pid(), second) != 0; });
                if (moved) handover_ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - free_at).count();
                expect(moved, "the worker does not run " + second + " after the run let go of its browser and job (" + stopped.substr(0, 200) + "): " + tail_of(session.stderr_text(), 600));
                const json::Value after = tool_json(session, "next_context", json::Object{});
                expect(flag_of(after, "ok"), "next_context after the update did not answer ok: " + json::dump(after).substr(0, 300));
            }
        }
        session.stop();
    }
    if (gate > 0 && !reached(std::chrono::seconds(30), [&] { return has_exited(gate); })) kill_processes(process_tree({gate}));
    kill_processes(processes_mentioning(scratch.string()));
    fs::remove_all(scratch, ec);
    if (result.failures.empty()) {
        result.summary = stamp + " -> " + second + ": the update waited while the run held a live page and a job, the page kept its state, and the worker ran " + second + " " + std::to_string(handover_ms) +
                         " ms after the run let go of both (wall " + std::to_string(std::chrono::duration<double>(Clock::now() - started).count()) + " s)";
    }
    return result;
#endif
}

}
