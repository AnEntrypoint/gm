#include "gm/tool.hpp"
#include "support.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace gm::tool {
namespace {

const std::string kPointerOpen = std::string("<<<gm-") + "pointer step=";
const std::string kPointerClose = " fresh=true>>>";

std::filesystem::path make_sandbox() {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    auto root = std::filesystem::temp_directory_path() / ("gm-read-pointer-reply-" + std::to_string(stamp));
    std::filesystem::create_directories(root / "ws");
    std::ofstream(root / "ws" / "f.txt") << "v0\n";
    std::ofstream(root / "quiet.json") << R"({"mcpServers":{"playwriter":{"disabled":true}}})";
    return root;
}

std::string last_text(const json::Value& reply) {
    const json::Value* result = reply.find("result");
    const json::Value* content = result != nullptr ? result->find("content") : nullptr;
    if (content == nullptr || !content->is_array()) return json::dump(reply);
    std::string text;
    for (const json::Value& block : content->as_array()) {
        const json::Value* part = block.find("text");
        if (part != nullptr && part->is_string()) text = part->as_string();
    }
    const auto envelope = json::parse(text);
    const json::Value* output = envelope ? envelope->find("output") : nullptr;
    return output != nullptr && output->is_string() ? output->as_string() : text;
}

bool is_pointer(const std::string& text) {
    if (text.size() <= kPointerOpen.size() + kPointerClose.size()) return false;
    if (text.rfind(kPointerOpen, 0) != 0) return false;
    if (text.compare(text.size() - kPointerClose.size(), kPointerClose.size(), kPointerClose) != 0) return false;
    const std::string step = text.substr(kPointerOpen.size(), text.size() - kPointerOpen.size() - kPointerClose.size());
    return step.find_first_not_of("0123456789") == std::string::npos;
}

}

CheckResult check_read_pointer_reply(const std::string& binary) {
    CheckResult result;
    const auto started = std::chrono::steady_clock::now();
    const auto sandbox = make_sandbox();
    const auto workspace = sandbox / "ws";
    auto expect = [&](bool condition, const std::string& text) {
        if (!condition) result.failures.push_back(text);
    };
    {
        Session session(binary, workspace, sandbox);
        expect(session.started(), "gm serve did not start from " + binary);
        if (session.started()) {
            initialize_session(session, "gm-tool");
            session.rpc("resources/read", json::Object{{"uri", "skill://gm/SKILL.md"}});
            session.rpc("tools/call", json::Object{{"name", "next_context"}, {"arguments", json::Object{}}});
            auto run = [&](const std::string& body) {
                return session.rpc("tools/call", json::Object{{"name", "run_code"}, {"arguments", json::Object{{"body", body}}}});
            };

            const std::string first = last_text(run("return (await gm.read_file({ path: 'f.txt' })).output;"));
            expect(first == "v0\n", "the first read's reply must show its content: " + first.substr(0, 200));

            const std::string repeat = last_text(run("const r = await gm.read_file({ path: 'f.txt' }); await gm.write_file({ path: 'copy.txt', content: r.output }); return r.output;"));
            expect(support::read_text(workspace / "copy.txt") == "v0\n", "a body's repeat read must give the body the content, and the write must hold it");
            expect(is_pointer(repeat), "a repeat read's reply must show a pointer to step N, got: " + repeat.substr(0, 200));

            const std::string object = last_text(run("return await gm.read_file({ path: 'f.txt' });"));
            expect(object.find(kPointerOpen) != std::string::npos && object.find("v0") == std::string::npos, "a repeat read returned as an object must carry the pointer in its output: " + object.substr(0, 300));

            const std::string fresh = last_text(run("return (await gm.read_file({ path: 'f.txt', fresh: true })).output;"));
            expect(fresh == "v0\n", "a fresh read's reply must carry the content: " + fresh.substr(0, 200));

            run("await gm.edit_file({ path: 'f.txt', old: 'v0', new: 'v1' }); return 'edited';");
            const std::string edited = last_text(run("return (await gm.read_file({ path: 'f.txt' })).output;"));
            expect(edited == "v1\n", "a read after an edit must show the new content: " + edited.substr(0, 200));

            const std::string again = last_text(run("return (await gm.read_file({ path: 'f.txt' })).output;"));
            expect(is_pointer(again), "an unchanged repeat read after the edit must show a pointer, got: " + again.substr(0, 200));

            const std::string refused = last_text(run("const w = await gm.write_file({ path: 'pointer.txt', content: '" + kPointerOpen + "1" + kPointerClose + "' }); return JSON.stringify(w);"));
            expect(refused.find("repeat-read pointer") != std::string::npos && !std::filesystem::exists(workspace / "pointer.txt"), "a write of pointer text must be refused and write nothing: " + refused.substr(0, 300));
        }
        session.stop();
    }
    std::error_code ignored;
    std::filesystem::remove_all(sandbox, ignored);
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    result.summary = "a run_code reply shows a pointer for content an earlier reply on the connection already showed; a body's repeat read still gets and writes the content; fresh: true and an edit return content; a write of pointer text is refused (wall " +
                     std::to_string(wall).substr(0, 4) + " s)";
    return result;
}

}
