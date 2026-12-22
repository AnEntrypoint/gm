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

std::string connection_of(const fs::path& run_dir) {
    std::string id = support::read_text(run_dir / "owner");
    while (!id.empty() && (id.back() == '\n' || id.back() == '\r' || id.back() == ' ')) id.pop_back();
    return id;
}

}

CheckResult check_child_restart(const std::string& binary) {
    CheckResult result;
    const fs::path sandbox = support::fresh_sandbox("child-restart");
    const fs::path workspace = sandbox / "ws";
    fs::path run_dir;
    std::string run_id;
    std::string owner_id;
    bool started = false;
    {
        Session owner(binary, workspace, sandbox, 300000, true);
        if (!owner.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            started = true;
            support::start_session(owner, "check-child-restart");
            run_dir = run_directory_of(sandbox);
            if (run_dir.empty()) {
                result.failures.push_back("no run directory with an owner file was created under " + sandbox.string());
            } else {
                run_id = run_dir.filename().string();
                owner_id = connection_of(run_dir);
                const json::Value owner_step = tool_json(owner, "run_code", json::Object{{"body", "return 1;"}});
                if (support::flag(owner_step, "refused", true)) {
                    result.failures.push_back("precondition: the owner's run_code was refused: " + json::dump(owner_step).substr(0, 300));
                }
                const json::Value finished = tool_json(owner, "finish", json::Object{{"witness", "owner run_code returned 1 on run " + run_id}});
                if (!support::flag(finished, "ok", true)) {
                    result.failures.push_back("the owner's finish was refused, so the run never ended: " + json::dump(finished).substr(0, 300));
                }
            }
        }
    }
    if (started && !run_dir.empty() && result.failures.empty()) {
        Session restarted(std::vector<std::string>{binary, "worker", "--workspace", workspace.string(), "--run-dir", run_dir.string(),
                                                   "--supervised", "yes", "--owner", owner_id},
                          workspace, sandbox, 300000);
        if (!restarted.started()) {
            result.failures.push_back("the restarted owner worker did not start on run " + run_id);
        } else {
            support::initialize_session(restarted, "check-child-restart");
            restarted.rpc("resources/read", json::Object{{"uri", "skill://gm/SKILL.md"}});
            const json::Value reply = tool_json(restarted, "next_context", json::Object{{"child", true}, {"run", run_id}});
            const bool refused = support::flag(reply, "refused", true) || support::flag(reply, "ok", false);
            const std::string text = json::dump(reply);
            if (!refused) {
                result.failures.push_back("an owner restarted after the run finished took child access with next_context({child: true}) on run " + run_id + " without a child flag: " + text.substr(0, 300));
            } else if (!support::contains(text, "restart")) {
                result.failures.push_back("the refusal of a restarted owner's child next_context does not name the owner restart: " + text.substr(0, 300));
            }
        }
    }
    std::error_code ec;
    fs::remove_all(sandbox, ec);
    if (!started) return result;
    result.summary = "an owner worker restarted with the same owner id after its run finished is refused child access, and the refusal names the owner restart";
    return result;
}

}
