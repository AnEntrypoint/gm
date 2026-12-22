#include "gm/tool.hpp"
#include "support.hpp"

#include <filesystem>
#include <string>
#include <system_error>

namespace gm::tool {

namespace {

const std::string kBody = R"JS(const attempt = async (call) => { try { return await call; } catch (error) { return { ok: false, error: String(error && error.message ? error.message : error) }; } };
const shell = async (command) => String((await gm.run_shell({ command })).output ?? '').trim();
const lockReply = {};
lockReply.lockA = await attempt(gm.writer_lock({ paths: ['src/a.txt'], owner: 'A', label: 'edit a' }));
lockReply.lockB = await attempt(gm.writer_lock({ paths: ['src/b.txt'], owner: 'B', label: 'edit b' }));
lockReply.lockBOnA = await attempt(gm.writer_lock({ paths: ['src/a.txt'], owner: 'B', label: 'edit a' }));
lockReply.lockBOnParent = await attempt(gm.writer_lock({ paths: ['src'], owner: 'B', label: 'whole src' }));
lockReply.lockCOnChild = await attempt(gm.writer_lock({ paths: ['src/a.txt/deep.txt'], owner: 'C', label: 'child of a' }));
lockReply.partial = await attempt(gm.writer_lock({ paths: ['src/c.txt', 'src/a.txt'], owner: 'B', label: 'partial' }));
lockReply.cAfterPartial = await attempt(gm.writer_lock({ paths: ['src/c.txt'], owner: 'D', label: 'c' }));
lockReply.unlockWrongOwner = await attempt(gm.writer_unlock({ paths: ['src/a.txt'], owner: 'B' }));
lockReply.stillRefused = await attempt(gm.writer_lock({ paths: ['src/a.txt'], owner: 'B', label: 'edit a' }));
lockReply.unlockA = await attempt(gm.writer_unlock({ owner: 'A' }));
lockReply.afterUnlock = await attempt(gm.writer_lock({ paths: ['src/a.txt'], owner: 'B', label: 'edit a' }));
lockReply.oldLock = await attempt(gm.writer_lock({ paths: ['old/f.txt'], owner: 'E', label: 'old holder' }));
lockReply.oldRefused = await attempt(gm.writer_lock({ paths: ['old/f.txt'], owner: 'G', label: 'g' }));
await shell("find .gm/locks -type f -exec sh -c 'grep -q \"old/f.txt\" \"$1\" && touch -d \"20 minutes ago\" \"$1\"' _ {} \\;");
lockReply.oldTaken = await attempt(gm.writer_lock({ paths: ['old/f.txt'], owner: 'F', label: 'f' }));
const deadPid = await shell("sh -c 'sleep 0 & p=$!; wait $p; echo $p'");
lockReply.deadHolder = await attempt(gm.writer_lock({ paths: ['dead/g.txt'], owner: 'H', label: 'dead holder', pid: Number(deadPid) }));
lockReply.deadTaken = await attempt(gm.writer_lock({ paths: ['dead/g.txt'], owner: 'I', label: 'i' }));
return lockReply;)JS";

bool ok_is(const json::Value& parent, const char* key, bool expected) {
    const json::Value* reply = parent.find(key);
    if (reply == nullptr) return false;
    const json::Value* ok = reply->find("ok");
    return ok != nullptr && ok->is_bool() && ok->as_bool() == expected;
}

bool holder_is(const json::Value& parent, const char* key, const std::string& expected) {
    const json::Value* reply = parent.find(key);
    if (reply == nullptr) return false;
    const json::Value* holder = reply->find("holder");
    return holder != nullptr && holder->is_string() && holder->as_string() == expected;
}

bool removed_is(const json::Value& parent, const char* key, double expected) {
    const json::Value* reply = parent.find(key);
    if (reply == nullptr) return false;
    const json::Value* removed = reply->find("removed");
    return removed != nullptr && removed->is_number() && removed->as_number() == expected;
}

void expect(CheckResult& result, bool passed, const std::string& failure) {
    if (!passed) result.failures.push_back(failure);
}

}

CheckResult check_writer_lock_paths(const std::string& binary) {
    CheckResult result;
    const std::filesystem::path sandbox = support::fresh_sandbox("writer-lock-paths");
    json::Value answer;
    bool started = false;
    {
        Session session(binary, sandbox / "ws", sandbox, 300000, true);
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            started = true;
            support::start_session(session, "check-writer-lock-paths");
            answer = output_value(tool_json(session, "run_code", json::Object{{"body", kBody}}));
        }
    }
    std::error_code ec;
    std::filesystem::remove_all(sandbox, ec);
    if (!started) return result;
    expect(result, ok_is(answer, "lockA", true), "lockA: owner A could not lock src/a.txt");
    expect(result, ok_is(answer, "lockB", true), "lockB: owner B could not lock the disjoint src/b.txt");
    expect(result, ok_is(answer, "lockBOnA", false) && holder_is(answer, "lockBOnA", "A"), "lockBOnA: B locked src/a.txt while A holds it, or the refusal does not name A");
    expect(result, ok_is(answer, "lockBOnParent", false) && holder_is(answer, "lockBOnParent", "A"), "lockBOnParent: B locked the parent src while A holds src/a.txt, or the refusal does not name A");
    expect(result, ok_is(answer, "lockCOnChild", false) && holder_is(answer, "lockCOnChild", "A"), "lockCOnChild: C locked a child of A's src/a.txt, or the refusal does not name A");
    expect(result, ok_is(answer, "partial", false), "partial: B locked src/c.txt and src/a.txt although src/a.txt is held");
    expect(result, ok_is(answer, "cAfterPartial", true), "cAfterPartial: a refused lock left src/c.txt held (acquisition is not all-or-nothing)");
    expect(result, ok_is(answer, "unlockWrongOwner", true) && removed_is(answer, "unlockWrongOwner", 0), "unlockWrongOwner: B removed A's lock with writer_unlock");
    expect(result, ok_is(answer, "stillRefused", false) && holder_is(answer, "stillRefused", "A"), "stillRefused: B's refusal cleared before A unlocked");
    expect(result, ok_is(answer, "unlockA", true) && removed_is(answer, "unlockA", 1), "unlockA: writer_unlock by owner A did not remove exactly A's src/a.txt lock");
    expect(result, ok_is(answer, "afterUnlock", true), "afterUnlock: B could not lock src/a.txt after A unlocked");
    expect(result, ok_is(answer, "oldLock", true), "oldLock: owner E could not lock old/f.txt");
    expect(result, ok_is(answer, "oldRefused", false) && holder_is(answer, "oldRefused", "E"), "oldRefused: a fresh lock held by E was taken over, or the refusal does not name E");
    expect(result, ok_is(answer, "oldTaken", true), "oldTaken: a lock idle for 20 minutes was not taken over");
    expect(result, ok_is(answer, "deadHolder", true), "deadHolder: owner H could not lock dead/g.txt with a pid that has exited");
    expect(result, ok_is(answer, "deadTaken", true), "deadTaken: a lock whose recorded pid is gone was not taken over");
    result.summary = "writer_lock and writer_unlock: disjoint paths lock together, a path equal to, a parent of or a child of a live holder's path is refused naming the holder, a refused multi-path lock takes nothing, writer_unlock removes only the owner's paths, and a lock idle for 15 minutes or whose pid is gone is taken over";
    return result;
}

}
