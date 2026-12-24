#include "gm/playwriter_pin.hpp"
#include "gm/tool.hpp"
#include "support.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <regex>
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

constexpr std::int64_t kCallMs = 180000;
constexpr int kUpdatersAtOnce = 3;
constexpr const char* kOldPin = "0ld0ld0";

std::string pin_in_use(const fs::path& pw) {
    std::error_code ec;
    return fs::read_symlink(pw / "current", ec).filename().string();
}

bool use_old_playwriter(const fs::path& pw, const fs::path& kept) {
    std::error_code ec;
    const fs::path old_version = pw / "versions" / kOldPin;
    fs::remove_all(old_version, ec);
    const auto copied = proc::run({"cp", "-a", kept.string(), old_version.string()}, pw, {}, 600000);
    fs::remove(pw / "current", ec);
    fs::create_directory_symlink(fs::path("versions") / kOldPin, pw / "current", ec);
    return copied.started && copied.exit_code == 0 && fs::exists(pw / "current" / "node_modules", ec);
}

}
#endif

CheckResult check_playwriter_own_pin([[maybe_unused]] const std::string& binary) {
    CheckResult result;
#if !defined(__linux__)
    result.summary = "skipped (not on this platform: the check stages an install on Linux)";
    return result;
#else
    const auto expect = [&result](bool condition, const std::string& text) {
        if (!condition) result.failures.push_back(text);
    };
    const std::string stamp = first_word(proc::run({binary, "--version"}, {}, {}, 30000).out);
    const fs::path repo = checkout_root();
    const char* real_home = std::getenv("HOME");
    const fs::path installed = fs::path(real_home == nullptr ? "" : real_home) / ".gmnew" / "pw";
    std::error_code ec;
    expect(!stamp.empty(), "the build reports no stamp");
    expect(!repo.empty(), "run from the checkout: no skills/gm/SKILL.md in the working directory or its parents");
    expect(fs::is_directory(installed, ec), "no installed playwriter package at " + installed.string() + "; this check reuses it and never installs one");
    if (!result.failures.empty()) return result;

    const fs::path scratch = fresh_sandbox("playwriter-own-pin");
    const fs::path install = scratch / ".gmnew";
    const fs::path pw = install / "pw";
    const fs::path build = install / "versions" / stamp;
    const fs::path pinned = pw / "versions" / kPlaywriterPin;
    const fs::path kept = scratch / "old-playwriter";
    const fs::path workspace = scratch / "ws";
    std::string error;
    expect(stage_build(build, fs::path(binary).parent_path(), repo, stamp, stamp, error), "could not stage the build: " + error);
    stage_playwriter(installed, pw, ec);
    expect(!ec, "could not stage playwriter: " + ec.message());
    expect(fs::is_directory(pinned, ec), "the installed playwriter has no version " + std::string(kPlaywriterPin));
    const auto copied = proc::run({"cp", "-a", pinned.string(), kept.string()}, scratch, {}, 600000);
    expect(copied.started && copied.exit_code == 0, "could not copy the playwriter: " + failure_text(copied));
    std::ofstream(kept / "gm-pin") << kOldPin << "\n";
    std::ofstream(kept / "bin" / "playwriter-project") << "console.error('gm-old-launcher-ran');\nprocess.exit(1);\n";
    fs::create_directory_symlink(fs::path("versions") / stamp, install / "current", ec);

    for (const std::string& pinned_state : {std::string("present"), std::string("deleted")}) {
        if (!result.failures.empty()) break;
        if (pinned_state == "deleted") fs::remove_all(pinned, ec);
        expect(use_old_playwriter(pw, kept), "could not put the older playwriter in place");
        long long gate = 0;
        Session session(std::vector<std::string>{"env", "GMNEW_AUTO_UPDATE=0", (install / "current" / "gm").string(), "serve", "--workspace", workspace.string(), "--run-dir",
                                                 (workspace / "runs" / pinned_state).string()},
                        workspace, scratch, 300000);
        expect(session.started(), "the relay did not start");
        if (result.failures.empty()) {
            connect(session);
            const std::string reply = json::dump(envelope_of(session.rpc("tools/call", json::Object{{"name", "run_code"}, {"arguments", json::Object{{"format", "esm"}, {"timeoutMs", kCallMs},
                {"body", "return await gm.playwriter_execute({ code: \"return 'OWN-PIN';\" });"}}}})));
            std::smatch found;
            if (std::regex_search(reply, found, std::regex("gate pid ([0-9]+)"))) gate = std::stoll(found[1].str());
            expect(contains(reply, "[return value] OWN-PIN"), "with its pinned playwriter " + pinned_state + " and pw/current naming another, the build did not launch its own: " + reply.substr(0, 500));
        }
        session.stop();
        const auto deadline = Clock::now() + std::chrono::seconds(30);
        while (gate > 0 && !has_exited(gate) && Clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (gate > 0 && !has_exited(gate)) kill_processes(process_tree({gate}));
        kill_processes(processes_mentioning(scratch.string()));
    }

    if (result.failures.empty()) {
        const fs::path manifest = scratch / "manifest.json";
        std::ofstream(manifest) << R"({"version":"ffff999-1","commit":"dddddddddddddddddddddddddddddddddddddddd","built":"2026-12-14T00:00:00Z","repo":"AnEntrypoint/gm","assets":{}})";
        const std::vector<std::string> update{"env", "HOME=" + scratch.string(), "GMNEW_UPDATE_URL=file://" + manifest.string(), (build / "gm").string(), "update"};
        expect(use_old_playwriter(pw, kept), "could not put the older playwriter in place");
        fs::create_directories(install / "versions" / "newer", ec);
        point(install, "newer");
        const auto replaced = proc::run(update, scratch, {}, 600000);
        expect(replaced.started, "the update of a replaced build did not start");
        expect(pin_in_use(pw) == kOldPin, "a build that is no longer the installed one moved pw/current to " + pin_in_use(pw));

        point(install, stamp);
        fs::remove_all(pinned, ec);
        expect(use_old_playwriter(pw, kept), "could not put the older playwriter in place");
        std::vector<proc::Outcome> outcomes(kUpdatersAtOnce);
        std::vector<std::thread> updaters;
        for (proc::Outcome& outcome : outcomes) updaters.emplace_back([&outcome, &update, &scratch] { outcome = proc::run(update, scratch, {}, 600000); });
        for (std::thread& updater : updaters) updater.join();
        std::string said;
        for (const proc::Outcome& outcome : outcomes) said += (outcome.out + outcome.err).substr(0, 500) + " | ";
        for (const proc::Outcome& outcome : outcomes)
            expect(outcome.started && !contains(outcome.out + outcome.err, "did not follow the pin"), "an update beside others did not follow the pin: " + (outcome.out + outcome.err).substr(0, 500));
        expect(pin_in_use(pw) == kPlaywriterPin, "after the installed build's updates pw/current names " + pin_in_use(pw) + "; they said: " + said);
        expect(fs::exists(pinned / "bin" / "playwriter-project", ec), "the pinned playwriter was not rebuilt");
    }
    fs::remove_all(scratch, ec);
    result.summary = "a build launches its own pinned playwriter while pw/current names another version, also when that version was deleted, a build that is no longer installed leaves pw/current alone, and " +
                     std::to_string(kUpdatersAtOnce) + " updates at once follow the pin without an error";
    return result;
#endif
}

}
