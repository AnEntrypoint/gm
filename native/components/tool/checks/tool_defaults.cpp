#include "gm/tool.hpp"
#include "support.hpp"
#if !defined(_WIN32)

#include <chrono>
#include <filesystem>
#include <system_error>

namespace gm::tool {
using namespace support;
namespace {

namespace fs = std::filesystem;

}

CheckResult check_tool_defaults(const std::string& binary) {
    CheckResult result;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path sandbox = fs::temp_directory_path() / ("gm-tool-defaults-" + std::to_string(stamp % 1000000));
    const fs::path workspace = sandbox / "ws";
    fs::create_directories(workspace);
    {
        Session session(std::vector<std::string>{binary, "worker", "--workspace", workspace.string(), "--run-dir", (workspace / "runs" / "check").string()}, workspace, sandbox, 180000);
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            start_session(session, "check-tool-defaults");
            const std::string listed = json::dump(session.rpc("tools/list", json::Object{}));
            if (!contains(listed, "old_string") || !contains(listed, "new_string") || !contains(listed, "edit_file takes path, old and new")) {
                result.failures.push_back("run_code's description does not name edit_file's real parameters old and new with its aliases: " + listed.substr(0, 300));
            }
            if (!contains(listed, "compactChildren defaults to true")) {
                result.failures.push_back("next_context does not state that compactChildren defaults to true: " + listed.substr(0, 300));
            }
        }
        session.stop();
    }
    std::error_code ignored;
    fs::remove_all(sandbox, ignored);
    if (result.failures.empty()) result.summary = "run_code's description names edit_file's parameters old and new with the old_string and new_string aliases, and next_context's description states that compactChildren defaults to true";
    return result;
}

}
#else

namespace gm::tool {

CheckResult check_tool_defaults(const std::string&) {
    CheckResult result;
    result.summary = "skipped: POSIX-only check, runs on Linux and macOS";
    return result;
}

}
#endif
