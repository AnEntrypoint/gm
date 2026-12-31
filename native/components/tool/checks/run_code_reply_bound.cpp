#include "gm/tool.hpp"
#include "support.hpp"

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace gm::tool {
namespace {

constexpr std::size_t kFileChars = 80000;
constexpr std::size_t kInlineBound = 50000;
constexpr std::size_t kWholeChars = 45000;
constexpr const char* kFileBody = "const r = await gm.read_file({ path: 'big.txt', full: true }); return String(r.output ?? '');";
constexpr const char* kWholeBody = "return 'w'.repeat(45000);";
constexpr std::size_t kSerializedBound = 50000;
constexpr const char* kEscapedBody = "return '\"\\\\n'.repeat(15000);";
constexpr const char* kMarkBody = "return 'SENT' + 'ONCE and more text';";
constexpr const char* kMark = "SENTONCE";
constexpr const char* kConsoleBody = "console.log('x'.repeat(30000)); return 'done';";

std::string digits_text(std::size_t count) {
    std::string text;
    text.reserve(count);
    for (std::size_t i = 0; text.size() < count; ++i) text += static_cast<char>('0' + i % 10);
    return text;
}

}

CheckResult check_run_code_reply_bound(const std::string& binary) {
    CheckResult result;
    const std::filesystem::path sandbox = support::fresh_sandbox("run-code-reply-bound");
    const std::filesystem::path workspace = sandbox / "ws";
    const std::string file_text = digits_text(kFileChars);
    std::ofstream(workspace / "big.txt", std::ios::binary) << file_text;
    json::Value returned;
    json::Value printed;
    json::Value whole;
    std::size_t escaped_reply = 0;
    std::size_t sent = 0;
    bool started = false;
    {
        Session session(binary, workspace, sandbox, 300000, true);
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            started = true;
            support::start_session(session, "check-run-code-reply-bound");
            returned = tool_json(session, "run_code", json::Object{{"body", kFileBody}});
            const std::string reply = json::dump(session.rpc("tools/call", json::Object{{"name", "run_code"}, {"arguments", json::Object{{"body", kMarkBody}}}}));
            for (std::size_t at = reply.find(kMark); at != std::string::npos; at = reply.find(kMark, at + 1)) ++sent;
            printed = tool_json(session, "run_code", json::Object{{"body", kConsoleBody}});
            whole = tool_json(session, "run_code", json::Object{{"body", kWholeBody}});
            escaped_reply = tool_text(session, "run_code", json::Object{{"body", kEscapedBody}}).size();
        }
    }
    const std::string output_path = started ? support::text_of(returned, "outputPath") : std::string();
    const std::string kept = output_path.empty() ? std::string() : support::read_text(output_path);
    std::error_code ec;
    std::filesystem::remove_all(sandbox, ec);
    if (!started) return result;

    const std::string inline_with_marker = support::text_of(returned, "output");
    const std::size_t marker_at = inline_with_marker.rfind("\n<<<gm-cut");
    const std::string inline_text = marker_at == std::string::npos ? inline_with_marker : inline_with_marker.substr(0, marker_at);
    const json::Value* truncated = returned.find("truncated");
    if (truncated == nullptr || !truncated->is_bool() || !truncated->as_bool()) {
        result.failures.push_back("file body: an 80000-character reply is not marked truncated");
    }
    if (inline_with_marker.size() > kInlineBound) {
        result.failures.push_back("file body: the reply holds " + std::to_string(inline_with_marker.size()) + " characters of the file inline, expected at most " + std::to_string(kInlineBound));
    }
    if (file_text.compare(0, inline_text.size(), inline_text) != 0) {
        result.failures.push_back("file body: the inline text is not the start of the file");
    }
    if (output_path.empty()) {
        result.failures.push_back("file body: no outputPath");
    } else {
        if (kept.size() != kFileChars) {
            result.failures.push_back("file body: the outputPath file holds " + std::to_string(kept.size()) + " characters, expected the whole " + std::to_string(kFileChars));
        }
    }
    if (support::text_of(whole, "output") != std::string(kWholeChars, 'w')) result.failures.push_back("whole body: a 45000-character reply did not arrive whole in one reply");
    if (escaped_reply == 0 || escaped_reply > kSerializedBound) result.failures.push_back("escaped body: the reply text is " + std::to_string(escaped_reply) + " characters, expected at most " + std::to_string(kSerializedBound));
    if (sent != 1) result.failures.push_back("text body: the reply holds the returned text " + std::to_string(sent) + " times, expected once");
    const std::string console_output = support::text_of(printed, "output");
    if (console_output.size() > kInlineBound) {
        result.failures.push_back("console body: the reply holds " + std::to_string(console_output.size()) + " characters of console output inline, expected at most " + std::to_string(kInlineBound));
    }
    if (console_output != "done") {
        result.failures.push_back("console body: the reply is not the returned value 'done'");
    }
    result.summary = "a run_code body returning a 80000-character file replies with at most 50000 characters inline, marked truncated, with an outputPath holding all 80000, and a 45000-character reply arrives whole; a body that console.logs 30000 characters keeps them out of the reply; a returned text is in the raw reply once";
    return result;
}

}
