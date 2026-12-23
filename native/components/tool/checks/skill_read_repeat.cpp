#include "gm/tool.hpp"
#include "support.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace gm::tool {
using namespace support;
namespace {

namespace fs = std::filesystem;

constexpr const char* kSkill = "skill://gm/SKILL.md";
constexpr const char* kAlready = "already loaded in this connection";
constexpr std::size_t kShortReply = 1000;

std::string text_of_read(const json::Value& reply) {
    const json::Value* contents = value_at(reply, "result.contents");
    if (contents == nullptr || !contents->is_array() || contents->as_array().empty()) return std::string();
    const json::Value* text = contents->as_array().front().find("text");
    return text != nullptr && text->is_string() ? text->as_string() : std::string();
}

std::string read_skill(Session& session) {
    return text_of_read(session.rpc("resources/read", json::Object{{"uri", kSkill}}));
}

}

CheckResult check_skill_read_repeat(const std::string& binary) {
    CheckResult result;
    const auto started = std::chrono::steady_clock::now();
    const auto stamp = started.time_since_epoch().count();
    const fs::path scratch = fs::temp_directory_path() / ("gm-skill-read-repeat-" + std::to_string(stamp));
    const fs::path workspace = scratch / "ws";
    fs::create_directories(workspace);
    std::ofstream(scratch / "quiet-mcp.json") << R"({"mcpServers":{"playwriter":{"disabled":true}}})";
    const std::string disk = read_text(fs::path(binary).parent_path() / "skills" / "gm" / "SKILL.md");
    const std::string size_text = std::to_string(disk.size()) + " bytes";
    {
        Session session(binary, workspace, scratch, 180000, true, {"--mcp-config", (scratch / "quiet-mcp.json").string()});
        if (!session.started()) {
            result.failures.push_back("the worker did not start from " + binary);
        } else {
            initialize_session(session, "skill-read-repeat-check");
            const std::string first = read_skill(session);
            if (first != disk) result.failures.push_back("the first resources/read is not the full skill: " + std::to_string(first.size()) + " bytes, disk " + std::to_string(disk.size()));
            const std::string repeat = read_skill(session);
            if (repeat.size() > kShortReply || repeat.find(kAlready) == std::string::npos || repeat.find(size_text) == std::string::npos || repeat.find((fs::path("skills") / "gm" / "SKILL.md").string()) == std::string::npos)
                result.failures.push_back("a repeat resources/read on the same connection is not the short reply: " + repeat.substr(0, 200));
            const json::Value inband = tool_json(session, "run_code", json::Object{{"body", "const r = await gm.read_file({ path: 'skill://gm/SKILL.md', fresh: true }); return String(r.output ?? r.error ?? '');"}});
            const json::Value* inband_text = value_at(inband, "output");
            if (inband_text == nullptr || !inband_text->is_string() || inband_text->as_string().find(kAlready) == std::string::npos)
                result.failures.push_back("an in-band repeat read of the gm skill is not the short reply: " + json::dump(inband).substr(0, 200));
            const json::Value signal = tool_json(session, "task_set", json::Object{{"task", "skill read repeat check"}});
            if (value_at(signal, "rulesNotice") == nullptr)
                result.failures.push_back("task_set before the first next_context raised no rulesNotice, so the rules case did not run: " + json::dump(signal).substr(0, 200));
            if (read_skill(session) != disk) result.failures.push_back("a resources/read after a rulesNotice is not the full skill");
            if (read_skill(session).size() > kShortReply) result.failures.push_back("a resources/read with no signal after a full read is not short");
            tool_json(session, "next_context", json::Object{{"full", true}});
            if (read_skill(session) != disk) result.failures.push_back("a resources/read after next_context full: true is not the full skill");
        }
        session.stop();
    }
    std::error_code ignored;
    fs::remove_all(scratch, ignored);
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    result.summary = "a repeat resources/read of the gm skill on one connection, and an in-band repeat read, return the short already-loaded reply; a read after a rulesNotice or after next_context full: true returns the full text (wall " + std::to_string(wall) + " s)";
    return result;
}

}
