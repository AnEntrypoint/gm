#include "gm/tool.hpp"
#include "support.hpp"

#include <filesystem>
#include <system_error>

namespace gm::tool {

namespace {

const char* const env_value_body = R"JS(const s = await gm.run_shell({ command: 'printf %s "$GM_PROBE"', env: { GM_PROBE: "a b'c \"d\"\n e" } });
return { output: String(s.output ?? ''), error: s.error ?? null };)JS";

const char* const bad_name_body = R"JS(try {
  const s = await gm.run_shell({ command: 'printf %s ran', env: { "1BAD-KEY": "v" } });
  return { thrown: null, output: String(s.output ?? ''), error: s.error ?? null };
} catch (e) {
  return { thrown: String(e?.message ?? e), output: null, error: null };
})JS";

}

CheckResult check_run_shell_env(const std::string& binary) {
    CheckResult result;
    const std::filesystem::path sandbox = support::fresh_sandbox("run-shell-env");
    json::Value value_answer;
    json::Value bad_name_answer;
    bool started = false;
    {
        Session session(binary, sandbox / "ws", sandbox, 300000, true);
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            started = true;
            support::start_session(session, "check-run-shell-env");
            value_answer = output_value(tool_json(session, "run_code", json::Object{{"body", env_value_body}}));
            bad_name_answer = output_value(tool_json(session, "run_code", json::Object{{"body", bad_name_body}}));
        }
    }
    std::error_code ec;
    std::filesystem::remove_all(sandbox, ec);
    if (!started) return result;

    const std::string expected = "a b'c \"d\"\n e";
    const json::Value* output = value_answer.find("output");
    const std::string got = output != nullptr && output->is_string() ? output->as_string() : std::string();
    if (got != expected) {
        result.failures.push_back("env: printf %s of GM_PROBE printed " + std::to_string(got.size()) + " characters, expected the exact value of " + std::to_string(expected.size()) + " characters");
    }

    const std::string bad_key = "1BAD-KEY";
    const json::Value* thrown = bad_name_answer.find("thrown");
    const json::Value* error = bad_name_answer.find("error");
    std::string refusal;
    if (thrown != nullptr && thrown->is_string()) refusal += thrown->as_string();
    if (error != nullptr && error->is_string()) refusal += error->as_string();
    const json::Value* ran = bad_name_answer.find("output");
    const bool ran_command = ran != nullptr && ran->is_string() && ran->as_string() == "ran";
    if (ran_command) result.failures.push_back("bad-name: a run_shell env key that is not a valid name ran the command");
    if (refusal.find(bad_key) == std::string::npos) result.failures.push_back("bad-name: run_shell did not refuse the env key " + bad_key + " by name");

    result.summary = "run_shell passes env to the command so printf %s of an env value with quotes, spaces and a newline returns it exactly, and refuses an env key that is not a valid name by naming it";
    return result;
}

}
