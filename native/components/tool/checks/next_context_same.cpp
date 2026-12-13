#include "gm/tool.hpp"
#include "support.hpp"

#include <chrono>
#include <filesystem>
#include <system_error>

namespace gm::tool {
using namespace support;
namespace {

namespace fs = std::filesystem;

bool string_at(const json::Value& reply, const char* key) {
    const json::Value* found = value_at(reply, key);
    return found != nullptr && found->is_string() && !found->as_string().empty();
}

bool present(const json::Value& reply, const char* key) {
    return value_at(reply, key) != nullptr;
}

bool lists_same(const json::Value& reply, const char* field) {
    const json::Value* same = value_at(reply, "same");
    if (same == nullptr || !same->is_array()) return false;
    for (const json::Value& item : same->as_array()) {
        if (item.is_string() && item.as_string() == field) return true;
    }
    return false;
}

}

CheckResult check_next_context_same(const std::string& binary) {
    CheckResult result;
    const auto started = std::chrono::steady_clock::now();
    const fs::path sandbox = support::fresh_sandbox("next-context-same");
    {
        Session session(binary, sandbox / "ws", sandbox, 300000, true);
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            support::initialize_session(session, "check-next-context-same");
            const json::Value first = tool_json(session, "next_context", json::Object{{"task", "same reply check"}});
            if (!flag(first, "ok", true) || !number_is(first, "step", 1) || !string_at(first, "rules") || !present(first, "task"))
                result.failures.push_back("the first next_context is not a full step 1 with rules and task: " + json::dump(first).substr(0, 240));
            if (present(first, "same"))
                result.failures.push_back("the first next_context lists same fields with nothing to compare: " + json::dump(value_at(first, "same") ? *value_at(first, "same") : json::Value()).substr(0, 120));

            tool_json(session, "task_set", json::Object{{"task", "same reply check"}, {"owner", true}});
            const json::Value second = tool_json(session, "next_context", json::Object{});
            if (!flag(second, "ok", true) || !number_is(second, "step", 2) || present(second, "unchanged"))
                result.failures.push_back("the second next_context after an event is not a full step 2: " + json::dump(second).substr(0, 240));
            if (present(second, "rules") || present(second, "task"))
                result.failures.push_back("the second next_context repeats rules or task that did not change: " + json::dump(second).substr(0, 240));
            if (!lists_same(second, "rules") || !lists_same(second, "task"))
                result.failures.push_back("the second next_context does not list rules and task in same: " + json::dump(value_at(second, "same") ? *value_at(second, "same") : json::Value()).substr(0, 160));
            if (!lists_same(second, "prefixSha") || !lists_same(second, "witness"))
                result.failures.push_back("the second next_context does not list prefixSha and witness in same: " + json::dump(second).substr(0, 240));

            const json::Value forced = tool_json(session, "next_context", json::Object{{"full", true}});
            if (!flag(forced, "ok", true) || !number_is(forced, "step", 3) || !string_at(forced, "rules") || !present(forced, "task") || present(forced, "same"))
                result.failures.push_back("next_context with full: true does not carry rules and task in full at step 3: " + json::dump(forced).substr(0, 240));

            const json::Value changed = tool_json(session, "next_context", json::Object{{"task", "same reply check, changed"}, {"owner", true}});
            if (!number_is(changed, "step", 4) || !present(changed, "task") || present(changed, "rules"))
                result.failures.push_back("a changed task is not sent with rules listed in same: " + json::dump(changed).substr(0, 240));
            if (!lists_same(changed, "rules") || lists_same(changed, "task"))
                result.failures.push_back("the changed-task reply lists the wrong fields in same: " + json::dump(value_at(changed, "same") ? *value_at(changed, "same") : json::Value()).substr(0, 160));
        }
        session.stop();
    }
    std::error_code ignored;
    fs::remove_all(sandbox, ignored);
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    result.summary = "a next_context after an event sends rules and task only when they changed, lists them in same otherwise, and sends both in full with full: true (wall " + std::to_string(wall) + " s)";
    return result;
}

}
