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

CheckResult check_write_file_object_refused(const std::string& binary) {
    CheckResult result;
    const auto started = std::chrono::steady_clock::now();
    const auto stamp = started.time_since_epoch().count();
    const fs::path sandbox = fs::temp_directory_path() / ("gm-write-object-" + std::to_string(stamp));
    const fs::path workspace = sandbox / "ws";
    fs::create_directories(workspace);
    {
        Session session(binary, workspace, sandbox, 180000, true);
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            start_session(session, "check-write-file-object-refused");
            const std::string refused = run_body(session, "return await gm.write_file({ path: 'out.txt', content: { output: 'a' } })");
            if (!contains(refused, "content must be a string")) result.failures.push_back("write_file accepted an object as its content: " + refused.substr(0, 500));
            if (!contains(refused, "\"ok\":false")) result.failures.push_back("write_file did not report its refusal as a failure: " + refused.substr(0, 500));
            std::error_code ignored;
            if (fs::exists(workspace / "out.txt", ignored)) result.failures.push_back("write_file created out.txt from an object content");
        }
        session.stop();
    }
    std::error_code ignored;
    fs::remove_all(sandbox, ignored);
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    if (result.failures.empty()) result.summary = "write_file refuses an object content, names the output field, and writes no file (wall " + std::to_string(wall) + " s)";
    return result;
}

}
