#include "gm/tool.hpp"
#include "support.hpp"
#if !defined(_WIN32)

#include <algorithm>
#include <arpa/inet.h>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <netinet/in.h>
#include <regex>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <sys/types.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace gm::tool {
namespace fs = std::filesystem;

namespace {

std::string quoted(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '\\' || c == '"') out += '\\';
        out += c;
    }
    return out + "\"";
}

std::string exec_body(const std::string& code) {
    return "return JSON.stringify(await gm.playwriter_execute({ code: " + quoted(code) + " }));";
}

std::string open_code(const std::string& url) {
    return "(async () => { const page = await context.newPage(); await page.goto('" + url + "'); state.page = page; return 'WITNESS coi=' + (await page.evaluate(() => crossOriginIsolated)) + ' url=' + page.url(); })()";
}

std::string check_code(const std::string& url) {
    return "(async () => { const page = context.pages().find((p) => p.url() === '" + url + "'); if (!page || page.isClosed()) return 'WITNESS open=false pages=' + JSON.stringify(context.pages().map((p) => p.url())) + ' contexts=' + JSON.stringify(context.browser().contexts().map((c) => c.pages().length)) + ' executorIndex=' + context.browser().contexts().indexOf(context); return 'WITNESS open=true coi=' + (await page.evaluate(() => crossOriginIsolated)); })()";
}

std::string close_code(const std::string& url) {
    return "(async () => { const page = context.pages().find((p) => p.url() === '" + url + "'); if (page && !page.isClosed()) await page.close(); return 'WITNESS closed=' + (!page || page.isClosed()); })()";
}

std::string page_server_script(int port) {
    return "require('http').createServer((q, s) => { s.writeHead(200, { 'content-type': 'text/html', 'cross-origin-opener-policy': 'same-origin', 'cross-origin-embedder-policy': 'require-corp' }); s.end('<!doctype html><title>first open</title>'); }).listen(" + std::to_string(port) + ", '127.0.0.1'); process.stdin.resume(); process.stdin.on('end', () => process.exit(0));";
}

std::string outside_browser_command(const std::string& chromium, const fs::path& profile, int port) {
    return "'" + chromium + "' '--user-data-dir=" + profile.string() + "' --remote-debugging-port=" + std::to_string(port) + " --headless=new --no-sandbox --disable-gpu about:blank </dev/null >/dev/null 2>&1 & echo $!";
}

std::string wrapper_script(const fs::path& calls, const std::string& chromium) {
    return "#!/bin/sh\necho \"wrapper $@\" >> '" + calls.string() + "'\nexec '" + chromium + "' --use-angle=swiftshader --enable-unsafe-swiftshader \"$@\"\n";
}

std::string witness_of(const std::string& text) {
    const auto at = text.find("WITNESS");
    return text.substr(at == std::string::npos ? 0 : at, 400);
}

long long first_number(const std::string& text, const std::string& pattern) {
    std::smatch match;
    if (std::regex_search(text, match, std::regex(pattern))) return std::stoll(match[1].str());
    return 0;
}

struct Owned {
    long long pid = 0;
    long long start = 0;
};

Owned own(long long pid) { return Owned{pid, pid > 0 ? proc::start_time_of(pid) : 0}; }

bool still_ours(const Owned& owned) { return owned.pid > 0 && owned.start > 0 && proc::start_time_of(owned.pid) == owned.start; }

bool listening(int port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<std::uint16_t>(port));
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const bool up = ::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0;
    ::close(fd);
    return up;
}

bool wait_until(const std::function<bool()>& check, int seconds) {
    for (int tick = 0; tick < seconds * 2; ++tick) {
        if (check()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
    return check();
}

std::string status_of(const fs::path& launcher, const fs::path& home, const fs::path& workspace) {
    return proc::run({"env", "HOME=" + home.string(), "PLAYWRITER_PROJECT_DIR=" + workspace.string(), "PLAYWRITER_TELEMETRY=0", "node", launcher.string(), "status", "--json"}, workspace, {}, 60000).out;
}

void init_session(Session& session) {
    initialize_session(session, "gm-tool");
    session.rpc("resources/read", json::Object{{"uri", "skill://gm/SKILL.md"}});
    session.rpc("tools/call", json::Object{{"name", "next_context"}, {"arguments", json::Object{}}});
}

constexpr int kIdleMs = 20000;

std::string chromium_binary() {
    if (const char* given = std::getenv("PLAYWRITER_BROWSER_PATH"); given && fs::exists(given)) return given;
    for (const char* candidate : {"/opt/google/chrome/chrome", "/usr/lib/chromium/chromium.real", "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
                                  "/Applications/Chromium.app/Contents/MacOS/Chromium"}) {
        if (fs::exists(candidate)) return candidate;
    }
    const char* path_env = std::getenv("PATH");
    std::istringstream dirs(path_env ? path_env : "");
    for (std::string dir; std::getline(dirs, dir, ':');) {
        for (const char* name : {"google-chrome", "google-chrome-stable", "chromium", "chromium-browser"}) {
            if (!dir.empty() && fs::exists(fs::path(dir) / name)) return (fs::path(dir) / name).string();
        }
    }
    return {};
}

void write_ports(const fs::path& workspace, int gate, int debug) {
    fs::create_directories(workspace / ".playwriter");
    std::ofstream(workspace / ".playwriter" / "port") << gate << "\n";
    std::ofstream(workspace / ".playwriter" / "debug-port") << debug << "\n";
}

}

CheckResult check_browser_first_open(const std::string& binary) {
    CheckResult result;
    std::vector<std::string>& failures = result.failures;
    std::ostringstream summary;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const int slot = static_cast<int>(stamp % 200);
    const int gate_port = 19000 + slot;
    const int debug_port = 19300 + slot;
    const int page_port = 19600 + slot;
    const int adopt_gate_port = 19900 + slot;
    const int adopt_debug_port = 20200 + slot;
    const auto sandbox = fs::temp_directory_path() / ("gm-first-open-" + std::to_string(stamp % 1000000));
    const auto workspace = sandbox / "ws";
    const auto adopt_workspace = sandbox / "ws-adopt";
    fs::create_directories(workspace);
    fs::create_directories(adopt_workspace);
    const fs::path launcher = sandbox / ".gmnew" / "pw" / "bin" / "playwriter-project";
    const std::string chromium = chromium_binary();
    const std::string idle_assignment = "PLAYWRITER_IDLE_MS=" + std::to_string(kIdleMs);
    const std::string start_hold = "PLAYWRITER_START_HOLD_MS=1";
    const std::string browser_assignment = "PLAYWRITER_BROWSER_PATH=" + chromium;
    const std::vector<std::pair<std::string, std::string>> launcher_env{{"PLAYWRITER_IDLE_MS", std::to_string(kIdleMs)}, {"PLAYWRITER_BROWSER_PATH", chromium}};
    summary << "Chromium " << (chromium.empty() ? std::string("none") : chromium) << "; ";
    const std::string page_url = "http://127.0.0.1:" + std::to_string(page_port) + "/";
    std::vector<Owned> roots;
    std::shared_ptr<proc::Child> page_server;
    const fs::path foreign = fs::temp_directory_path() / ("gm-foreign-gate-" + std::to_string(stamp % 1000000));
    fs::create_directories(foreign);
    proc::SpawnOptions foreign_options(foreign);
    foreign_options.own_group = true;
    const auto foreign_spawned = proc::Child::spawn({"sh", "-c", "sleep 300; true", "playwriter-project", foreign.string()}, foreign_options);
    const std::shared_ptr<proc::Child> foreign_gate = foreign_spawned ? *foreign_spawned : nullptr;
    const long long foreign_pid = foreign_gate ? foreign_gate->pid() : 0;
    if (foreign_pid <= 0) failures.push_back("could not start the stand-in gate of another project");

    auto stop_everything = [&] {
        for (const long long pid : processes_mentioning(sandbox.string())) roots.push_back(own(pid));
        std::vector<long long> live;
        for (const Owned& root : roots) {
            if (still_ours(root)) live.push_back(root.pid);
        }
        const auto tree = process_tree(live);
        kill_processes(tree);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const auto survivors = alive_of(tree);
        if (!survivors.empty()) {
            std::string ids;
            for (const long long pid : survivors) ids += (ids.empty() ? "" : " ") + std::to_string(pid);
            failures.push_back(std::to_string(survivors.size()) + " process(es) started by this check are still alive: " + ids);
        }
        if (foreign_gate) {
            const bool survived = !alive_of({foreign_pid}).empty();
            summary << "; a gate of another project survived " << (survived ? "true" : "false");
            if (!survived) failures.push_back("this check stopped a gate that another project started");
            foreign_gate->kill();
        }
        std::error_code ignored;
        fs::remove_all(foreign, ignored);
        fs::remove_all(sandbox, ignored);
    };
    struct Teardown {
        std::function<void()> run;
        ~Teardown() {
            if (run) run();
        }
    } teardown{stop_everything};

    const char* real_home = std::getenv("HOME");
    const fs::path installed_pw = fs::path(real_home == nullptr ? "" : real_home) / ".gmnew" / "pw";
    std::error_code linked;
    if (real_home == nullptr || !fs::is_directory(installed_pw, linked)) {
        failures.push_back("no installed playwriter package at " + installed_pw.string() + "; this check reuses it and never installs one");
    } else {
        fs::create_directories(sandbox / ".gmnew");
        stage_playwriter(installed_pw, sandbox / ".gmnew" / "pw", linked);
        if (linked) failures.push_back("cannot link " + installed_pw.string() + " into the sandbox: " + linked.message());
    }
    if (!fs::exists(launcher)) failures.push_back("the playwriter launcher is missing under the sandbox HOME: " + launcher.string());

    if (failures.empty()) {
        write_ports(workspace, gate_port, debug_port);
        write_ports(adopt_workspace, adopt_gate_port, adopt_debug_port);
        const auto spawned_page = proc::Child::spawn({"node", "-e", page_server_script(page_port)}, proc::SpawnOptions(sandbox));
        page_server = spawned_page ? *spawned_page : nullptr;
        if (!page_server) {
            failures.push_back("could not start the page server on port " + std::to_string(page_port));
        } else {
            roots.push_back(own(page_server->pid()));
            if (!wait_until([&] { return listening(page_port); }, 20)) failures.push_back("the page server did not listen on port " + std::to_string(page_port));
        }

        const auto started = proc::run({"env", "HOME=" + sandbox.string(), "PLAYWRITER_PROJECT_DIR=" + workspace.string(), "PLAYWRITER_TELEMETRY=0", idle_assignment, browser_assignment, start_hold, "node", launcher.string(), "start"}, workspace, {}, 120000);
        if (!started.started || started.exit_code != 0 || started.err.find("browser ready") == std::string::npos) failures.push_back("start did not report a ready browser: " + started.err.substr(0, 300));
        const bool held = wait_until([&] { return listening(debug_port); }, 20);
        summary << "start: browser up after start " << (held ? "true" : "false");
        if (!held) failures.push_back("the browser stopped between start and the first open");
        {
            Session session(binary, workspace, sandbox, 180000, false, {}, launcher_env);
            if (!session.started()) {
                failures.push_back("gm serve did not start from " + binary);
            } else {
                init_session(session);
                const std::string opened = session.body(exec_body(open_code(page_url)));
                const bool coi = opened.find("WITNESS coi=true") != std::string::npos;
                summary << "; first open crossOriginIsolated " << (coi ? "true" : "false");
                if (!coi) failures.push_back("the first open did not show a crossOriginIsolated page: " + cause_of(opened));
                std::this_thread::sleep_for(std::chrono::seconds(20));
                const std::string after = session.body(exec_body(check_code(page_url)));
                const bool still = after.find("WITNESS open=true coi=true") != std::string::npos;
                summary << "; still open and crossOriginIsolated after 20 s " << (still ? "true" : "false");
                if (!still) failures.push_back("the page was not open and crossOriginIsolated 20 s after the first open: " + cause_of(after));
                const std::string closed = session.body(exec_body(close_code(page_url)));
                const bool did_close = closed.find("WITNESS closed=true") != std::string::npos;
                summary << "; closed " << (did_close ? "true" : "false");
                if (!did_close) failures.push_back("the page did not close: " + closed.substr(0, 300));
                session.stop();
            }
        }
        const bool released = wait_until([&] { return !listening(debug_port); }, 60);
        wait_until([&] { return !listening(gate_port); }, 20);
        summary << "; browser released after the session ended " << (released ? "true" : "false");
        if (!released) failures.push_back("the browser was not released after its page closed and the session ended");

        {
            Session session(binary, workspace, sandbox, 180000, false, {}, launcher_env);
            if (!session.started()) {
                failures.push_back("gm serve did not start for the gate-loss scenario");
            } else {
                init_session(session);
                const std::string reopened = session.body(exec_body(open_code(page_url)));
                if (reopened.find("WITNESS coi=true") == std::string::npos) failures.push_back("the second open did not show a crossOriginIsolated page: " + cause_of(reopened));
                std::string status_text;
                long long gate_pid = 0;
                wait_until([&] {
                    status_text = status_of(launcher, sandbox, workspace);
                    gate_pid = first_number(status_text, "\"gatePid\":\\s*([0-9]+)");
                    if (gate_pid == 0) gate_pid = first_number(status_text, "\"gate\":\\s*\\{\\s*\"pid\":\\s*([0-9]+)");
                    return gate_pid > 0;
                }, 20);
                const Owned gate = own(gate_pid);
                if (still_ours(gate)) {
                    ::kill(static_cast<pid_t>(gate.pid), SIGKILL);
                } else {
                    failures.push_back("there was no gate to stop after the first open: gate pid " + std::to_string(gate_pid) + ", start " + std::to_string(gate.start) + "; status: " + status_text.substr(0, 300));
                }
                std::string after;
                bool reached = false;
                wait_until([&] {
                    after = session.body(exec_body(check_code(page_url)));
                    reached = after.find("WITNESS open=true coi=true") != std::string::npos;
                    return reached;
                }, 30);
                summary << "; gate SIGKILL: next call reached the open page " << (reached ? "true" : "false");
                if (after.find("ECONNREFUSED") != std::string::npos) {
                    failures.push_back("the call after the gate loss reached a stale endpoint: " + cause_of(after));
                } else if (!reached) {
                    failures.push_back("the page was not open after the gate restarted: " + witness_of(after));
                }
                session.body(exec_body(close_code(page_url)));
                session.stop();
                if (!failures.empty()) {
                    failures.push_back("gate log tail: " + tail_of(read_text(workspace / ".playwriter" / "gate.log"), 8000));
                    failures.push_back("browser log tail: " + tail_of(read_text(workspace / ".playwriter" / "browser.log"), 1000));
                }
            }
        }

        if (chromium.empty()) {
            failures.push_back("no Chromium: set PLAYWRITER_BROWSER_PATH, or install one at /opt/google/chrome/chrome, /usr/lib/chromium/chromium.real, a macOS app bundle, or on PATH");
        } else {
            const fs::path profile = adopt_workspace / ".playwriter" / "browser-profile";
            fs::create_directories(profile);
            const fs::path wrapper_dir = sandbox / "wrapper";
            fs::create_directories(wrapper_dir);
            const fs::path calls = wrapper_dir / "calls.txt";
            const fs::path wrapper = wrapper_dir / "swiftshader-wrapper.sh";
            std::ofstream(wrapper) << wrapper_script(calls, chromium);
            fs::permissions(wrapper, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec | fs::perms::others_read | fs::perms::others_exec);
            const long long outside_pid = first_number(proc::run({"sh", "-c", outside_browser_command(chromium, profile, adopt_debug_port)}, adopt_workspace, {}, 20000).out, "([0-9]+)");
            roots.push_back(own(outside_pid));
            if (!wait_until([&] { return listening(adopt_debug_port); }, 30)) failures.push_back("the browser started outside the launcher did not open its debug port");
            const auto adopted = proc::run({"env", "HOME=" + sandbox.string(), "PLAYWRITER_PROJECT_DIR=" + adopt_workspace.string(), "PLAYWRITER_TELEMETRY=0", idle_assignment, start_hold, "PLAYWRITER_BROWSER_PATH=" + wrapper.string(), "node", launcher.string(), "start"}, adopt_workspace, {}, 180000);
            if (!adopted.started || adopted.exit_code != 0) failures.push_back("start with PLAYWRITER_BROWSER_PATH failed: " + adopted.err.substr(0, 300));
            const std::string calls_text = read_text(calls);
            const std::string adopt_status = status_of(launcher, sandbox, adopt_workspace);
            long long browser_pid = first_number(adopt_status, "\"browserPid\":\\s*([0-9]+)");
            if (browser_pid == 0) browser_pid = first_number(adopt_status, "\"browser\":\\s*\\{\\s*\"pid\":\\s*([0-9]+)");
            roots.push_back(own(browser_pid));
            const std::vector<std::string> command = browser_pid > 0 ? proc::command_of(browser_pid) : std::vector<std::string>{};
            std::string cmdline;
            for (const std::string& part : command) {
                if (!cmdline.empty()) cmdline += ' ';
                cmdline += part;
            }
            const bool command_read = !cmdline.empty();
            const bool wrapper_called = calls_text.find("wrapper") != std::string::npos;
            const bool swiftshader = cmdline.find("--use-angle=swiftshader") != std::string::npos;
            summary << "; outside browser pid " << outside_pid << " became project browser pid " << browser_pid << ", wrapper called " << (wrapper_called ? "true" : "false") << ", command line read " << (command_read ? "true" : "false") << " (" << command.size() << " elements, " << cmdline.size() << " chars), SwiftShader flags " << (swiftshader ? "true" : "false");
            const std::string gate_log = read_text(adopt_workspace / ".playwriter" / "gate.log");
            if (wrapper_called) failures.push_back("a running browser started outside the launcher was restarted through PLAYWRITER_BROWSER_PATH; it must be adopted and the fingerprint difference logged");
            if (browser_pid != outside_pid) failures.push_back("the browser started outside the launcher is not the project browser after the start (project browser pid " + std::to_string(browser_pid) + ")");
            if (gate_log.find("the running browser is kept") == std::string::npos) failures.push_back("the adopted browser's fingerprint difference was not logged in the gate log");
            if (!command_read) failures.push_back("the project browser's command line could not be read on this platform");
        }
    }

    teardown.run = nullptr;
    stop_everything();
    result.summary = summary.str();
    return result;
}

}
#else

namespace gm::tool {

CheckResult check_browser_first_open(const std::string&) {
    CheckResult result;
    result.summary = "skipped: POSIX-only check, runs on Linux and macOS";
    return result;
}

}
#endif
