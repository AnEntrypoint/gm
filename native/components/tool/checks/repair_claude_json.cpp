#include "gm/tool.hpp"
#include "support.hpp"
#if !defined(_WIN32)

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

namespace gm::tool {
namespace fs = std::filesystem;

namespace {

std::optional<fs::path> repair_script(const std::string& binary) {
    std::error_code ec;
    for (fs::path dir = fs::current_path(ec); !ec && !dir.empty(); dir = dir.parent_path()) {
        if (fs::exists(dir / "tools" / "repair-claude-json.py", ec)) return dir / "tools" / "repair-claude-json.py";
        if (dir == dir.root_path()) break;
    }
    for (fs::path dir = fs::path(binary).parent_path(); !dir.empty(); dir = dir.parent_path()) {
        if (fs::exists(dir / "tools" / "repair-claude-json.py", ec)) return dir / "tools" / "repair-claude-json.py";
        if (dir == dir.root_path()) break;
    }
    return std::nullopt;
}

std::string run_repair(const fs::path& script, const fs::path& config, const std::string& want) {
    return proc::run({"python3", script.string(), config.string(), want}, config.parent_path(), {}, 60000).out;
}

std::string slurp(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

}

CheckResult check_repair_claude_json(const std::string& binary) {
    CheckResult result;
    const auto script = repair_script(binary);
    if (!script) {
        result.failures.push_back("tools/repair-claude-json.py not found from the working directory or the binary");
        return result;
    }
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path sandbox = fs::temp_directory_path() / ("gm-repair-claude-" + std::to_string(stamp % 1000000));
    std::error_code ec;
    fs::create_directories(sandbox, ec);
    const fs::path want = fs::canonical(binary, ec);
    const fs::path config = sandbox / ".claude.json";
    {
        std::ofstream(config) << R"({"mcpServers":{"gm":{"command":"/nonexistent/gm-repair/gm","args":["serve"]}}})";
        const std::string out = run_repair(*script, config, want.string());
        if (out.find("repointing it at " + want.string() + " serve") == std::string::npos) result.failures.push_back("a stale command was not reported as repointed: " + out.substr(0, 300));
        const std::string after = slurp(config);
        if (after.find("\"command\": \"" + want.string() + "\"") == std::string::npos || after.find("/nonexistent/gm-repair/gm") != std::string::npos) result.failures.push_back("the stale command was not rewritten to this install: " + after.substr(0, 300));
        if (after.find("\"serve\"") == std::string::npos) result.failures.push_back("the repaired entry lost its serve argument: " + after.substr(0, 300));
    }
    {
        const std::string before = slurp(config);
        const std::string out = run_repair(*script, config, want.string());
        if (out.find("already runs") == std::string::npos) result.failures.push_back("a current entry was not reported as already running: " + out.substr(0, 300));
        if (slurp(config) != before) result.failures.push_back("a current entry was rewritten");
    }
    {
        std::ofstream(config) << R"({"mcpServers":{"other":{"command":"x"}}})";
        const std::string out = run_repair(*script, config, want.string());
        if (out.find("has no mcpServers.gm") == std::string::npos) result.failures.push_back("a config without an mcpServers.gm entry was not reported: " + out.substr(0, 300));
    }
    {
        const std::string out = run_repair(*script, sandbox / "absent.json", want.string());
        if (out.find("mcpServers.gm is not repaired") == std::string::npos) result.failures.push_back("a missing config was not reported: " + out.substr(0, 300));
    }
    fs::remove_all(sandbox, ec);
    if (result.failures.empty()) result.summary = "tools/repair-claude-json.py repoints a stale mcpServers.gm command at this install, leaves a current entry unchanged, and reports a missing entry or file";
    return result;
}

}
#else

namespace gm::tool {

CheckResult check_repair_claude_json(const std::string&) {
    CheckResult result;
    result.summary = "skipped: POSIX-only check, runs on Linux and macOS";
    return result;
}

}
#endif
