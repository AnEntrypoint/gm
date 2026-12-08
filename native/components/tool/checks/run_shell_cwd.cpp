#include "gm/tool.hpp"
#include "support.hpp"

#include <chrono>
#include <filesystem>
#include <system_error>

namespace gm::tool {
using namespace support;
namespace {

namespace fs = std::filesystem;

constexpr const char* kBody = R"JS(
await gm.run_shell({ command: 'mkdir -p sub' });
const inSub = await gm.run_shell({ command: 'pwd', cwd: 'sub' });
const missing = await gm.run_shell({ command: 'pwd', cwd: 'nope' });
const atRoot = await gm.run_shell({ command: 'pwd' });
return { inSub: JSON.stringify(inSub), missing: JSON.stringify(missing), atRoot: JSON.stringify(atRoot) };
)JS";

}

CheckResult check_run_shell_cwd(const std::string& binary) {
    CheckResult result;
    const auto started = std::chrono::steady_clock::now();
    const auto stamp = started.time_since_epoch().count();
    const fs::path sandbox = fs::temp_directory_path() / ("gm-run-shell-cwd-" + std::to_string(stamp));
    const fs::path workspace = sandbox / "ws";
    fs::create_directories(workspace);
    {
        Session session(binary, workspace, sandbox, 180000, true);
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            start_session(session, "check-run-shell-cwd");
            const std::string reply = json::dump(envelope_of(tool_json(session, "run_code", json::Object{{"body", kBody}})));
            if (!contains(reply, "/sub")) result.failures.push_back("run_shell with cwd sub did not run in sub: " + reply.substr(0, 600));
            if (!contains(reply, "no such directory: nope")) result.failures.push_back("run_shell with a missing cwd was not refused by name: " + reply.substr(0, 600));
            const std::size_t at_root = reply.find("atRoot");
            if (at_root == std::string::npos || contains(reply.substr(at_root), "/sub")) result.failures.push_back("run_shell without cwd ran in sub instead of the workspace root: " + reply.substr(0, 600));
        }
        session.stop();
    }
    std::error_code ignored;
    fs::remove_all(sandbox, ignored);
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    if (result.failures.empty()) result.summary = "run_shell runs in its cwd when it is a directory of the workspace, refuses a missing one by name, and runs in the workspace root without a cwd (wall " + std::to_string(wall) + " s)";
    return result;
}

}
