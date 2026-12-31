#include "gm/proc.hpp"
#include "gm/tool.hpp"
#include "support.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

namespace gm::tool {

CheckResult check_playwriter_modules_kept([[maybe_unused]] const std::string& binary) {
    CheckResult result;
#if defined(_WIN32)
    result.summary = "skipped (not on this platform: the failing build is staged with a POSIX git stub)";
    return result;
#else
    namespace fs = std::filesystem;
    const fs::path host = fs::path(binary).parent_path();
    const fs::path build = host.parent_path().parent_path().parent_path();
    const fs::path repo = support::checkout_root();
    if (repo.empty()) {
        result.failures.push_back("run from the checkout: no skills/gm/SKILL.md in the working directory or its parents");
        return result;
    }
    const fs::path scratch = support::fresh_sandbox("playwriter-modules-kept");
    const fs::path home = scratch / "home";
    const fs::path pw = home / ".gmnew" / "pw";
    const fs::path cached = pw / "modules" / "0123456789abcdef" / "node_modules" / "marker";
    const fs::path junk = pw / "versions" / "legacy-1" / "modules" / "0123456789abcdef" / "node_modules";
    const fs::path old_install = pw / "versions" / "legacy" / "bin" / "playwriter-project";
    std::error_code ec;
    for (const fs::path& file : {cached, junk / "marker", old_install}) {
        fs::create_directories(file.parent_path(), ec);
        std::ofstream(file) << "kept\n";
    }
    fs::create_directories(scratch / "bin", ec);
    support::write_script(scratch / "bin" / "git", "#!/bin/sh\nexit 1\n");
    fs::permissions(scratch / "bin" / "git", fs::perms::owner_all, ec);
    const char* path = std::getenv("PATH");
    const std::vector<std::string> install{"env", "-u", "GMNEW_PLAYWRITER_SOURCE", "HOME=" + home.string(),
                                           "PATH=" + (scratch / "bin").string() + ":" + (path == nullptr ? "" : path),
                                           (host / "gm").string(), "install", "--local", build.string(), "--source", repo.string()};
    const auto run = proc::run(install, repo, {}, 600000);
    const std::string said = run.out + run.err;
    if (!run.started || run.exit_code == 0 || said.find("clone") == std::string::npos)
        result.failures.push_back("the install did not reach the failing playwriter clone: " + support::failure_text(run));
    if (!fs::exists(cached, ec)) result.failures.push_back("the node_modules cache was moved out of pw/modules");
    if (fs::exists(pw / "versions" / "legacy-1", ec)) result.failures.push_back("a version holding only a moved cache was kept");
    if (!fs::exists(old_install, ec)) result.failures.push_back("a version holding an old install was removed");
    int versions = 0;
    for (fs::directory_iterator entry(pw / "versions", ec), end; !ec && entry != end; entry.increment(ec)) ++versions;
    if (versions != 1) result.failures.push_back("pw/versions holds " + std::to_string(versions) + " entries, not the 1 old install");
    fs::remove_all(scratch, ec);
    result.summary = "a failed playwriter build leaves the node_modules cache in place and removes versions that only held a moved cache";
    return result;
#endif
}

}
