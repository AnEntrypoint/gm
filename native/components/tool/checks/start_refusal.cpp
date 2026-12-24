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

#if defined(__linux__)
namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

constexpr std::int64_t kCallMs = 180000;
json::Value run_body(Session& session, const std::string& body) {
    return envelope_of(session.rpc("tools/call", json::Object{{"name", "run_code"}, {"arguments", json::Object{{"format", "esm"}, {"timeoutMs", kCallMs}, {"body", body}}}}));
}

std::string in_browser(Session& session, const std::string& code) {
    return json::dump(run_body(session, "return await gm.playwriter_execute({ code: " + json::quote(code) + " });"));
}

}
#endif

CheckResult check_start_refusal([[maybe_unused]] const std::string& binary) {
    CheckResult result;
#if !defined(__linux__)
    result.summary = "skipped (not on this platform: the check stages an install for a relay on Linux)";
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

    const fs::path scratch = fresh_sandbox("start-refusal");
    const fs::path install = scratch / ".gmnew";
    const fs::path build = install / "versions" / stamp;
    const fs::path workspace = scratch / "ws";
    fs::create_directories(workspace, ec);
    std::string error;
    if (!stage_build(build, host, repo, stamp, stamp, error)) {
        result.failures.push_back("could not stage the build: " + error);
        fs::remove_all(scratch, ec);
        return result;
    }
    stage_playwriter(installed, install / "pw", ec);
    expect(!ec, "could not stage playwriter: " + ec.message());
    fs::create_directory_symlink(fs::path("versions") / stamp, install / "current", ec);

    long long gate = 0;
    {
        Session session(std::vector<std::string>{"env", "GMNEW_AUTO_UPDATE=0", (install / "current" / "gm").string(), "serve", "--workspace", workspace.string(), "--run-dir",
                                                 (workspace / "runs" / "live").string()},
                        workspace, scratch, 300000);
        expect(session.started(), "the relay did not start");
        if (result.failures.empty()) {
            connect(session);
            const std::string core = (build / "gm-core").string();
            const std::string ask = core + " --version >/dev/null 2>&1; core=$?; " + (build / "gm").string() + " --version >/dev/null 2>&1; app=$?; GMNEW_HOLD_ASKED=1 " + core +
                                    " --version >/dev/null 2>&1; echo core=$core app=$app asked=$?";
            const auto expect_answer = [&](const std::string& when, const std::string& answer) {
                const std::string reply = json::dump(run_body(session, "return await gm.run_shell({ command: " + json::quote(ask) + " });"));
                expect(contains(reply, answer), when + ": expected " + answer + ", got " + reply.substr(0, 400));
            };
            expect_answer("an idle run", "core=0 app=0 asked=0");
            run_body(session, "return await gm.job_start({ job: 'held', command: 'sleep 600' });");
            expect_answer("a run with a job", "core=1 app=0 asked=0");
            run_body(session, "return await gm.job_stop({ job: 'held' });");
            expect_answer("a run whose job was stopped", "core=0 app=0 asked=0");
            const std::string opened = in_browser(session, "state.live = await context.newPage(); return 'OPENED';");
            std::smatch found;
            if (std::regex_search(opened, found, std::regex("gate pid ([0-9]+)"))) gate = std::stoll(found[1].str());
            expect(contains(opened, "OPENED"), "the live page did not open: " + cause_of(opened, 400));
            expect_answer("a run with a live browser", "core=1 app=0 asked=0");
        }
        session.stop();
    }
    const auto deadline = Clock::now() + std::chrono::seconds(30);
    while (gate > 0 && !has_exited(gate) && Clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (gate > 0 && !has_exited(gate)) kill_processes(process_tree({gate}));
    kill_processes(processes_mentioning(scratch.string()));
    fs::remove_all(scratch, ec);
    result.summary = "gm-core fails the start check of a relay that does not ask its run while that run holds a browser or a job, and passes it for an idle run, for gm --version and for a relay that asked (wall " +
                     std::to_string(std::chrono::duration<double>(Clock::now() - started).count()) + " s)";
    return result;
#endif
}

}
