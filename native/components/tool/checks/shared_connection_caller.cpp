#include "gm/tool.hpp"
#include "support.hpp"

#include <filesystem>
#include <string>
#include <system_error>
#include <chrono>
#include <thread>
#include <utility>
#include <vector>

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
            const json::Value early = host_call(session, "next_context", json::Object{{"child", true}, {"task", "a task from an early subagent"}});
            expect(support::flag(early, "ok", true) && support::text_of(early, "role") == "child" && !support::text_of(early, "rules").empty() && support::contains(support::text_of(early, "notice"), "never sends finish") && !support::contains(shown(early), "a task from an early"), "a subagent's child: true call before the first step was not answered with the rules and no step: " + shown(early));
            const json::Value early_work = host_call(session, "run_code", json::Object{{"body", "return 5;"}});
            expect(support::number_at(early_work, "output") == 5 && !support::contains(shown(early_work), "before the first next_context"), "the subagent could not work before the session's first step: " + shown(early_work));
            const json::Value opened = host_call(session, "next_context", json::Object{});
            const std::string run = support::text_of(opened, "run");
            expect(steps_taken(opened) == 1 && !run.empty(), "the first next_context of the session did not open a run at step 1: " + shown(opened));

            const json::Value reread = host_call(session, "run_code", json::Object{{"body", "const r = await gm.read_file({ path: 'skill://gm/SKILL.md', fresh: true }); return String(r.output ?? '').length > 5000 && !String(r.output).includes('already loaded');"}});
            expect(support::flag(reread, "output", true), "a second read of the gm skill on a shared connection did not return its text: " + shown(reread));

            const json::Value child_task = host_call(session, "next_context", json::Object{{"child", true}, {"task", "a task from a declared subagent"}});
            expect(support::flag(child_task, "ok", true) && support::text_of(child_task, "role") == "child" && support::contains(support::text_of(child_task, "notice"), "task argument was ignored"), "a child call carrying a task was not answered as a read with the task ignored: " + shown(child_task));

            const json::Value undeclared = host_call(session, "next_context", json::Object{{"full", true}, {"task", "a task from a helper that names no caller"}});
            expect(support::flag(undeclared, "ok", true) && support::text_of(undeclared, "role") == "child" && support::text_of(undeclared, "run") == run && !support::contains(shown(undeclared), "a task from a helper"), "a next_context that names no caller was not answered as a read with the task ignored: " + shown(undeclared));
            const std::string advice = support::text_of(undeclared, "notice");
            expect(support::contains(advice, "owner: true") && support::contains(advice, "child: true") && support::contains(advice, run), "the read does not name both ways to call and the run: " + json::dump(undeclared).substr(0, 1500));

            const json::Value child = host_call(session, "next_context", json::Object{{"child", true}, {"full", true}});
            expect(support::text_of(child, "role") == "child" && support::text_of(child, "run") == run, "a subagent's child: true call was not a child read of the run: " + shown(child));

            const json::Value owner = host_call(session, "next_context", json::Object{{"owner", true}, {"full", true}});
            expect(support::flag(owner, "ok", true) && steps_taken(owner) == 2, "the owner's step is not step 2 after a read that named no caller and a child read, so one of them moved the run: " + shown(owner));

            const json::Value other_host = tool_json(session, "next_context", json::Object{{"full", true}});
            expect(support::flag(other_host, "ok", true) && steps_taken(other_host) == 3, "a call without the shared-connection metadata no longer steps the run: " + shown(other_host));

            const json::Value claims_both = host_call(session, "next_context", json::Object{{"child", true}, {"owner", true}, {"task", "a task from a subagent"}});
            expect(support::flag(claims_both, "refused", true), "a call that claims to be both owner and child replaced the run's task: " + shown(claims_both));

            for (const auto& [caller, args] : std::vector<std::pair<std::string, json::Value>>{{"no caller", json::Object{{"witness", "from a subagent"}}}, {"child: true", json::Object{{"witness", "from a subagent"}, {"child", true}}}, {"child: true and owner: true", json::Object{{"witness", "from a subagent"}, {"child", true}, {"owner", true}}}}) {
                const json::Value ended = host_call(session, "finish", args);
                expect(support::flag(ended, "refused", true) && support::contains(support::text_of(ended, "error"), "owner: true"), "a finish with " + caller + " ended the run on a shared connection, or its refusal does not name owner: true: " + shown(ended));
            }
            const json::Value still_open = host_call(session, "next_context", json::Object{{"owner", true}, {"full", true}});
            expect(support::text_of(still_open, "run") == run && steps_taken(still_open) == 4, "the refused calls ended or moved the run: " + shown(still_open));

            const std::int64_t waiting = session.send("tools/call", json::Object{{"name", "run_code"}, {"arguments", json::Object{{"body", "await new Promise((done) => setTimeout(done, 4000)); return 'kept';"}}}, {"_meta", json::Object{{"claudecode/toolUseId", "toolu_waiting"}}}});
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));
            const json::Value over_call = host_call(session, "finish", json::Object{{"witness", "sent over a running call"}, {"owner", true}});
            expect(support::flag(over_call, "refused", true) && support::contains(support::text_of(over_call, "error"), "still running"), "a finish sent while another run_code call ran was not refused: " + shown(over_call));
            const auto waited = session.await_reply(waiting, std::chrono::seconds(60));
            const json::Value kept = waited ? support::reply_envelope(*waited) : json::Value();
            expect(support::text_of(kept, "output") == "kept", "the running call lost its return value: " + shown(kept));

            const json::Value finished = host_call(session, "finish", json::Object{{"witness", "the owner's step was step 2"}, {"owner", true}});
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
    result.summary = "on a connection a host shares with its subagents, a next_context that names no caller is a read without a step, a finish over a running run_code call is refused and the call keeps its value, child: true reads, owner: true steps, a finish without owner: true or with child: true leaves the run open, and after the owner's finish child: true opens the successor run where the subagent's run_code works";
    return result;
}

}
