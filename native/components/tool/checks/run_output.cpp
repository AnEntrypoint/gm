#include "gm/tool.hpp"
#include "support.hpp"

#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace gm::tool {
using namespace support;

namespace {

namespace fs = std::filesystem;

}

CheckResult check_run_output(const std::string& binary) {
    CheckResult result;
    const fs::path scratch = fresh_sandbox("run-output");
    const fs::path workspace = scratch / "ws";
    const std::vector<std::pair<std::string, std::string>> cases{
        {"return 'none';", "\"none\""},
        {"return 'two\\nlines';", "\"two\\nlines\""},
        {"return '{\"a\":1}';", "\"{\\\"a\\\":1}\""},
        {"return 7;", "7"},
        {"return false;", "false"},
        {"return null;", "null"},
        {"return { a: ['b'] };", "{\"a\":[\"b\"]}"},
    };
    {
        Session session(binary, workspace, scratch);
        connect(session);
        for (const auto& [body, expected] : cases) {
            const json::Value reply = session.rpc("tools/call", json::Object{{"name", "run_code"}, {"arguments", json::Object{{"format", "esm"}, {"body", body}}}});
            const json::Value* content = value_at(reply, "result.content");
            if (content == nullptr || !content->is_array() || content->as_array().size() != 1) {
                result.failures.push_back(body + " did not answer in one text block: " + json::dump(reply).substr(0, 500));
                continue;
            }
            const auto envelope = json::parse(text_at(content->as_array().front(), "text"));
            const json::Value* output = envelope ? envelope->find("output") : nullptr;
            const std::string got = output == nullptr ? "no output" : json::dump(*output);
            if (got != expected) result.failures.push_back(body + " expected output " + expected + ", got " + got);
        }
        const std::string full = "const r = await gm.run_shell({ command: 'seq 1 20000', full: true }); ";
        const auto reply_of = [&session](const std::string& body) {
            return envelope_of(session.rpc("tools/call", json::Object{{"name", "run_code"}, {"arguments", json::Object{{"format", "esm"}, {"body", body}}}}));
        };
        const json::Value inside = reply_of(full + "const keys = Object.keys(r); const copy = await gm.read_file({ path: r.outputPath, full: true }); return { first: keys.indexOf('outputPath') < keys.indexOf('output'), same: copy.output === r.output, chars: r.output.length, path: r.outputPath };");
        const std::string path = text_at(inside, "output.path");
        const std::string seen = json::dump(inside).substr(0, 500);
        if (!flag(inside, "output.first", true) || !flag(inside, "output.same", true) || !number_is(inside, "output.chars", 108894))
            result.failures.push_back("a full run_shell past 20000 characters did not name an equal raw copy ahead of output: " + seen);
        const json::Value whole = reply_of(full + "return r;");
        if (path.empty() || !contains(text_at(whole, "output"), path))
            result.failures.push_back("the cut reply of a returned run_shell result does not name the raw copy " + path);
        const json::Value text = reply_of(full + "return r.output;");
        const std::string copy = text_at(text, "outputPath");
        if (copy.empty() || read_text(copy).size() != 108894)
            result.failures.push_back("the cut reply of a returned string does not name a file that holds the whole text: " + json::dump(text).substr(0, 300));
        session.stop();
    }
    std::error_code ec;
    fs::remove_all(scratch, ec);
    result.summary = "a returned string, number, boolean or object is the output field of the one text block of the reply; a long full run_shell output is whole in a body and has a raw copy that the cut reply names";
    return result;
}

}
