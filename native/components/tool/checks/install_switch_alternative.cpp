#include "gm/proc.hpp"
#include "gm/tool.hpp"
#include "support.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace gm::tool {
namespace {

namespace fs = std::filesystem;

constexpr long long kRunLimitMs = 600000;
constexpr const char* kAlternative = "alt-complete";

std::string bytes_of(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void stage_probe_build(const fs::path& host, const fs::path& local) {
    const fs::path target = local / "native" / "components" / "host";
    fs::create_directories(target);
    fs::copy_file(host / "gm", target / "gm", fs::copy_options::overwrite_existing);
    fs::copy_file(host / "gm-core", target / "gm-core", fs::copy_options::overwrite_existing);
    fs::copy(host / "skills", target / "skills", fs::copy_options::recursive | fs::copy_options::overwrite_existing);
    for (const char* name : {"gm", "gm-core"}) {
        std::ofstream out(target / name, std::ios::binary | std::ios::app);
        out << "gm-alternative-probe";
    }
}

}

CheckResult check_install_switch_alternative(const std::string& binary) {
    CheckResult result;
#if defined(_WIN32)
    result.summary = "skipped (not on this platform: the switch is witnessed through a POSIX symlink)";
    return result;
#else
    const fs::path host = fs::path(binary).parent_path();
    const fs::path build = host.parent_path().parent_path().parent_path();
    fs::path repo;
    for (fs::path dir = fs::current_path();; dir = dir.parent_path()) {
        std::error_code exists_ec;
        if (fs::exists(dir / "skills" / "gm" / "SKILL.md", exists_ec)) {
            repo = dir;
            break;
        }
        if (dir == dir.parent_path()) break;
    }
    if (repo.empty()) {
        result.failures.push_back("run from the checkout: no skills/gm/SKILL.md in the working directory or its parents");
        return result;
    }
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path scratch = fs::temp_directory_path() / ("gm-install-switch-alternative-" + std::to_string(stamp));
    const fs::path home = scratch / "home";
    const fs::path root = home / ".gmnew";
    const fs::path current = root / "current";
    const fs::path second = scratch / "second";
    std::error_code ec;
    fs::create_directories(home, ec);
    const std::vector<std::string> install = support::install_argv(home, host / "gm", build, repo);
    const auto first = proc::run(install, repo, {}, kRunLimitMs);
    if (!first.started || first.exit_code != 0) {
        result.failures.push_back("the first gm install --local failed: " + support::failure_text(first));
        fs::remove_all(scratch, ec);
        return result;
    }
    const std::string version = fs::read_symlink(current, ec).filename().string();
    if (version.empty()) {
        result.failures.push_back("after the first install current is not a link to a version");
        fs::remove_all(scratch, ec);
        return result;
    }
    fs::copy(root / "versions" / version, root / "versions" / kAlternative, fs::copy_options::recursive, ec);
    if (ec) {
        result.failures.push_back("could not make the alternative complete version: " + ec.message());
        fs::remove_all(scratch, ec);
        return result;
    }
    const std::string before = bytes_of(current / "gm");

    stage_probe_build(host, second);
    std::atomic<bool> watching{true};
    std::atomic<long> missing{0};
    std::atomic<long> polls{0};
    std::thread watcher([&] {
        while (watching.load()) {
            std::error_code watch_ec;
            if (!fs::is_directory(current, watch_ec)) missing.fetch_add(1);
            polls.fetch_add(1);
            std::this_thread::yield();
        }
    });
    const auto reinstalled = proc::run(support::install_argv(home, host / "gm", second, repo), repo, {}, kRunLimitMs);
    watching.store(false);
    watcher.join();

    if (!reinstalled.started || reinstalled.exit_code != 0) result.failures.push_back("the reinstall with a complete alternative failed: " + support::failure_text(reinstalled));
    if (missing.load() != 0) result.failures.push_back("current reached no version directory " + std::to_string(missing.load()) + " time(s) of " + std::to_string(polls.load()) + " polls while a complete alternative version existed");
    const std::string landed = fs::read_symlink(current, ec).filename().string();
    if (landed != version) result.failures.push_back("current does not name " + version + " after the reinstall (it names " + landed + ")");
    if (!fs::is_regular_file(current / "gm", ec)) {
        result.failures.push_back("current does not reach a complete gm after the reinstall");
    } else if (bytes_of(current / "gm") == before) {
        result.failures.push_back("the reinstall with different bytes kept the old gm");
    } else if (bytes_of(current / "gm") != bytes_of(second / "native" / "components" / "host" / "gm")) {
        result.failures.push_back("current does not hold the reinstalled gm");
    }
    if (!fs::is_directory(root / "versions" / kAlternative, ec)) result.failures.push_back("the complete alternative version was removed by the switch");

    fs::remove_all(scratch, ec);
    if (result.failures.empty()) {
        result.summary = "a reinstall over a version name with different bytes, while a complete alternative version exists, keeps current reaching a version directory on every poll (" + std::to_string(polls.load()) + " polls) and leaves current on " + version + " with the new gm";
    }
    return result;
#endif
}

}
