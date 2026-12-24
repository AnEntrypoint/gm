#include "gm/tool.hpp"
#include "support.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace gm::tool {
using namespace support;

namespace {

namespace fs = std::filesystem;

json::Value run_body(Session& session, const std::string& body, std::int64_t timeout_ms = 60000) {
    return envelope_of(session.rpc("tools/call", json::Object{{"name", "run_code"}, {"arguments", json::Object{{"format", "esm"}, {"timeoutMs", timeout_ms}, {"body", body}}}}));
}

std::string wrote_of(const json::Value* reply) {
    const json::Value* names = reply == nullptr ? nullptr : reply->find("wrote");
    return names == nullptr ? "none" : json::dump(*names);
}

}

CheckResult check_run_wrote(const std::string& binary) {
    CheckResult result;
    const auto expect_names = [&result](const std::string& when, const json::Value* reply, const std::string& names) {
        const std::string wrote = wrote_of(reply);
        if (wrote != names) result.failures.push_back(when + ": expected wrote " + names + ", got " + wrote);
    };
    const fs::path scratch = fresh_sandbox("run-wrote");
    const fs::path workspace = scratch / "ws";
    const fs::path outside = scratch / "outside.txt";
    for (const char* name : {"a.txt", "b.txt", "untouched.txt"}) std::ofstream(workspace / name) << "first\n";
    for (const std::vector<std::string>& args : {std::vector<std::string>{"init", "-q"}, std::vector<std::string>{"add", "a.txt", "b.txt", "untouched.txt"}}) {
        std::vector<std::string> argv{"git", "-C", workspace.string()};
        argv.insert(argv.end(), args.begin(), args.end());
        const auto made = proc::run(argv, workspace, {}, 30000);
        if (!made.started || made.exit_code != 0) result.failures.push_back("git " + args.front() + " failed: " + failure_text(made));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    {
        Session session(binary, workspace, scratch);
        connect(session);
        const json::Value read = run_body(session, "return (await gm.read_file({ path: 'a.txt' })).output;");
        expect_names("a body that only reads", &read, "none");
        const json::Value direct = run_body(session, "await gm.write_file({ path: 'a.txt', content: 'second' }); await gm.run_shell({ command: 'echo more >> b.txt' }); return 1;");
        expect_names("a body that writes with a verb and with the shell", &direct, "[\"a.txt\",\"b.txt\"]");
        if (direct.find("wroteNote") == nullptr) result.failures.push_back("the reply names files and does not say to read them again");
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        const json::Value failed = run_body(session, "await gm.write_file({ path: 'c.txt', content: 'x' }); throw new Error('after the write');");
        expect_names("a body that fails after a write", &failed, "[\"c.txt\"]");
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        const json::Value away = run_body(session, "await gm.write_file({ path: " + json::quote(outside.generic_string()) + ", content: 'x' }); return 1;");
        expect_names("a body that writes outside the workspace", &away, "[" + json::quote(outside.generic_string()) + "]");
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        const json::Value background = run_body(session, "await gm.write_file({ path: 'd.txt', content: 'x' }); await new Promise((done) => setTimeout(done, 6000)); await gm.write_file({ path: 'e.txt', content: 'x' }); return 1;", 2000);
        const json::Value* job = background.find("background");
        if (job == nullptr || !job->is_string()) {
            result.failures.push_back("the long body did not go to the background: " + json::dump(background).substr(0, 400));
        } else {
            expect_names("the reply of a body that goes to the background", &background, "[\"d.txt\"]");
            const json::Value ended = run_body(session, "return await gm.job_status({ job: " + json::quote(job->as_string()) + ", waitMs: 30000 });");
            const json::Value* status = ended.find("output");
            expect_names("job_status of the ended background body", status, "[\"d.txt\",\"e.txt\"]");
        }
        session.stop();
    }
    std::error_code ec;
    fs::remove_all(scratch, ec);
    result.summary = "a run_code reply names the files that changed while the body ran, written by a verb or by the shell, inside or outside the workspace, also when the body fails; a background body names them in its first reply and all of them in job_status; a body that only reads names none";
    return result;
}

}
