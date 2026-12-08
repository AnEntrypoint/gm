#include "gm/tool.hpp"
#include "support.hpp"

#include <chrono>
#include <filesystem>
#include <system_error>

namespace gm::tool {
using namespace support;
namespace {

namespace fs = std::filesystem;

std::string run_body(Session& session, const std::string& body) {
    return json::dump(envelope_of(tool_json(session, "run_code", json::Object{{"body", body}})));
}

}

CheckResult check_run_code_bare_expression(const std::string& binary) {
    CheckResult result;
    const auto started = std::chrono::steady_clock::now();
    const auto stamp = started.time_since_epoch().count();
    const fs::path sandbox = fs::temp_directory_path() / ("gm-run-code-bare-" + std::to_string(stamp));
    const fs::path workspace = sandbox / "ws";
    fs::create_directories(workspace);
    {
        Session session(binary, workspace, sandbox, 180000, true);
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            start_session(session, "check-run-code-bare-expression");
            const std::string bare = run_body(session, "2 + 3");
            if (!contains(bare, "\"output\":5,")) result.failures.push_back("a body that is a bare expression did not return its value: " + bare.substr(0, 500));
            const std::string explicit_return = run_body(session, "return 7");
            if (!contains(explicit_return, "\"output\":7,")) result.failures.push_back("a body with an explicit return did not return its value: " + explicit_return.substr(0, 500));
            const std::string statements = run_body(session, "const a = 4; return a * 2");
            if (!contains(statements, "\"output\":8,")) result.failures.push_back("a body with a declaration and an explicit return did not return its value: " + statements.substr(0, 500));
        }
        session.stop();
    }
    std::error_code ignored;
    fs::remove_all(sandbox, ignored);
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    if (result.failures.empty()) result.summary = "a single-line expression body returns its value, a body with an explicit return still does, and a body with a declaration keeps its return (wall " + std::to_string(wall) + " s)";
    return result;
}

}
