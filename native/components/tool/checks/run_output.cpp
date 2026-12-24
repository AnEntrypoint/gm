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
        session.stop();
    }
    std::error_code ec;
    fs::remove_all(scratch, ec);
    result.summary = "a returned string, number, boolean or object is the output field of the one text block of the reply";
    return result;
}

}
