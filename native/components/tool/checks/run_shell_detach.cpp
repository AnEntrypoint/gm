#include "gm/tool.hpp"
#include "support.hpp"

#include <chrono>
#include <filesystem>
#include <system_error>
#include <thread>

namespace gm::tool {
namespace {

namespace fs = std::filesystem;

constexpr const char* kBody =
    "const started = await gm.run_shell({ command: 'setsid nohup sh -c \"trap : PIPE; sleep 1; echo late-stdout; echo survived > detached.flag\" & echo started', timeoutMs: 10000 });\n"
    "return { started: started.output };\n";

}

#if defined(__linux__)
CheckResult check_run_shell_detach(const std::string& binary) {
    CheckResult result;
    const auto started = std::chrono::steady_clock::now();
    const auto stamp = started.time_since_epoch().count();
    const fs::path sandbox = fs::temp_directory_path() / ("gm-run-shell-detach-" + std::to_string(stamp));
    const fs::path workspace = sandbox / "ws";
    fs::create_directories(workspace);
    long long returned_ms = -1;
    {
        Session session(binary, workspace, sandbox, 180000, true);
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            start_session(session, "check-run-shell-detach");
            const json::Value reply = tool_json(session, "run_code", json::Object{{"format", "esm"}, {"timeoutMs", 60000}, {"body", kBody}});
            const auto returned = std::chrono::steady_clock::now();
            returned_ms = std::chrono::duration_cast<std::chrono::milliseconds>(returned - started).count();
            const json::Value out = output_value(reply);
            if (!out.is_object()) {
                result.failures.push_back("the run did not return its reply: " + json::dump(reply).substr(0, 240));
            } else {
                std::error_code ec;
                while (!fs::exists(workspace / "detached.flag", ec) && std::chrono::steady_clock::now() - returned < std::chrono::seconds(8)) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
                if (!fs::exists(workspace / "detached.flag", ec)) {
                    result.failures.push_back("a child that run_shell detached with setsid nohup, and that wrote to its stdout after run_shell returned, did not finish: its output pipe was closed under it, so it died before writing detached.flag; run_shell returned after " + std::to_string(returned_ms) + " ms");
                }
            }
        }
    }
    std::error_code ignored;
    fs::remove_all(sandbox, ignored);
    result.summary = "a child that run_shell starts with setsid nohup and that writes to its stdout after run_shell returned still finishes (run_shell returned after " + std::to_string(returned_ms) + " ms)";
    return result;
}
#else
CheckResult check_run_shell_detach(const std::string&) {
    CheckResult result;
    result.summary = "skipped (platform: setsid is Linux only)";
    return result;
}
#endif

}
