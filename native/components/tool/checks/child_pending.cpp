#include "gm/tool.hpp"
#include "support.hpp"

#include <filesystem>
#include <fstream>
#include <system_error>

namespace gm::tool {

namespace {

namespace fs = std::filesystem;

constexpr const char* kAbandonedCopy = "pending.1700000000000-deadbeef-2147483646.reading";
constexpr const char* kAbandonedRecord = "{\"id\":1,\"kind\":\"job\",\"job\":\"abandoned\",\"state\":\"exited\",\"exitCode\":0}\n";
constexpr const char* kQueuedRecord = "{\"id\":2,\"kind\":\"job\",\"job\":\"queued\",\"state\":\"exited\",\"exitCode\":0}\n";

std::string connection_of(const fs::path& run_dir) {
    std::string id = support::read_text(run_dir / "owner");
    while (!id.empty() && (id.back() == '\n' || id.back() == '\r' || id.back() == ' ')) id.pop_back();
    return id;
}

Session child_worker(const std::string& binary, const fs::path& workspace, const fs::path& sandbox, const fs::path& run_dir, const std::string& owner_id) {
    return Session(std::vector<std::string>{binary, "worker", "--workspace", workspace.string(), "--run-dir", run_dir.string(),
                                            "--supervised", "yes", "--child", "yes", "--owner", owner_id},
                   workspace, sandbox, 300000);
}

fs::path run_directory_of(const fs::path& sandbox) {
    std::error_code ec;
    for (fs::recursive_directory_iterator at(sandbox, ec), end; !ec && at != end; at.increment(ec)) {
        if (at->path().filename() == "owner" && at->is_regular_file(ec)) return at->path().parent_path();
    }
    return {};
}

void plant(const fs::path& file, const char* text) {
    std::ofstream(file, std::ios::binary) << text;
}

}

CheckResult check_child_pending(const std::string& binary) {
    CheckResult result;
    const fs::path sandbox = support::fresh_sandbox("child-pending");
    bool started = false;
    {
        Session session(binary, sandbox / "ws", sandbox, 300000, true);
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            started = true;
            support::start_session(session, "check-child-pending");
            const fs::path run_dir = run_directory_of(sandbox);
            if (run_dir.empty()) {
                result.failures.push_back("no run directory with an owner file was created under " + sandbox.string());
            } else {
                plant(run_dir / kAbandonedCopy, kAbandonedRecord);
                plant(run_dir / "pending.jsonl", kQueuedRecord);
                const json::Value owner_before = tool_json(session, "run_code", json::Object{{"body", "return 1;"}});
                if (!support::flag(owner_before, "pendingEvents", true)) {
                    result.failures.push_back("precondition: the owner's run_code reply does not carry pendingEvents while a queued record and an abandoned copy wait");
                }
                Session child = child_worker(binary, sandbox / "ws", sandbox, run_dir, connection_of(run_dir));
                if (!child.started()) {
                    result.failures.push_back("the child gm worker did not start on run " + run_dir.filename().string());
                } else {
                    support::initialize_session(child, "check-child-pending-child");
                    child.rpc("resources/read", json::Object{{"uri", "skill://gm/SKILL.md"}});
                    const json::Value child_open = tool_json(child, "next_context", json::Object{{"child", true}});
                    if (!support::flag(child_open, "ok", true) || support::text_of(child_open, "role") != "child") {
                        result.failures.push_back("the child next_context did not open a child read: " + json::dump(child_open).substr(0, 300));
                    }
                    const json::Value child_run = tool_json(child, "run_code", json::Object{{"body", "return 2;"}});
                    if (support::flag(child_run, "pendingEvents", true)) {
                        result.failures.push_back("after the child's next_context, a child run_code reply still carries pendingEvents: true (the child cannot clear the queued record or the abandoned copy)");
                    }
                }
                tool_json(session, "next_context", json::Object{});
                const json::Value owner_after = tool_json(session, "run_code", json::Object{{"body", "return 3;"}});
                if (support::flag(owner_after, "pendingEvents", true)) {
                    result.failures.push_back("after one owner next_context drained the queue, a later run_code reply still carries pendingEvents: true");
                }
            }
        }
    }
    std::error_code ec;
    fs::remove_all(sandbox, ec);
    if (!started) return result;
    result.summary = "a child next_context clears the queued record and an abandoned copy so the child's next run_code reply has no pendingEvents, and one owner next_context drains the queue so the owner's later reply has none";
    return result;
}

}
