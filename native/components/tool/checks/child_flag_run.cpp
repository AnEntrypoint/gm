#include "gm/tool.hpp"
#include "support.hpp"

#include <filesystem>
#include <system_error>

namespace gm::tool {

namespace {

namespace fs = std::filesystem;

fs::path run_directory_of(const fs::path& sandbox) {
    std::error_code ec;
    for (fs::recursive_directory_iterator at(sandbox, ec), end; !ec && at != end; at.increment(ec)) {
        if (at->path().filename() == "owner" && at->is_regular_file(ec)) return at->path().parent_path();
    }
    return {};
}

double step_of(const json::Value& reply) {
    const double step = support::number_at(reply, "step");
    return step >= 0 ? step : support::number_at(reply, "steps");
}

std::string connection_of(const fs::path& run_dir) {
    std::string id = support::read_text(run_dir / "owner");
    while (!id.empty() && (id.back() == '\n' || id.back() == '\r' || id.back() == ' ')) id.pop_back();
    return id;
}

Session subagent_worker(const std::string& binary, const fs::path& workspace, const fs::path& sandbox, const fs::path& run_dir, const std::string& owner_id) {
    return Session(std::vector<std::string>{binary, "worker", "--workspace", workspace.string(), "--run-dir", run_dir.string(),
                                            "--supervised", "yes", "--child", "yes", "--owner", owner_id},
                   workspace, sandbox, 300000);
}

}

CheckResult check_child_flag_run(const std::string& binary) {
    CheckResult result;
    const fs::path sandbox = support::fresh_sandbox("child-flag-run");
    const fs::path workspace = sandbox / "ws";
    bool started = false;
    {
        Session owner(binary, workspace, sandbox, 300000, true);
        if (!owner.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            started = true;
            support::start_session(owner, "check-child-flag-run");
            const fs::path run_dir = run_directory_of(sandbox);
            if (run_dir.empty()) {
                result.failures.push_back("no run directory with an owner file was created under " + sandbox.string());
            } else {
                const std::string run_id = run_dir.filename().string();
                const std::string owner_id = connection_of(run_dir);
                const json::Value before = tool_json(owner, "next_context", json::Object{});
                const double step_before = step_of(before);
                Session subagent = subagent_worker(binary, workspace, sandbox, run_dir, owner_id);
                if (!subagent.started()) {
                    result.failures.push_back("the subagent gm worker did not start on run " + run_id);
                } else {
                    support::initialize_session(subagent, "check-child-flag-run-subagent");
                    subagent.rpc("resources/read", json::Object{{"uri", "skill://gm/SKILL.md"}});
                    const json::Value reply = tool_json(subagent, "next_context", json::Object{});
                    if (support::flag(reply, "ok", true) && support::text_of(reply, "run") == run_id) {
                        result.failures.push_back("a subagent sharing the owner's connection called next_context without child:true and was given a step on the parent run " + run_id + ": " + json::dump(reply).substr(0, 300));
                    }
                    const json::Value ended = tool_json(subagent, "finish", json::Object{{"witness", "from a child worker"}, {"owner", true}});
                    if (!support::flag(ended, "refused", true)) result.failures.push_back("a child worker's finish ended the parent run " + run_id + ": " + json::dump(ended).substr(0, 300));
                    const json::Value replaced = tool_json(subagent, "task_set", json::Object{{"task", "a child's task"}, {"owner", true}});
                    if (!support::flag(replaced, "refused", true)) result.failures.push_back("a child worker's task_set replaced the task of run " + run_id + ": " + json::dump(replaced).substr(0, 300));
                    const json::Value from_body = output_value(tool_json(subagent, "run_code", json::Object{{"body", "try { return await gm.task_set({ task: \"a child's task\", owner: true }); } catch (error) { return { ok: false, error: String(error) }; }"}}));
                    if (!support::flag(from_body, "ok", false)) result.failures.push_back("a child worker's gm.task_set in a run_code body replaced the task of run " + run_id + ": " + json::dump(from_body).substr(0, 300));
                    const json::Value after = tool_json(owner, "next_context", json::Object{});
                    const double step_after = step_of(after);
                    if (step_after != step_before + 1) {
                        result.failures.push_back("the owner's step moved from " + std::to_string(step_before) + " to " + std::to_string(step_after) + " across the subagent's next_context; expected one owner step (" + json::dump(after).substr(0, 300) + ")");
                    }
                }
            }
        }
    }
    std::error_code ec;
    fs::remove_all(sandbox, ec);
    if (!started) return result;
    result.summary = "a second connection with the owner's id and no child flag cannot advance the owner's run: its next_context is refused or opens another run, and the owner's step count moves by one";
    return result;
}

}
