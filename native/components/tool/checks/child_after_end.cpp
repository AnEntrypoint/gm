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

Session child_worker(const std::string& binary, const fs::path& workspace, const fs::path& sandbox, const fs::path& run_dir, const std::string& owner_id) {
    return Session(std::vector<std::string>{binary, "worker", "--workspace", workspace.string(), "--run-dir", run_dir.string(),
                                            "--supervised", "yes", "--child", "yes", "--owner", owner_id},
                   workspace, sandbox, 300000);
}

std::string attach_child(Session& child, const std::string& run_id) {
    if (!child.started()) return "the child gm worker did not start on run " + run_id;
    support::initialize_session(child, "check-child-after-end");
    child.rpc("resources/read", json::Object{{"uri", "skill://gm/SKILL.md"}});
    const json::Value opened = tool_json(child, "next_context", json::Object{{"child", true}, {"run", run_id}});
    if (support::flag(opened, "ok", true) && support::text_of(opened, "role") == "child") return "";
    return "the child next_context did not open a child read on run " + run_id + ": " + json::dump(opened).substr(0, 300);
}

std::string child_run_failure(Session& child) {
    const json::Value reply = tool_json(child, "run_code", json::Object{{"body", "return 1;"}});
    if (support::flag(reply, "ok", true) && !support::flag(reply, "refused", true)) return "";
    return "the child's run_code was refused: " + json::dump(reply).substr(0, 400);
}

}

CheckResult check_child_after_end(const std::string& binary) {
    CheckResult result;
    const fs::path sandbox = support::fresh_sandbox("child-after-end");
    const fs::path workspace = sandbox / "ws";
    bool started = false;
    {
        Session owner(binary, workspace, sandbox, 300000, true);
        if (!owner.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            started = true;
            support::start_session(owner, "check-child-after-end");
            const fs::path run_dir = run_directory_of(sandbox);
            if (run_dir.empty()) {
                result.failures.push_back("no run directory with an owner file was created under " + sandbox.string());
            } else {
                const std::string run_id = run_dir.filename().string();
                const std::string owner_id = connection_of(run_dir);
                const json::Value owner_step = tool_json(owner, "run_code", json::Object{{"body", "return 1;"}});
                if (support::flag(owner_step, "refused", true)) {
                    result.failures.push_back("precondition: the owner's run_code was refused: " + json::dump(owner_step).substr(0, 300));
                }
                Session child = child_worker(binary, workspace, sandbox, run_dir, owner_id);
                if (const std::string error = attach_child(child, run_id); !error.empty()) {
                    result.failures.push_back(error);
                } else {
                    const json::Value finished = tool_json(owner, "finish", json::Object{{"witness", "owner run_code returned 1 on run " + run_id}});
                    if (!support::flag(finished, "ok", true)) {
                        result.failures.push_back("the owner's finish was refused, so the run never ended: " + json::dump(finished).substr(0, 300));
                    } else {
                        if (const std::string error = child_run_failure(child); !error.empty()) {
                            result.failures.push_back("attached before the owner finished, after the finish: " + error);
                        }
                        Session late = child_worker(binary, workspace, sandbox, run_dir, owner_id);
                        if (const std::string error = attach_child(late, run_id); !error.empty()) {
                            result.failures.push_back("attached after the owner finished: " + error);
                        } else if (const std::string error = child_run_failure(late); !error.empty()) {
                            result.failures.push_back("attached after the owner finished: " + error);
                        }
                    }
                }
            }
        }
    }
    std::error_code ec;
    fs::remove_all(sandbox, ec);
    if (!started) return result;
    result.summary = "a child that opened the run before the owner finished, and a child that opens it after, both run run_code with no refusal once the owner has finished";
    return result;
}

}
