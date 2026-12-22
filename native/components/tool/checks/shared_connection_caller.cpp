#include "gm/tool.hpp"
#include "support.hpp"

#include <filesystem>
#include <system_error>

namespace gm::tool {

namespace {

namespace fs = std::filesystem;

json::Value host_call(Session& session, const std::string& name, json::Value args) {
    return support::envelope_of(session.rpc("tools/call", json::Object{{"name", name}, {"arguments", std::move(args)}, {"_meta", json::Object{{"claudecode/toolUseId", "toolu_check"}}}}));
}

double steps_taken(const json::Value& reply) {
    const double step = support::number_at(reply, "step");
    return step >= 0 ? step : support::number_at(reply, "steps");
}

std::string shown(const json::Value& reply) { return json::dump(reply).substr(0, 400); }

}

CheckResult check_shared_connection_caller(const std::string& binary) {
    CheckResult result;
    const fs::path sandbox = support::fresh_sandbox("shared-connection-caller");
    bool started = false;
    {
        Session session(binary, sandbox / "ws", sandbox, 300000, true);
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            started = true;
            auto expect = [&](bool condition, const std::string& what) {
                if (!condition) result.failures.push_back(what);
            };
            support::initialize_session(session, "claude-code");
            session.rpc("resources/read", json::Object{{"uri", "skill://gm/SKILL.md"}});
            const json::Value opened = host_call(session, "next_context", json::Object{});
            const std::string run = support::text_of(opened, "run");
            expect(steps_taken(opened) == 1 && !run.empty(), "the first next_context of the session did not open a run at step 1: " + shown(opened));

            const json::Value undeclared = host_call(session, "next_context", json::Object{{"full", true}});
            expect(support::flag(undeclared, "refused", true), "a next_context that names no caller moved the run on a connection shared with subagents: " + shown(undeclared));
            const std::string advice = support::text_of(undeclared, "error");
            expect(support::contains(advice, "owner: true") && support::contains(advice, "child: true") && support::contains(advice, run), "the refusal does not name both ways to call and the run: " + shown(undeclared));

            const json::Value child = host_call(session, "next_context", json::Object{{"child", true}, {"full", true}});
            expect(support::text_of(child, "role") == "child" && support::text_of(child, "run") == run, "a subagent's child: true call was not a child read of the run: " + shown(child));

            const json::Value owner = host_call(session, "next_context", json::Object{{"owner", true}, {"full", true}});
            expect(support::flag(owner, "ok", true) && steps_taken(owner) == 2, "the owner's step is not step 2 after a refused call and a child read, so one of them moved the run: " + shown(owner));

            const json::Value other_host = tool_json(session, "next_context", json::Object{{"full", true}});
            expect(support::flag(other_host, "ok", true) && steps_taken(other_host) == 3, "a call without the shared-connection metadata no longer steps the run: " + shown(other_host));

            const json::Value finished = host_call(session, "finish", json::Object{{"witness", "the owner's step was step 2"}});
            expect(support::flag(finished, "ok", true), "the owner's finish was refused: " + shown(finished));

            const json::Value child_after = host_call(session, "next_context", json::Object{{"child", true}, {"run", run}});
            const std::string successor = support::text_of(child_after, "run");
            expect(support::text_of(child_after, "role") == "child" && !successor.empty() && successor != run, "a subagent's child: true call after finish did not open a successor run: " + shown(child_after));
            const json::Value child_work = host_call(session, "run_code", json::Object{{"body", "return 7;"}});
            expect(support::number_at(child_work, "output") == 7, "a subagent's run_code was refused after the parent run finished: " + shown(child_work));
            const json::Value owner_after = host_call(session, "next_context", json::Object{{"owner", true}, {"full", true}});
            expect(support::text_of(owner_after, "run") == successor && steps_taken(owner_after) == 1, "the owner did not take the first step of the successor run the subagent opened: " + shown(owner_after));
        }
    }
    std::error_code ec;
    fs::remove_all(sandbox, ec);
    if (!started) return result;
    result.summary = "on a connection a host shares with its subagents, a next_context that names no caller is refused without a step, child: true reads, owner: true steps, and after finish child: true opens the successor run where the subagent's run_code works";
    return result;
}

}
