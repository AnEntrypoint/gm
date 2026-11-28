#include "gm/tool.hpp"
#include "support.hpp"

#include <system_error>

namespace gm::tool {

CheckResult check_run_code_edge(const std::string& binary) {
    CheckResult result;
    const std::filesystem::path sandbox = support::fresh_sandbox("run-code-edge");
    std::string answer;
    std::string after_exit;
    std::string stdout_answer;
    std::vector<std::string> strays;
    bool started = false;
    bool skipped = false;
    {
        Session session(binary, sandbox / "ws", sandbox, 300000, true);
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            started = true;
            support::start_session(session, "check-run-code-edge");
            const std::string capability =
                "await gm.read_file({ path: 'skill://gm/SKILL.md' }); if (typeof process === 'undefined') return { absent: true };"
                "const fs = require('node:fs'); const os = require('node:os'); const path = require('node:path');"
                "const { spawnSync } = require('node:child_process'); const http = require('node:http');"
                "const file = path.join(os.tmpdir(), 'gm-edge-' + process.pid + '.txt'); fs.writeFileSync(file, 'edge'); const read = fs.readFileSync(file, 'utf8'); fs.rmSync(file);"
                "let exits = 0; process.on('exit', () => { exits += 1; });"
                "const spawned = spawnSync('/bin/sh', ['-c', 'echo $GM_EDGE; exit 3'], { env: { GM_EDGE: 'inherited-by-spawn' }, encoding: 'utf8' });"
                "const server = http.createServer((req, res) => res.end('served')); await new Promise((resolve) => server.listen(0, '127.0.0.1', resolve));"
                "const fetched = await (await fetch('http://127.0.0.1:' + server.address().port + '/')).text(); server.close();"
                "const dynamic = (await import('node:os')).platform();"
                "return { read, listeners: process.listenerCount('exit'), status: spawned.status, spawnOut: spawned.stdout.trim(), fetched, dynamic: typeof dynamic, version: typeof process.version };";
            answer = json::dump(output_value(tool_json(session, "run_code", json::Object{{"body", capability}, {"timeoutMs", 60000}})));
            if (answer.find(R"("absent":true)") != std::string::npos) skipped = true;
            if (!skipped) {
                after_exit = json::dump(output_value(tool_json(session, "run_code", json::Object{{"body", "process.exit(0);"}, {"timeoutMs", 30000}})));
                after_exit += json::dump(output_value(tool_json(session, "run_code", json::Object{{"body", "return 'still serving';"}, {"timeoutMs", 30000}})));
                stdout_answer = json::dump(output_value(tool_json(
                    session, "run_code", json::Object{{"body", "process.stdout.write('not on the protocol stream\\n'); process.stderr.write('nor this\\n'); return 'quiet';"}, {"timeoutMs", 30000}})));
                strays = session.stray_lines();
            }
        }
    }
    std::error_code ec;
    std::filesystem::remove_all(sandbox, ec);
    if (!started) return result;
    if (skipped) {
        result.summary = "skipped: this build does not carry edge.js";
        return result;
    }
    if (answer.find(R"("read":"edge")") == std::string::npos) result.failures.push_back("node:fs did not write and read a file in a body: " + answer.substr(0, 400));
    if (answer.find(R"("listeners":1)") == std::string::npos) result.failures.push_back("process.on did not register an exit listener: " + answer.substr(0, 400));
    if (answer.find(R"("status":3)") == std::string::npos || answer.find(R"("spawnOut":"inherited-by-spawn")") == std::string::npos)
        result.failures.push_back("node:child_process did not run a command with its own environment and report its status: " + answer.substr(0, 400));
    if (answer.find(R"("fetched":"served")") == std::string::npos) result.failures.push_back("fetch did not reach a node:http server started in the same body: " + answer.substr(0, 400));
    if (answer.find(R"("dynamic":"string")") == std::string::npos) result.failures.push_back("a dynamic import of a node builtin failed: " + answer.substr(0, 400));
    if (after_exit.find("still serving") == std::string::npos) result.failures.push_back("a body that called process.exit stopped the worker: " + after_exit.substr(0, 400));
    if (stdout_answer.find("quiet") == std::string::npos || !strays.empty())
        result.failures.push_back("process.stdout.write reached the protocol stream: " + (strays.empty() ? stdout_answer.substr(0, 300) : strays.front().substr(0, 200)));
    result.summary = "a body used node:fs, process.on, node:child_process, node:http with fetch and a dynamic import; process.exit left the worker serving; stdout writes stayed off the protocol stream";
    return result;
}

}
