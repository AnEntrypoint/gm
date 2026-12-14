#include "gm/tool.hpp"
#include "support.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <system_error>

namespace gm::tool {
namespace {

namespace fs = std::filesystem;

constexpr const char* kRepeated = "echo gm-repeated-check";
constexpr const char* kOnce = "echo gm-single-check";
constexpr const char* kJob = "echo gm-job-check";

std::optional<std::string> row_for(const json::Value& checks, const std::string& command) {
    if (!checks.is_array()) return std::nullopt;
    for (const json::Value& row : checks.as_array()) {
        if (!row.is_string()) continue;
        const std::string& line = row.as_string();
        if (line.rfind(command + " ", 0) == 0) return line;
    }
    return std::nullopt;
}

std::optional<long long> field_of(const std::string& line, const std::string& key) {
    const std::string marker = " " + key + "=";
    const std::size_t at = line.find(marker);
    if (at == std::string::npos) return std::nullopt;
    return std::stoll(line.substr(at + marker.size()));
}

bool count_is(const std::optional<std::string>& row, long long expected) {
    if (!row) return false;
    const std::optional<long long> count = field_of(*row, "count");
    return count && *count == expected;
}

bool flag_true(const json::Value& value, const std::string& dotted) {
    const json::Value* found = value_at(value, dotted);
    return found != nullptr && found->is_bool() && found->as_bool();
}

bool timed(const std::optional<std::string>& row) {
    if (!row) return false;
    return field_of(*row, "totalMs").has_value() && field_of(*row, "lastMs").has_value();
}

}

CheckResult check_repeated_checks(const std::string& binary) {
    CheckResult result;
    const auto started = std::chrono::steady_clock::now();
    const auto stamp = started.time_since_epoch().count();
    const fs::path sandbox = fs::temp_directory_path() / ("gm-repeated-checks-" + std::to_string(stamp));
    const fs::path workspace = sandbox / "ws";
    fs::create_directories(workspace);
    {
        std::ofstream(workspace / "README.md") << "x\n";
        Session session(binary, workspace, sandbox, 180000, true);
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            start_session(session, "repeated-checks-check");

            const std::string ran_body = "for (let i = 0; i < 3; i += 1) await gm.run_shell({ command: " + json::quote(kRepeated) + " }); await gm.run_shell({ command: " + json::quote(kOnce) + " }); return 'ran';";
            const json::Value ran_reply = tool_json(session, "run_code", json::Object{{"body", ran_body}});
            if (!flag_true(ran_reply, "ok")) result.failures.push_back("run_code did not run: " + json::dump(ran_reply).substr(0, 300));
            const std::string job_body = "for (const job of ['gm-job-a', 'gm-job-b']) await gm.job_start({ job, command: " + json::quote(kJob) + ", timeoutMs: 20000 }); for (const job of ['gm-job-a', 'gm-job-b']) await gm.job_status({ job, waitMs: 20000 }); return 'jobs';";
            const json::Value jobs_reply = tool_json(session, "run_code", json::Object{{"body", job_body}});
            if (!flag_true(jobs_reply, "ok")) result.failures.push_back("the jobs run did not run: " + json::dump(jobs_reply).substr(0, 300));

            const json::Value reply = tool_json(session, "next_context", json::Object{{"full", true}});
            const json::Value* checks = value_at(reply, "checks");
            const json::Value empty;
            const json::Value& rows = checks != nullptr ? *checks : empty;
            if (json::dump(reply).find("\"kind\":\"check\"") != std::string::npos) result.failures.push_back("a check event is in the raw feed of next_context");
            const auto repeated = row_for(rows, kRepeated);
            if (!repeated) result.failures.push_back("next_context does not list the repeated command: " + json::dump(rows).substr(0, 400));
            if (!count_is(repeated, 3)) result.failures.push_back("the repeated command's count is not 3: " + repeated.value_or(std::string("missing")));
            if (!timed(repeated)) result.failures.push_back("the repeated command has no wall time");
            const auto job = row_for(rows, kJob);
            if (!count_is(job, 2)) result.failures.push_back("the job command's count is not 2 after two job ends: " + job.value_or(std::string("missing")));
            if (!timed(job)) result.failures.push_back("the job command has no wall time");
            if (row_for(rows, kOnce)) result.failures.push_back("a command run once is listed as repeated: " + json::dump(rows).substr(0, 400));
        }
        session.stop();
    }
    std::error_code ignored;
    fs::remove_all(sandbox, ignored);
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    result.summary = "next_context lists a run_shell command run three times and a job command ended twice, each with its count and wall time, and leaves out a command run once (wall " + std::to_string(wall) + " s)";
    return result;
}

}
