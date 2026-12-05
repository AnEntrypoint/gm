#include "gm/tool.hpp"
#include "support.hpp"

#if !defined(_WIN32)

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <signal.h>
#include <sys/types.h>
#include <system_error>
#include <thread>

namespace gm::tool {
namespace {

namespace fs = std::filesystem;

bool exits_within(long long pid, std::chrono::seconds limit) {
    const auto began = std::chrono::steady_clock::now();
    while (!has_exited(pid) && std::chrono::steady_clock::now() - began < limit) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    return has_exited(pid);
}

}

CheckResult check_relay_hup_gate(const std::string& binary) {
    CheckResult result;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto sandbox = fs::temp_directory_path() / ("gm-relay-hup-gate-" + std::to_string(stamp));
    const auto workspace = sandbox / "ws";
    fs::create_directories(workspace);
    const char* home = std::getenv("HOME");
    const fs::path installed_pw = fs::path(home == nullptr ? "" : home) / ".gmnew" / "pw";
    std::error_code linked;
    if (home == nullptr || !fs::is_directory(installed_pw, linked)) {
        result.failures.push_back("no installed playwriter package at " + installed_pw.string() + "; this witness reuses it and never installs one");
        fs::remove_all(sandbox, linked);
        return result;
    }
    fs::create_directories(sandbox / ".gmnew");
    fs::create_directory_symlink(installed_pw, sandbox / ".gmnew" / "pw", linked);
    if (linked) {
        result.failures.push_back("cannot link " + installed_pw.string() + " into the sandbox: " + linked.message());
        fs::remove_all(sandbox, linked);
        return result;
    }
    long long gate = 0;
    {
        Session session(binary, workspace, sandbox, 180000, false);
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            initialize_session(session, "gm-tool");
            session.rpc("resources/read", json::Object{{"uri", "skill://gm/SKILL.md"}});
            session.rpc("tools/call", json::Object{{"name", "next_context"}, {"arguments", json::Object{}}});
            std::string first = session.body("return JSON.stringify(await gm.playwriter_execute({ code: 'return 1;' }));");
            const std::regex background_job("\"job\":\"(body-[0-9]+)\"");
            std::smatch job;
            for (int waits = 0; waits < 4 && first.find("\"state\":\"running\"") != std::string::npos && std::regex_search(first, job, background_job); ++waits) {
                first = session.body("return JSON.stringify(await gm.job_status({ job: '" + job[1].str() + "', waitMs: 90000 }));");
            }
            const std::regex launched("gate pid ([0-9]+)");
            std::smatch found;
            if (std::regex_search(first, found, launched)) {
                gate = std::stoll(found[1].str());
            } else {
                result.failures.push_back("the first browser call reported no gate pid: " + first.substr(0, 300));
            }
            const long long relay = session.pid();
            if (gate > 0) {
                const fs::path gate_log = workspace / ".playwriter" / "gate.log";
                const std::string log_before = read_text(gate_log);
                if (::kill(static_cast<pid_t>(relay), SIGHUP) != 0) result.failures.push_back("could not send SIGHUP to the relay " + std::to_string(relay));
                if (!exits_within(relay, std::chrono::seconds(20))) result.failures.push_back("the relay " + std::to_string(relay) + " did not exit within 20 s of SIGHUP");
                const bool gate_gone = exits_within(gate, std::chrono::seconds(30));
                if (!gate_gone) result.failures.push_back("the gate " + std::to_string(gate) + " outlived its relay's SIGHUP by 30 s");
                const std::string log_after = read_text(gate_log);
                const std::string since = log_after.size() >= log_before.size() ? log_after.substr(log_before.size()) : log_after;
                if (since.find("last lease released") == std::string::npos)
                    result.failures.push_back("the gate did not log its last lease released after SIGHUP; gate.log since SIGHUP: " + since.substr(0, 400));
            }
            result.summary = "SIGHUP to a serve relay that owns a playwriter gate: the relay exits, and the gate it started exits with it (no gate process left on its port)";
            session.stop();
        }
    }
    if (gate > 0 && !has_exited(gate)) kill_processes({gate});
    std::error_code ignored;
    fs::remove_all(sandbox, ignored);
    return result;
}

}
#else

namespace gm::tool {

CheckResult check_relay_hup_gate(const std::string&) {
    CheckResult result;
    result.summary = "skipped: POSIX-only check, runs on Linux and macOS";
    return result;
}

}
#endif
