#include "gm/tool.hpp"
#include "support.hpp"
#if !defined(_WIN32)

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace gm::tool {
namespace fs = std::filesystem;

namespace {

proc::Outcome git(const fs::path& dir, const std::vector<std::string>& args, const std::vector<std::pair<std::string, std::string>>& env = {}) {
    std::vector<std::string> argv{"env"};
    for (const auto& [key, value] : env) argv.push_back(key + "=" + value);
    argv.push_back("git");
    argv.insert(argv.end(), args.begin(), args.end());
    return proc::run(argv, dir, {}, 60000);
}

std::string line(const proc::Outcome& outcome) {
    std::string text = outcome.out;
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    return text;
}

void put(const fs::path& file, const std::string& text) {
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary);
    out << text;
}

}

CheckResult check_pre_push_gate(const std::string& binary) {
    CheckResult result;
    const fs::path tool = fs::path(binary).parent_path().parent_path() / "tool" / "gm-tool";
    const auto top = git_output(fs::current_path(), {"rev-parse", "--show-toplevel"});
    std::string top_text = top.value_or(fs::current_path().string());
    while (!top_text.empty() && (top_text.back() == '\n' || top_text.back() == '\r')) top_text.pop_back();
    const fs::path hook = fs::path(top_text) / ".githooks" / "pre-push";
    if (!fs::exists(tool) || !fs::exists(hook)) {
        result.failures.push_back("no gm-tool next to " + binary + " or no hook at " + hook.string());
        return result;
    }
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path sandbox = fs::temp_directory_path() / ("gm-pre-push-check-" + std::to_string(stamp % 1000000));
    const fs::path remote = sandbox / "remote.git";
    const fs::path work = sandbox / "work";
    std::error_code ec;
    fs::create_directories(sandbox, ec);
    git(sandbox, {"init", "--bare", "-q", "remote.git"});
    git(remote, {"symbolic-ref", "HEAD", "refs/heads/main"});
    git(sandbox, {"clone", "-q", "remote.git", "work"});
    git(work, {"symbolic-ref", "HEAD", "refs/heads/main"});
    git(work, {"config", "user.name", "another-agent"});
    git(work, {"config", "user.email", "another-agent@example.invalid"});
    put(work / ".gitignore", "build/\n");
    put(work / "a.txt", "one\n");
    put(work / ".githooks" / "pre-push", read_text(hook));
    fs::permissions(work / ".githooks" / "pre-push", fs::perms::owner_all, ec);
    git(work, {"add", "-A"});
    git(work, {"commit", "-q", "-m", "seed"});
    git(work, {"push", "-q", "-u", "origin", "main"});
    git(work, {"config", "core.hooksPath", ".githooks"});
    auto remote_head = [&] { return line(git(remote, {"rev-parse", "main"})); };
    const fs::path fake_bin = sandbox / "fake-gh";
    const fs::path replies = sandbox / "gh-replies";
    fs::create_directories(replies, ec);
    put(fake_bin / "gh", "#!/bin/sh\n[ -f '" + (replies / "unreachable").string() + "' ] && { echo 'dial tcp: i/o timeout' >&2; exit 1; }\ncase \"$1 $2\" in\n'run list') while [ $# -gt 0 ]; do [ \"$1\" = --commit ] && sha=$2; shift; done; f='" + replies.string() + "'/runs-$sha; if [ -f \"$f\" ]; then cat \"$f\"; else echo '[]'; fi;;\n'run view') cat '" + replies.string() + "'/jobs-$3;;\n*) exit 2;;\nesac\n");
    fs::permissions(fake_bin / "gh", fs::perms::owner_all, ec);
    const char* inherited_path = std::getenv("PATH");
    const std::vector<std::pair<std::string, std::string>> env{{"GM_TOOL", tool.string()}, {"PATH", fake_bin.string() + ":" + (inherited_path == nullptr ? "" : inherited_path)}};
    auto expect = [&](bool condition, const std::string& what) {
        if (!condition) result.failures.push_back(what);
    };
    const std::string seeded = remote_head();

    put(work / "a.txt", "two\n");
    git(work, {"commit", "-q", "-am", "work from another agent"});
    const std::string second = line(git(work, {"rev-parse", "HEAD"}));
    auto refused = git(work, {"push", "origin", "main"}, env);
    expect(refused.exit_code != 0 && remote_head() == seeded, "a plain git push with no Phase B marker reached the remote");
    expect(refused.err.find("ship --push") != std::string::npos && refused.err.find("another-agent") != std::string::npos && refused.err.find(second.substr(0, 12)) != std::string::npos,
           "the refusal does not name the commit, its author and gm-tool ship --push: " + refused.err.substr(0, 400));

    const std::string tree = line(git(work, {"rev-parse", "HEAD^{tree}"}));
    put(work / "build" / "release" / "phase-b.pass", second + "\n" + tree + "\n");
    const auto allowed = git(work, {"push", "origin", "main"}, env);
    expect(allowed.exit_code == 0 && remote_head() == second, "a push of the tree a Phase B marker names was refused: " + allowed.err.substr(0, 300));

    put(work / "a.txt", "three\n");
    git(work, {"commit", "-q", "-am", "after the marker"});
    const auto stale = git(work, {"push", "origin", "main"}, env);
    expect(stale.exit_code != 0 && remote_head() == second, "a marker of an earlier tree let a newer commit through");

    git(work, {"branch", "topic"});
    const auto topic = git(work, {"push", "origin", "topic"}, env);
    expect(topic.exit_code == 0, "a branch other than main was held by the hook: " + topic.err.substr(0, 300));

    const auto removed = git(work, {"push", "origin", "--delete", "main"}, env);
    expect(removed.exit_code != 0 && remote_head() == second, "deleting main through the hook was not refused");

    const std::string third = line(git(work, {"rev-parse", "HEAD"}));
    auto run_json = [](const std::string& id, const std::string& sha, const std::string& status, const std::string& conclusion) {
        return "{\"databaseId\":" + id + ",\"headSha\":\"" + sha + "\",\"status\":\"" + status + "\",\"conclusion\":\"" + conclusion + "\"}";
    };
    auto job_json = [](const std::string& name, const std::string& conclusion) {
        return "{\"name\":\"" + name + "\",\"status\":\"completed\",\"conclusion\":\"" + conclusion + "\"}";
    };
    auto jobs_json = [](const std::string& jobs) { return "{\"jobs\":[" + jobs + "]}"; };
    const std::string green_run = run_json("51000000001", third, "completed", "success");
    const std::string green_jobs = jobs_json(job_json("build", "success") + "," + job_json("gate", "success"));
    struct HostedCase {
        std::string label;
        std::string runs;
        std::string jobs;
        std::string reason;
    };
    const std::vector<HostedCase> refusals{
        {"missing run", "[]", green_jobs, "no hosted ship run"},
        {"run of another commit", "[" + run_json("51000000001", second, "completed", "success") + "]", green_jobs, "no hosted ship run"},
        {"running run", "[" + run_json("51000000001", third, "in_progress", "") + "]", green_jobs, "is in_progress"},
        {"red run", "[" + run_json("51000000001", third, "completed", "failure") + "]", green_jobs, "is failure"},
        {"newer red run beside a green one", "[" + green_run + "," + run_json("51000000002", third, "completed", "failure") + "]", green_jobs, "51000000002 is failure"},
        {"skipped job in a green run", "[" + green_run + "]", jobs_json(job_json("build", "success") + "," + job_json("asan", "skipped") + "," + job_json("gate", "success")), "job asan"},
        {"green run without the gate job", "[" + green_run + "]", jobs_json(job_json("build", "success")), "has no job gate"},
        {"reply that is not JSON", "gh is confused", green_jobs, "did not answer JSON"},
    };
    for (const HostedCase& hosted : refusals) {
        put(replies / ("runs-" + third), hosted.runs);
        put(replies / "jobs-51000000001", hosted.jobs);
        const auto held = git(work, {"push", "origin", "main"}, env);
        expect(held.exit_code != 0 && remote_head() == second, hosted.label + ": the push reached the remote");
        expect(held.err.find(hosted.reason) != std::string::npos, hosted.label + ": the refusal does not say '" + hosted.reason + "': " + held.err.substr(0, 500));
    }
    put(replies / ("runs-" + third), "[" + green_run + "]");
    put(replies / "jobs-51000000001", green_jobs);
    put(replies / "unreachable", "");
    const auto unreachable = git(work, {"push", "origin", "main"}, env);
    expect(unreachable.exit_code != 0 && remote_head() == second && unreachable.err.find("could not be read") != std::string::npos, "an unreachable GitHub did not refuse the push: " + unreachable.err.substr(0, 500));
    fs::remove(replies / "unreachable", ec);
    const auto hosted_green = git(work, {"push", "origin", "main"}, env);
    expect(hosted_green.exit_code == 0 && remote_head() == third, "a commit whose hosted ship run is green in every job was refused: " + hosted_green.err.substr(0, 500));

    fs::remove_all(sandbox, ec);
    result.summary = "a plain git push of main with no Phase B marker for its tree is refused naming the commit, its author and gm-tool ship --push; a marked tree, and a branch other than main, go through; a stale marker and a delete of main are refused; without a marker, a hosted ship run that is green in every job for the exact commit lets main through, and a missing, other-commit, running, red, superseded, skipped-job, gateless, unreadable or unreachable run is refused with its reason";
    return result;
}

}
#else

namespace gm::tool {

CheckResult check_pre_push_gate(const std::string&) {
    CheckResult result;
    result.summary = "skipped: POSIX-only check, runs on Linux and macOS";
    return result;
}

}
#endif
