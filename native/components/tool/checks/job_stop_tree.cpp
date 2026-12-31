#include "gm/proc.hpp"
#include "gm/tool.hpp"
#include "support.hpp"

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace gm::tool {

CheckResult check_job_stop_tree([[maybe_unused]] const std::string& binary) {
    CheckResult result;
#if !defined(__linux__)
    result.summary = "skipped (not on this platform: the case needs setsid and /proc)";
    return result;
#else
    namespace fs = std::filesystem;
    const fs::path sandbox = support::fresh_sandbox("job-stop-tree");
    const fs::path workspace = sandbox / "ws";
    std::error_code ec;
    fs::create_directories(workspace, ec);
    std::ofstream(workspace / "live.sh") << "setsid sleep 300 &\necho $! > live-setsid.pid\nsh -c 'trap \"\" TERM; echo $$ > live-stubborn.pid; sleep 300; sleep 300' &\nsleep 300\n";
    std::ofstream(workspace / "dead.sh") << "sleep 300 &\necho $! > dead-child.pid\nsetsid sleep 300 &\necho $! > dead-setsid.pid\nsleep 1\nkill -USR2 $$\n";
    std::ofstream(workspace / "gone.sh") << "for f in \"$@\"; do p=$(cat $f); s=$(ps -o stat= -p $p); case \"$s\" in \"\"|Z*) echo GONE-$f;; *) echo ALIVE-$f; kill -KILL $p;; esac; done\n";
    {
        Session session(binary, workspace, sandbox, 180000, true);
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            start_session(session, "job-stop-tree");
            const auto body = [&](const std::string& code) { return tool_text(session, "run_code", json::Object{{"body", code}}); };
            const std::string live = body(
                "await gm.job_start({ job: 'live', command: 'sh live.sh', timeoutMs: 120000 }); "
                "await gm.run_shell({ command: 'while [ ! -s live-setsid.pid ] || [ ! -s live-stubborn.pid ]; do sleep 0.05; done' }); "
                "const s = await gm.job_stop({ job: 'live' }); "
                "return 'STOP-' + s.ok + ' ' + (await gm.run_shell({ command: 'sh gone.sh live-setsid.pid live-stubborn.pid' })).output;");
            for (const char* want : {"STOP-true", "GONE-live-setsid.pid", "GONE-live-stubborn.pid"}) {
                if (!support::contains(live, want)) result.failures.push_back(std::string("stopping a running job did not give ") + want + ": " + live.substr(0, 300));
            }
            const std::string dead = body(
                "await gm.job_start({ job: 'dead', command: 'sh dead.sh', timeoutMs: 120000 }); "
                "await gm.job_start({ job: 'wrapper', command: 'sleep 300 & echo $! > wrap-child.pid; sleep 1; kill -KILL $$', timeoutMs: 120000 }); "
                "const a = await gm.job_status({ job: 'dead', waitMs: 20000 }); const b = await gm.job_status({ job: 'wrapper', waitMs: 20000 }); "
                "const s = await gm.job_stop({ job: 'dead' }); const w = await gm.job_stop({ job: 'wrapper' }); const again = await gm.job_stop({ job: 'dead' }); "
                "return 'ENDED-' + a.state + '-' + b.state + ' STOP-' + s.ok + '-' + w.ok + ' AGAIN-' + again.ok + ' ' + again.error + ' ' + "
                "(await gm.run_shell({ command: 'sh gone.sh dead-child.pid dead-setsid.pid wrap-child.pid' })).output;");
            for (const char* want : {"STOP-true-true", "AGAIN-false", "left no process running", "GONE-dead-child.pid", "GONE-dead-setsid.pid", "GONE-wrap-child.pid"}) {
                if (!support::contains(dead, want)) result.failures.push_back(std::string("stopping an ended job did not give ") + want + ": " + dead.substr(0, 400));
            }
        }
        session.stop();
    }
    fs::remove_all(sandbox, ec);
    result.summary = "job_stop stops a job's whole process tree: setsid and SIGTERM-ignoring children of a running job, and the children an ended job left running";
    return result;
#endif
}

}
