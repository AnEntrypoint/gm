#include "gm/tool.hpp"
#include "support.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

namespace gm::tool {
using namespace support;
namespace {

namespace fs = std::filesystem;

constexpr const char* kBody = R"JS(
  await gm.write_file({ path: 'src.txt', content: 'line of source text\n'.repeat(1000) });
  await gm.write_file({ path: 'small.txt', content: 'short\n' });
  const cutLine = '<' + '<<gm-cut omitted=5 outputPath=/tmp/x.txt full=true>>>';
  const whole = await gm.read_file({ path: 'src.txt' });
  const wholeCopy = await gm.write_file({ path: 'copy.txt', content: whole.output });
  const refusedCopy = await gm.write_file({ path: 'refused.txt', content: 'top\n' + cutLine + '\n' });
  const refusedStat = await gm.stat_file({ path: 'refused.txt' });
  const quoted = await gm.write_file({ path: 'quoted.txt', content: 'a cut starts with <' + '<<gm-cut and a pointer with <' + '<<gm-pointer, quoted as text' });
  const repeat = await gm.read_file({ path: 'small.txt' });
  const repeatCopy = await gm.write_file({ path: 'repeat.txt', content: repeat.output });
  const refusedEdit = await gm.edit_file({ path: 'copy.txt', old: 'line of source text', new: cutLine });
  return { quoted, wholeTruncated: whole.truncated, wholeCopy, refusedCopy, refusedStat, repeatCopy, repeat: { output: repeat.output }, refusedEdit };
)JS";

std::string repeat_line() {
    std::string text;
    for (int i = 0; i < 1000; ++i) text += "line of source text\n";
    return text;
}

std::string text_or_dump(const json::Value& value, const std::string& dotted) {
    const json::Value* found = value_at(value, dotted);
    if (found == nullptr) return {};
    return found->is_string() ? found->as_string() : json::dump(*found);
}

bool bool_at(const json::Value& value, const std::string& dotted, bool expected) {
    const json::Value* found = value_at(value, dotted);
    return found != nullptr && found->is_bool() && found->as_bool() == expected;
}

bool has(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

}

CheckResult check_cut_marker(const std::string& binary) {
    CheckResult result;
    const auto started = std::chrono::steady_clock::now();
    const auto stamp = started.time_since_epoch().count();
    const fs::path sandbox = fs::temp_directory_path() / ("gm-cut-marker-" + std::to_string(stamp));
    const fs::path workspace = sandbox / "ws";
    fs::create_directories(workspace);
    {
        Session session(binary, workspace, sandbox, 180000, true);
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            start_session(session, "check-cut-marker");
            const json::Value result_reply = tool_json(session, "run_code", json::Object{{"body", kBody}});
            const json::Value r = output_value(result_reply);

            if (read_text(workspace / "repeat.txt") != "short\n") result.failures.push_back("a repeat read is file text and must be written unchanged");
            if (read_text(workspace / "copy.txt") != repeat_line()) result.failures.push_back("copy.txt must hold the full text, not a cut");
            if (!bool_at(r, "wholeTruncated", false)) result.failures.push_back("a whole read inside run_code must not be cut");
            if (!bool_at(r, "wholeCopy.ok", true)) result.failures.push_back("a write of a whole read must succeed: " + json::dump(*value_at(r, "wholeCopy")).substr(0, 200));
            if (!bool_at(r, "quoted.ok", true)) result.failures.push_back("a write that only quotes the start of a marker must succeed: " + json::dump(*value_at(r, "quoted")).substr(0, 200));
            if (!bool_at(r, "refusedCopy.ok", false)) result.failures.push_back("a write whose content carries a cut line must be refused: " + json::dump(*value_at(r, "refusedCopy")).substr(0, 200));
            const std::string refused = text_or_dump(r, "refusedCopy.error");
            if (!has(refused, "outputPath") || !has(refused, "full: true")) result.failures.push_back("the refusal must name outputPath and full: true: " + refused.substr(0, 300));
            if (has(json::dump(value_at(r, "refusedStat") != nullptr ? *value_at(r, "refusedStat") : json::Value()), "\"exists\":true"))
                result.failures.push_back("a refused write must leave no refused.txt behind");
            if (text_or_dump(r, "repeat.output") != "short\n") result.failures.push_back("a repeat read must return the file content: " + json::dump(*value_at(r, "repeat")).substr(0, 200));
            if (!bool_at(r, "repeatCopy.ok", true)) result.failures.push_back("a repeat read's content must write: " + json::dump(*value_at(r, "repeatCopy")).substr(0, 300));
            if (!bool_at(r, "refusedEdit.ok", false) || !has(text_or_dump(r, "refusedEdit.error"), "outputPath"))
                result.failures.push_back("an edit whose new text carries a cut line must be refused: " + json::dump(*value_at(r, "refusedEdit")).substr(0, 300));
        }
        session.stop();
    }
    std::error_code ignored;
    fs::remove_all(sandbox, ignored);
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    result.summary = "a whole read inside run_code is not cut and its write succeeds; a write or edit carrying a cut line is refused naming outputPath and full: true, and nothing reaches disk; text that only quotes the start of a marker is written; a repeat read returns the file content and writes (wall " +
                     std::to_string(wall) + " s)";
    return result;
}

}
