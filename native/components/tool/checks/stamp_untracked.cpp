#include "gm/tool.hpp"
#include "support.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace gm::tool {
namespace fs = std::filesystem;

namespace {

void put_file(const fs::path& file, const std::string& text) {
    std::ofstream out(file, std::ios::binary);
    out << text;
}

std::string build_state(const fs::path& root, const fs::path& script) {
    const fs::path output = root / "gmnew_build_info.hpp";
    std::error_code ec;
    fs::remove(output, ec);
    const auto ran = proc::run({"cmake", "-DSOURCE_DIR=" + root.string(), "-DOUTPUT=" + output.string(), "-P", script.string()}, root, {}, 120000);
    if (!ran.started || ran.exit_code != 0) return "cmake failed: " + ran.err.substr(0, 200);
    const std::string text = read_text(output);
    const auto at = text.find("kBuildState = \"");
    if (at == std::string::npos) return "no kBuildState in the stamp";
    const auto start = at + std::string("kBuildState = \"").size();
    return text.substr(start, text.find('"', start) - start);
}

}

CheckResult check_stamp_untracked(const std::string& binary) {
    CheckResult result;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path sandbox = fs::temp_directory_path() / ("gm-stamp-untracked-" + std::to_string(stamp % 1000000));
    const fs::path repo = sandbox / "repo";
    const fs::path script = repo / "cmake" / "gmnew_stamp.cmake";
    std::error_code ec;
    fs::create_directories(repo / "cmake", ec);
    fs::create_directories(repo / "native", ec);
    fs::create_directories(repo / "defaults", ec);
    const auto top = gm::tool::git_output(fs::current_path(), {"rev-parse", "--show-toplevel"});
    std::string root_text = top ? *top : std::string();
    while (!root_text.empty() && (root_text.back() == '\n' || root_text.back() == '\r')) root_text.pop_back();
    const fs::path source = (root_text.empty() ? fs::current_path() : fs::path(root_text)) / "cmake" / "gmnew_stamp.cmake";
    if (!fs::exists(source)) {
        result.failures.push_back("the stamp script is not at " + source.string() + "; run the check from a build of the checkout");
        fs::remove_all(sandbox, ec);
        return result;
    }
    fs::copy_file(source, script, fs::copy_options::overwrite_existing, ec);
    put_file(repo / "native" / "a.cc", "int a = 1;\n");
    put_file(repo / "defaults" / "d.txt", "d\n");
    put_file(repo / "README.md", "readme\n");
    proc::run({"git", "init", "-q", "-b", "main", repo.string()}, sandbox, {}, 30000);
    proc::run({"git", "-C", repo.string(), "add", "-A"}, sandbox, {}, 30000);
    proc::run({"git", "-C", repo.string(), "-c", "user.name=lanmower", "-c", "user.email=lanmower@users.noreply.github.com", "commit", "-q", "-m", "seed"}, sandbox, {}, 30000);

    const std::string clean = build_state(repo, script);
    if (clean != "clean") result.failures.push_back("a clean tree reads as \"" + clean + "\"");
    put_file(repo / "stray.txt", "outside the source paths\n");
    const std::string stray = build_state(repo, script);
    if (stray != "clean") result.failures.push_back("an untracked file outside native and defaults made the build \"" + stray + "\" (stamp must stay clean)");
    put_file(repo / "native" / "new.cc", "int b = 2;\n");
    const std::string under = build_state(repo, script);
    if (under != "dirty") result.failures.push_back("an untracked file under native made the build \"" + under + "\" (it must be dirty)");
    fs::remove_all(sandbox, ec);
    if (result.failures.empty()) result.summary = "the build stamp reads clean with a stray untracked file outside native and defaults, and dirty with one under native";
    return result;
}

}
