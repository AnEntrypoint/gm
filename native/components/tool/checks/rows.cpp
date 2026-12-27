#include "gm/tool.hpp"
#include "support.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace gm::tool {
namespace {

const std::string kBody = R"js(
const add = await gm.prd_add({ title: 'first item', body: 'b' });
const id = add.output;
const steps = { add: add.ok, id };
steps.list = (await gm.prd_list({})).output;
steps.park = (await gm.prd_park({ id, reason: 'waiting' })).output;
steps.parked = (await gm.prd_list({ status: 'parked' })).output;
steps.defaultWhileParked = (await gm.prd_list({})).output;
steps.reopen = (await gm.prd_reopen({ id })).output;
steps.receipt = (await gm.prd_receipt({ id, witness: 'w1' })).output;
steps.receipts = (await gm.prd_list({ status: 'all' })).output;
steps.refute = (await gm.prd_refute({ id, reason: 'no longer true' })).output;
steps.refuted = (await gm.prd_list({ status: 'refuted' })).output;
steps.reopenRefuted = (await gm.prd_reopen({ id, from: 'refuted', reason: 'again' })).output;
steps.questionAdd = (await gm.unknown_add({ title: 'why' })).output;
steps.questions = (await gm.unknown_list({})).output;
const gone = await gm.prd_add({ title: 'drop me' });
steps.delete = (await gm.prd_delete({ id: gone.output })).output;
steps.resolve = (await gm.prd_resolve({ id, witness: 'checked   by  hand', push: false })).output;
steps.afterResolve = (await gm.prd_list({ status: 'resolved' })).output;
steps.legacyOpen = (await gm.prd_list({ status: 'open' })).output;
steps.legacyPending = (await gm.prd_list({ status: 'pending' })).output;
steps.legacyAll = (await gm.prd_list({ status: 'all' })).output;
steps.unknownOpen = (await gm.unknown_list({ status: 'open' })).output;
steps.badStatus = (await gm.prd_list({ status: 'bogus' })).error;
steps.noTitle = (await gm.prd_add({})).error;
const probe = await gm.prd_add({ title: 'receipt probe' });
const probeId = String(probe.output);
const probeReceipt = await gm.prd_receipt({ id: probeId, witness: 'delivered sha', commit: 'abcdef0' });
const probeFile = String((await gm.read_file({ path: 'work/rows/' + probeId + '.yml' })).output);
const probeList = String((await gm.prd_list({ status: 'all' })).output);
const probeClose = await gm.stat_file({ path: 'closes/' + probeId + '.txt' });
steps.receiptRow = { ok: probeReceipt.ok === true, receipts: probeFile.includes('receipts'), witness: probeFile.includes('delivered sha'), commit: probeFile.includes('abcdef0'), count: probeList.includes('[receipts:1]'), noClose: probeClose.ok === false };
const kept = await gm.prd_add({ title: 'refute probe', body: 'status: refuted\nverdict: needs-design\nnotes: keep me' });
const keptId = String(kept.output);
const keptRefuted = await gm.prd_refute({ id: keptId, reason: 'needs design', verdict: 'needs-design', notes: 'preserve this note', witness: 'receipt' });
const keptRefutedList = String((await gm.prd_list({ status: 'refuted' })).output);
const keptReopened = await gm.prd_reopen({ id: keptId, from: 'refuted', reason: 'design ready' });
const keptOpenList = String((await gm.prd_list({ status: 'open' })).output);
const keptFile = String((await gm.read_file({ path: 'work/rows/' + keptId + '.yml' })).output);
steps.reopenedRow = { refuted: keptRefuted.ok === true, listedRefuted: keptRefutedList.includes(keptId), reopened: keptReopened.ok === true, listedOpen: keptOpenList.includes(keptId), status: keptFile.includes('status: "open"'), notes: keptFile.includes('preserve this note'), verdict: keptFile.includes('needs-design'), witness: keptFile.includes('receipt') };
return JSON.stringify(steps);
)js";

std::filesystem::path make_workspace() {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    auto root = std::filesystem::temp_directory_path() / ("gm-rows-" + std::to_string(stamp));
    std::filesystem::create_directories(root / "ws");
    return root;
}

}

CheckResult check_rows(const std::string& binary) {
    CheckResult result;
    const auto sandbox = make_workspace();
    const auto workspace = sandbox / "ws";
    std::ofstream(workspace / ".keep") << "";
    std::filesystem::create_directories(workspace / ".gm" / "prd");
    std::ofstream(workspace / ".gm" / "prd" / "legacy-no-kind.yml") << "id: legacy-no-kind\nstatus: pending\nsubject: Drain the legacy PRD rows\n";
    proc::run({"git", "init", "-q"}, workspace);
    proc::run({"git", "config", "user.name", "lanmower"}, workspace);
    proc::run({"git", "config", "user.email", "lanmower@users.noreply.github.com"}, workspace);
    proc::run({"git", "-c", "user.name=lanmower", "-c", "user.email=lanmower@users.noreply.github.com", "commit", "-q", "--allow-empty", "-m", "seed"}, workspace);
    std::string text;
    {
        Session session(binary, workspace, sandbox);
        if (!session.started()) result.failures.push_back("gm serve did not start from " + binary);
        if (session.started()) {
            initialize_session(session, "gm-tool");
            session.rpc("resources/read", json::Object{{"uri", "skill://gm/SKILL.md"}});
            session.rpc("tools/call", json::Object{{"name", "next_context"}, {"arguments", json::Object{}}});
            text = session.body(kBody);
        }
        session.stop();
    }
    const auto parked_sandbox = make_workspace();
    {
        Session session(binary, parked_sandbox / "ws", parked_sandbox);
        if (session.started()) {
            initialize_session(session, "gm-tool");
            session.rpc("resources/read", json::Object{{"uri", "skill://gm/SKILL.md"}});
            session.rpc("tools/call", json::Object{{"name", "next_context"}, {"arguments", json::Object{}}});
            const std::string id = session.body("const added = await gm.prd_add({ title: 'later mesh work', body: 'deliberately later' }); return added.output;");
            const std::string open_reply = tool_text(session, "finish", json::Object{{"witness", "observed"}});
            if (!contains(open_reply, "gm.prd_park")) result.failures.push_back("finish over an open row does not name gm.prd_park: " + open_reply.substr(0, 300));
            session.body("await gm.prd_park({ id: '" + id + "', reason: 'needs new meshes' }); return 1;");
            const std::string bare_reply = tool_text(session, "finish", json::Object{{"witness", "observed"}});
            if (!contains(bare_reply, "in the witness or a gap")) result.failures.push_back("finish did not ask for the parked row to be surfaced: " + bare_reply.substr(0, 300));
            const std::string listed_reply = tool_text(session, "finish", json::Object{{"witness", "observed"}, {"gaps", json::Array{json::Value(id + " left for later: needs new meshes")}}});
            if (!contains(listed_reply, "\"finished\":true")) result.failures.push_back("a parked row listed in a gap did not let the run finish: " + listed_reply.substr(0, 300));
        } else {
            result.failures.push_back("gm serve did not start for the parked-row case");
        }
        session.stop();
    }
    std::error_code parked_cleanup;
    std::filesystem::remove_all(parked_sandbox, parked_cleanup);
    auto expect = [&](bool condition, const std::string& what) {
        if (!condition) result.failures.push_back(what + ": " + text.substr(0, 400));
    };
    expect(contains(text, "\"add\":true"), "prd_add did not return ok");
    expect(contains(text, "\"list\":\"") && contains(text, " open first item"), "prd_list did not show the new open row");
    expect(contains(text, "parked: waiting"), "prd_park did not park with its reason");
    expect(contains(text, "parked first item (parked: waiting)"), "prd_list parked did not show the parked row");
    expect(contains(text, "\"defaultWhileParked\":\"legacy-no-kind pending \""), "prd_list with no status did not show only the open legacy row while the work item is parked");
    expect(contains(text, "reopened from parked"), "prd_reopen did not move the parked row back to open");
    expect(contains(text, "receipt 1 bound"), "prd_receipt did not bind the first receipt");
    expect(contains(text, "[receipts:1]"), "prd_list did not show the receipt count");
    expect(contains(text, "refuted: no longer true"), "prd_refute did not refute the open row");
    expect(contains(text, "reopened from refuted"), "prd_reopen from refuted did not reopen the refuted row");
    expect(contains(text, "why"), "unknown_add or unknown_list did not show the open question");
    expect(contains(text, " deleted"), "prd_delete did not delete the unresolved row");
    expect(contains(text, "resolved by witness checked by hand at commit"), "prd_resolve did not close the row with the cleaned witness");
    expect(contains(text, "\"legacyOpen\":\"legacy-no-kind"), "prd_list open did not list a legacy row with no kind");
    expect(contains(text, "\"legacyPending\":\"legacy-no-kind"), "prd_list pending did not list a legacy row with status pending");
    expect(contains(text, "\"legacyAll\":\"legacy-no-kind"), "prd_list all did not list a legacy row");
    expect(contains(text, "\"unknownOpen\":\"") && !contains(text, "\"unknownOpen\":\"legacy-no-kind"), "unknown_list open claimed a legacy work item");
    expect(contains(text, "\"badStatus\":\"") && contains(text, "status must be one of"), "prd_list accepted an unknown status");
    expect(contains(text, "\"noTitle\":\"title must be a non-empty string\""), "prd_add accepted a missing title");
    expect(contains(text, "\"receiptRow\":{\"ok\":true,\"receipts\":true,\"witness\":true,\"commit\":true,\"count\":true,\"noClose\":true}"), "a receipt did not keep the row open with its witness, its commit and one receipt, or it wrote a close record");
    expect(contains(text, "\"reopenedRow\":{\"refuted\":true,\"listedRefuted\":true,\"reopened\":true,\"listedOpen\":true,\"status\":true,\"notes\":true,\"verdict\":true,\"witness\":true}"), "a refuted row did not reopen with its status open and its notes, verdict and witness kept");
    expect(std::filesystem::exists(workspace / "closes"), "prd_resolve wrote no closes record");
    std::error_code ignored;
    result.summary = "add, list, park, reopen, receipt, refute, delete, resolve and the question verbs answer as the leaf did, a receipt keeps the row open with its witness and commit and no close record, and a refuted row reopens with its status, notes, verdict and witness kept";
    std::filesystem::remove_all(sandbox, ignored);
    return result;
}

CheckResult check_row_peer(const std::string& binary) {
    CheckResult result;
    const auto started = std::chrono::steady_clock::now();
    const auto sandbox = make_workspace();
    const auto workspace = sandbox / "ws";
    std::filesystem::create_directories(workspace);
    const auto argv_for = [&](const char* run) {
        return std::vector<std::string>{binary, "serve", "--workspace", workspace.string(), "--run-dir", (workspace / "runs" / run).string()};
    };
    const auto open_session = [](Session& session) {
        initialize_session(session, "gm-tool");
        session.rpc("resources/read", json::Object{{"uri", "skill://gm/SKILL.md"}});
    };
    {
        Session author(argv_for("author"), workspace, sandbox, 180000);
        Session peer(argv_for("peer"), workspace, sandbox, 180000);
        if (!author.started() || !peer.started()) {
            result.failures.push_back("the two serves did not both start from " + binary);
        } else {
            open_session(author);
            open_session(peer);
            const json::Value opened = tool_json(author, "next_context", json::Object{});
            const json::Value peer_opened = tool_json(peer, "next_context", json::Object{});
            if (text_at(opened, "run").empty() || text_at(peer_opened, "run").empty()) {
                result.failures.push_back("a serve did not open its run: " + json::dump(opened).substr(0, 160) + " / " + json::dump(peer_opened).substr(0, 160));
            } else {
                const json::Value added = output_value(tool_json(author, "run_code", json::Object{{"format", "esm"}, {"timeoutMs", 60000}, {"body", "return await gm.prd_add({ title: 'peer row' });"}}));
                const std::string id = text_at(added, "output");
                const json::Value heard = tool_json(peer, "next_context", json::Object{{"waitMs", 5000}});
                const json::Value* pending = value_at(heard, "pending");
                bool seen = false;
                if (pending != nullptr && pending->is_array()) {
                    for (const json::Value& record : pending->as_array()) {
                        seen = seen || (text_at(record, "kind") == "row-added" && !id.empty() && text_at(record, "row") == id);
                    }
                }
                if (id.empty()) result.failures.push_back("the author's prd_add returned no row id: " + json::dump(added).substr(0, 200));
                if (!seen) result.failures.push_back("the peer's next_context did not report row " + id + " added by the other serve: " + json::dump(heard).substr(0, 300));
            }
        }
        author.stop();
        peer.stop();
    }
    std::error_code ignored;
    std::filesystem::remove_all(sandbox, ignored);
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    result.summary = "a row added by one serve on a workspace is reported by the next_context of a second serve with its own run dir (wall " + std::to_string(wall) + " s)";
    return result;
}

CheckResult check_row_peer_unbound(const std::string& binary) {
    CheckResult result;
    const auto started = std::chrono::steady_clock::now();
    const auto sandbox = make_workspace();
    const auto workspace = sandbox / "ws";
    std::filesystem::create_directories(workspace);
    const auto argv_for = [&](const char* run) {
        return std::vector<std::string>{binary, "serve", "--workspace", workspace.string(), "--run-dir", (workspace / "runs" / run).string()};
    };
    const auto open_session = [](Session& session) {
        initialize_session(session, "gm-tool");
        session.rpc("resources/read", json::Object{{"uri", "skill://gm/SKILL.md"}});
    };
    {
        Session author(argv_for("author"), workspace, sandbox, 180000);
        Session peer(argv_for("peer"), workspace, sandbox, 180000);
        if (!author.started() || !peer.started()) {
            result.failures.push_back("the two serves did not both start from " + binary);
        } else {
            open_session(author);
            open_session(peer);
            const json::Value opened = tool_json(author, "next_context", json::Object{});
            if (text_at(opened, "run").empty()) {
                result.failures.push_back("the author serve did not open its run: " + json::dump(opened).substr(0, 160));
            } else {
                const json::Value added = output_value(tool_json(author, "run_code", json::Object{{"format", "esm"}, {"timeoutMs", 60000}, {"body", "return await gm.prd_add({ title: 'unbound peer row' });"}}));
                const std::string id = text_at(added, "output");
                const json::Value heard = tool_json(peer, "next_context", json::Object{{"waitMs", 5000}});
                const json::Value* pending = value_at(heard, "pending");
                bool seen = false;
                if (pending != nullptr && pending->is_array()) {
                    for (const json::Value& record : pending->as_array()) {
                        seen = seen || (text_at(record, "kind") == "row-added" && !id.empty() && text_at(record, "row") == id);
                    }
                }
                if (id.empty()) result.failures.push_back("the author's prd_add returned no row id: " + json::dump(added).substr(0, 200));
                if (!seen) result.failures.push_back("a peer that had not yet called next_context did not report row " + id + " added by the other serve: " + json::dump(heard).substr(0, 300));
            }
        }
        author.stop();
        peer.stop();
    }
    std::error_code ignored;
    std::filesystem::remove_all(sandbox, ignored);
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    result.summary = "a row added while a second serve had not yet bound its run is reported by that serve's first next_context (wall " + std::to_string(wall) + " s)";
    return result;
}

}
