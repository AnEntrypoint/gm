#include "gm/tool.hpp"
#include "support.hpp"

#include <filesystem>
#include <string>
#include <system_error>

namespace gm::tool {
namespace {

constexpr std::size_t kWhole = 30000;
constexpr const char* kValueBody = "return '0123456789'.repeat(3000);";
constexpr const char* kShellBody = "const s = await gm.run_shell({ command: 'seq 1 20000' }); return { output: String(s.output ?? ''), outputPath: s.outputPath ?? null };";
constexpr const char* kJobBody = "await new Promise((resolve) => setTimeout(resolve, 3000)); return '0123456789'.repeat(3000);";

std::string last_line(const std::string& text) {
    const std::string trimmed = text.substr(0, text.find_last_not_of('\n') + 1);
    const std::size_t newline = trimmed.find_last_of('\n');
    return newline == std::string::npos ? trimmed : trimmed.substr(newline + 1);
}

std::string named_path(const std::string& text) {
    const std::string key = "outputPath=";
    const std::size_t at = text.find(key);
    if (at == std::string::npos) return std::string();
    const std::size_t end = text.find(" full=true>>>", at);
    if (end == std::string::npos) return std::string();
    return text.substr(at + key.size(), end - at - key.size());
}

std::size_t kept_chars(const std::string& path) {
    return path.empty() ? 0 : support::read_text(path).size();
}

}

CheckResult check_cut_names_whole(const std::string& binary) {
    CheckResult result;
    const std::filesystem::path sandbox = support::fresh_sandbox("cut-names-whole");
    json::Value value_reply;
    json::Value shell_answer;
    json::Value job_answer;
    bool started = false;
    {
        Session session(binary, sandbox / "ws", sandbox, 300000, true);
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            started = true;
            support::start_session(session, "check-cut-names-whole");
            value_reply = tool_json(session, "run_code", json::Object{{"body", kValueBody}});
            shell_answer = output_value(tool_json(session, "run_code", json::Object{{"body", kShellBody}}));
            const json::Value started_job = tool_json(session, "run_code", json::Object{{"body", kJobBody}, {"timeoutMs", 1000}});
            const json::Value* background = started_job.find("background");
            if (background == nullptr || !background->is_string()) {
                result.failures.push_back("the 30000-character body did not start as a background run: " + json::dump(started_job).substr(0, 240));
            } else {
                const std::string poll = "const s = await gm.job_status({ job: '" + background->as_string() +
                                         "', waitMs: 60000, value: true }); return { output: String(s.output ?? ''), outputPath: s.outputPath ?? null };";
                job_answer = output_value(tool_json(session, "run_code", json::Object{{"body", poll}}));
            }
        }
    }
    const std::string value_text = support::text_of(value_reply, "output");
    const std::string value_path = support::text_of(value_reply, "outputPath");
    const std::string shell_text = support::text_of(shell_answer, "output");
    const std::string shell_path = support::text_of(shell_answer, "outputPath");
    const std::string job_text = support::text_of(job_answer, "output");
    const std::string job_path = named_path(job_text);
    const std::size_t value_kept = kept_chars(value_path);
    const std::size_t job_kept = kept_chars(job_path);
    std::error_code ec;
    std::filesystem::remove_all(sandbox, ec);
    if (!started) return result;

    if (value_path.empty()) {
        result.failures.push_back("run_code 30000-character string: no outputPath");
    } else {
        if (last_line(value_text).find(value_path) == std::string::npos) {
            result.failures.push_back("run_code 30000-character string: the reply text does not end with a line naming outputPath " + value_path);
        }
        if (value_kept != kWhole) {
            result.failures.push_back("run_code 30000-character string: the outputPath file holds " + std::to_string(value_kept) + " characters, expected " + std::to_string(kWhole));
        }
    }
    if (shell_path.empty()) {
        result.failures.push_back("run_shell seq 1 20000: no outputPath");
    } else if (shell_text.find(shell_path) == std::string::npos) {
        result.failures.push_back("run_shell seq 1 20000: the output text does not mention outputPath " + shell_path);
    }
    if (job_path.empty()) {
        result.failures.push_back("job_status of a 30000-character body: the cut text does not name outputPath");
    } else if (job_kept < kWhole) {
        result.failures.push_back("job_status of a 30000-character body: the outputPath file holds " + std::to_string(job_kept) + " characters, expected at least " + std::to_string(kWhole));
    }
    result.summary = "a cut reply names its whole value: run_code ends its text with a line naming outputPath, run_shell's output names outputPath, and job_status's cut value names outputPath";
    return result;
}

}
