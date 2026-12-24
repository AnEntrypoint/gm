#include "gm/tool.hpp"
#include "support.hpp"

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace gm::tool {
using namespace support;

#if defined(__linux__)
namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

std::string chromium_binary() {
    if (const char* given = std::getenv("PLAYWRITER_BROWSER_PATH"); given && fs::exists(given)) return given;
    for (const char* candidate : {"/opt/google/chrome/chrome", "/usr/lib/chromium/chromium.real"}) {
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

constexpr std::int64_t kCallMs = 100000;
constexpr std::int64_t kLeftBehindMs = 3000;
constexpr const char* kStallMs = "10000";

const std::string kBrowser = R"sh(#!/bin/sh
mode=$(cat "MODE_FILE")
echo "$mode $$" >> "STARTS_FILE"
for arg in "$@"; do case "$arg" in --user-data-dir=*) profile=${arg#*=} ;; esac; done
if [ "$mode" = stuck ]; then
  mkdir -p "$profile"
  ln -sfn "$(hostname)-$$" "$profile/SingletonLock"
  sleep 900
  exit 0
fi
if [ "$mode" = slow ]; then
  end=$(($(date +%s) + 40))
  while [ "$(date +%s)" -lt "$end" ]; do :; done
fi
exec "REAL_BROWSER" "$@"
)sh";

std::string in_browser(Session& session, const std::string& mark, std::int64_t timeout_ms = kCallMs) {
    const std::string body = "return await gm.playwriter_execute({ code: " + json::quote("return '" + mark + "';") + " });";
    return json::dump(envelope_of(session.rpc("tools/call", json::Object{{"name", "run_code"}, {"arguments", json::Object{{"format", "esm"}, {"timeoutMs", timeout_ms}, {"body", body}}}})));
}

long long last_start(const fs::path& starts, const std::string& mode) {
    std::istringstream lines(read_text(starts));
    std::string name;
    long long pid = 0;
    long long found = 0;
    while (lines >> name >> pid) {
        if (name == mode) found = pid;
    }
    return found;
}

long long last_gate(const fs::path& workspace) {
    const std::string log = read_text(workspace / ".playwriter" / "gate.log");
    const std::regex started("gate pid=([0-9]+)");
    long long found = 0;
    for (auto it = std::sregex_iterator(log.begin(), log.end(), started); it != std::sregex_iterator(); ++it) found = std::stoll((*it)[1].str());
    return found;
}

}
#endif

CheckResult check_browser_slow_start([[maybe_unused]] const std::string& binary) {
    CheckResult result;
#if !defined(__linux__)
    result.summary = "skipped (not on this platform: the launcher reads a start's progress from /proc)";
    return result;
#else
    const auto expect = [&result](bool condition, const std::string& text) {
        if (!condition) result.failures.push_back(text);
    };
    const std::string chromium = chromium_binary();
    const char* real_home = std::getenv("HOME");
    const fs::path installed = fs::path(real_home == nullptr ? "" : real_home) / ".gmnew" / "pw";
    std::error_code ec;
    expect(!chromium.empty(), "no Chromium: set PLAYWRITER_BROWSER_PATH, or put one on PATH");
    expect(fs::is_directory(installed, ec), "no installed playwriter package at " + installed.string() + "; this check reuses it and never installs one");
    if (!result.failures.empty()) return result;

    const fs::path scratch = fresh_sandbox("browser-slow-start");
    const fs::path mode = scratch / "mode";
    const fs::path starts = scratch / "starts";
    const fs::path browser = scratch / "browser";
    fs::create_directories(scratch / ".gmnew", ec);
    stage_playwriter(installed, scratch / ".gmnew" / "pw", ec);
    expect(!ec, "could not stage playwriter: " + ec.message());
    write_script(browser, replace_all(replace_all(replace_all(kBrowser, "MODE_FILE", mode.string()), "STARTS_FILE", starts.string()), "REAL_BROWSER", chromium));
    fs::permissions(browser, fs::perms::owner_all, fs::perm_options::replace, ec);
    const auto set_mode = [&mode](const std::string& name) { std::ofstream(mode) << name << "\n"; };
    const std::vector<std::pair<std::string, std::string>> env{{"PLAYWRITER_BROWSER_PATH", browser.string()}, {"PLAYWRITER_NO_SANDBOX", "1"}, {"PLAYWRITER_START_STALL_MS", kStallMs}};

    {
        const fs::path workspace = scratch / "slow";
        fs::create_directories(workspace, ec);
        set_mode("slow");
        Session session(binary, workspace, scratch, 300000, false, {}, env);
        connect(session);
        const auto began = Clock::now();
        const std::string reply = in_browser(session, "SLOW-OK");
        const auto took = std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - began).count();
        expect(contains(reply, "[return value] SLOW-OK"), "a browser that worked for 40 s before it opened its port was given up after " + std::to_string(took) + " s: " + reply.substr(0, 700));
        session.stop();
    }
    {
        const fs::path workspace = scratch / "stuck";
        fs::create_directories(workspace, ec);
        set_mode("stuck");
        Session session(binary, workspace, scratch, 300000, false, {}, env);
        connect(session);
        const std::string reply = in_browser(session, "NEVER");
        const long long stuck = last_start(starts, "stuck");
        expect(stuck > 0, "the stuck browser was never started: " + reply.substr(0, 400));
        expect(contains(reply, "made no progress") && contains(reply, "the profile is free") && contains(reply, "call again"), "the reply does not say what happened and what to do: " + reply.substr(0, 900));
        expect(stuck == 0 || has_exited(stuck), "the browser gm gave up on still runs as pid " + std::to_string(stuck));
        set_mode("real");
        const std::string again = in_browser(session, "AGAIN-OK");
        expect(contains(again, "[return value] AGAIN-OK"), "the call after a given-up start failed: " + again.substr(0, 700));
        session.stop();
    }
    {
        const fs::path workspace = scratch / "left";
        fs::create_directories(workspace, ec);
        set_mode("stuck");
        const long long before = last_start(starts, "stuck");
        Session session(binary, workspace, scratch, 300000, false, {}, env);
        connect(session);
        in_browser(session, "NEVER", kLeftBehindMs);
        const auto deadline = Clock::now() + std::chrono::seconds(20);
        while (last_start(starts, "stuck") == before && Clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        const long long left = last_start(starts, "stuck");
        const long long gate = last_gate(workspace);
        expect(left != before && gate > 0, "the third start did not begin");
        if (gate > 0) ::kill(static_cast<pid_t>(gate), SIGKILL);
        expect(left == before || !has_exited(left), "the half-started browser ended with its gate, so the case tests nothing");
        set_mode("real");
        std::string reply;
        for (int attempt = 0; attempt < 2 && !contains(reply, "[return value] LEFT-OK"); ++attempt) reply = in_browser(session, "LEFT-OK");
        expect(contains(reply, "[return value] LEFT-OK"), "a half-started browser of a dead gate still blocks the profile: " + reply.substr(0, 700));
        expect(left == before || has_exited(left), "the half-started browser of the dead gate still runs as pid " + std::to_string(left));
        session.stop();
    }
    const auto mine = [&scratch] { return process_tree(processes_mentioning(scratch.string())); };
    const auto deadline = Clock::now() + std::chrono::seconds(30);
    while (!mine().empty() && Clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(200));
    kill_processes(mine());
    fs::remove_all(scratch, ec);
    result.summary = "a browser that works for 40 s before it opens its port is waited for; one that makes no progress is stopped, its profile is freed, the reply says so and the next call works; a half-started browser of a dead gate no longer blocks the profile";
    return result;
#endif
}

}
