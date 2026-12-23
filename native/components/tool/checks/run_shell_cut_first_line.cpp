#include "gm/tool.hpp"
#include "support.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

namespace gm::tool {

namespace {

struct Reply {
    std::size_t length = 0;
    std::string first;
    std::string last;
    bool truncated = false;
    bool compressed = false;
    std::string path;
    std::string file_text;
};

std::size_t seq_chars(std::size_t last) {
    std::size_t total = 0;
    for (std::size_t i = 1; i <= last; ++i) total += std::to_string(i).size() + 1;
    return total;
}

bool ends_with_cut_line(const std::string& tail) {
    const std::string trimmed = tail.substr(0, tail.find_last_not_of('\n') + 1);
    const std::size_t newline = trimmed.find_last_of('\n');
    const std::string line = newline == std::string::npos ? trimmed : trimmed.substr(newline + 1);
    return line.starts_with("<<<gm-cut omitted=") && line.ends_with(" full=true>>>");
}

Reply run_shell_body(Session& session, const std::string& command, const std::string& options) {
    Reply reply;
    const std::string body = "const s = await gm.run_shell({ command: \"" + command + "\"" + options +
                             " }); const text = String(s.output ?? ''); return { length: text.length, first: text.slice(0, 400), last: text.slice(-400), truncated: s.truncated === true, compressed: s.compressed === true, outputPath: s.outputPath ?? null };";
    const json::Value answer = output_value(tool_json(session, "run_code", json::Object{{"body", body}}));
    if (const json::Value* value = answer.find("length"); value != nullptr && value->is_number()) reply.length = static_cast<std::size_t>(value->as_number());
    if (const json::Value* value = answer.find("first"); value != nullptr && value->is_string()) reply.first = value->as_string();
    if (const json::Value* value = answer.find("last"); value != nullptr && value->is_string()) reply.last = value->as_string();
    if (const json::Value* value = answer.find("truncated"); value != nullptr && value->is_bool()) reply.truncated = value->as_bool();
    if (const json::Value* value = answer.find("compressed"); value != nullptr && value->is_bool()) reply.compressed = value->as_bool();
    if (const json::Value* value = answer.find("outputPath"); value != nullptr && value->is_string()) reply.path = value->as_string();
    if (!reply.path.empty()) {
        std::ifstream in(reply.path, std::ios::binary);
        std::ostringstream all;
        all << in.rdbuf();
        reply.file_text = all.str();
    }
    return reply;
}

void expect_whole(CheckResult& result, const std::string& label, const Reply& reply, std::size_t expected) {
    if (reply.length != expected) result.failures.push_back(label + ": the body got " + std::to_string(reply.length) + " characters, expected the whole " + std::to_string(expected));
    if (reply.truncated || reply.compressed) result.failures.push_back(label + ": the reply is condensed or cut");
    if (reply.first.rfind("1\n2\n3\n", 0) != 0) result.failures.push_back(label + ": the output does not begin with the first lines");
}

void expect_kept_file(CheckResult& result, const std::string& label, const Reply& reply, std::size_t expected) {
    if (reply.path.empty()) {
        result.failures.push_back(label + ": no outputPath");
        return;
    }
    if (reply.file_text.size() != expected) result.failures.push_back(label + ": the outputPath file holds " + std::to_string(reply.file_text.size()) + " characters, expected the whole " + std::to_string(expected));
}

}

CheckResult check_run_shell_cut_first_line(const std::string& binary) {
    CheckResult result;
    const std::filesystem::path sandbox = support::fresh_sandbox("run-shell-cut-first-line");
    Reply small;
    Reply condensed;
    Reply raw;
    Reply full;
    Reply huge;
    bool started = false;
    {
        Session session(binary, sandbox / "ws", sandbox, 300000, true);
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            started = true;
            support::start_session(session, "check-run-shell-cut-first-line");
            small = run_shell_body(session, "seq 1 150", "");
            condensed = run_shell_body(session, "seq 1 3000", "");
            raw = run_shell_body(session, "seq 1 3000", ", raw: true");
            full = run_shell_body(session, "seq 1 3000", ", full: true");
            huge = run_shell_body(session, "seq 1 300000", ", raw: true");
        }
    }
    std::error_code ec;
    std::filesystem::remove_all(sandbox, ec);
    if (!started) return result;
    expect_whole(result, "small", small, seq_chars(150));
    expect_whole(result, "raw", raw, seq_chars(3000));
    expect_whole(result, "full", full, seq_chars(3000));
    if (!condensed.compressed) result.failures.push_back("condensed: a 3000-line reply without raw is not condensed");
    if (condensed.first.find("CONDENSED, not the whole output") == std::string::npos) result.failures.push_back("condensed: the reply does not say on its first line that it is condensed: " + condensed.first);
    if (condensed.length >= seq_chars(3000)) result.failures.push_back("condensed: the condensed view is not shorter than the output");
    if (!ends_with_cut_line(condensed.last)) result.failures.push_back("condensed: the reply does not end with its cut line");
    expect_kept_file(result, "condensed", condensed, seq_chars(3000));
    if (!huge.truncated) result.failures.push_back("huge: a raw reply over 1048576 characters is not marked truncated");
    if (!ends_with_cut_line(huge.last)) result.failures.push_back("huge: the reply does not end with its cut line");
    if (huge.length < 1048576 || huge.length > 1048576 + 400) result.failures.push_back("huge: the inline part is " + std::to_string(huge.length) + " characters, expected the first 1048576");
    if (!huge.path.empty() && huge.last.find("outputPath=" + huge.path + " ") == std::string::npos) result.failures.push_back("huge: the cut line does not carry the complete outputPath");
    expect_kept_file(result, "huge", huge, seq_chars(300000));
    result.summary = "run_shell returns the whole text for small, raw and full replies, condenses a long reply by default with outputPath holding all of it, and cuts a raw reply over 1048576 characters with a cut line at its end that names outputPath";
    return result;
}

}
