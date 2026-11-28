#include "gm/tool.hpp"
#include "support.hpp"

#include <system_error>

namespace gm::tool {

CheckResult check_worker_message_channel(const std::string& binary) {
    CheckResult result;
    const std::filesystem::path sandbox = support::fresh_sandbox("worker-message-channel");
    std::string answer;
    bool started = false;
    {
        Session session(binary, sandbox / "ws", sandbox, 300000, true);
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            started = true;
            support::start_session(session, "check-worker-message-channel");
            const std::string body = R"JS(await gm.read_file({ path: 'skill://gm/SKILL.md' }); const { Worker } = require('node:worker_threads'); let reply = null; let error = null; const w = new Worker("const { parentPort } = require('node:worker_threads'); parentPort.on('message', (m) => parentPort.postMessage(m * 2));", { eval: true }); try { reply = await new Promise((resolve, reject) => { const t = setTimeout(() => reject(new Error('timeout')), 8000); w.once('message', (m) => { clearTimeout(t); resolve(m); }); w.once('error', reject); w.postMessage(21); }); } catch (e) { error = String((e && e.message) || e).slice(0, 200); } await w.terminate(); return { reply, error };)JS";
            answer = json::dump(output_value(tool_json(session, "run_code", json::Object{{"body", body}, {"timeoutMs", 30000}})));
        }
    }
    std::error_code ec;
    std::filesystem::remove_all(sandbox, ec);
    if (!started) return result;
    if (answer.find(R"("reply":42)") == std::string::npos) result.failures.push_back("the worker did not reply to the message it was sent: " + answer.substr(0, 320));
    if (answer.find(R"("error":null)") == std::string::npos) result.failures.push_back("the message channel reported an error: " + answer.substr(0, 320));
    result.summary = "a port started without a delivery function delivers to onmessage, and the worker's reply arrives";
    return result;
}

}
