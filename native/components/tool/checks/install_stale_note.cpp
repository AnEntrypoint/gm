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

std::string claude_config(const std::string& command) {
    return "{\"mcpServers\":{\"gm\":{\"command\":\"" + command + "\",\"args\":[\"serve\"]}}}\n";
}

std::string install_note(const std::string& binary, const fs::path& home) {
    const auto reply = proc::run({"env", "HOME=" + home.string(), binary, "install"}, home, {}, 60000);
    return reply.out;
}

}

CheckResult check_install_stale_note(const std::string& binary) {
    CheckResult result;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path sandbox = fs::temp_directory_path() / ("gm-install-stale-" + std::to_string(stamp % 1000000));
    std::error_code ec;
    fs::create_directories(sandbox / "stale", ec);
    fs::create_directories(sandbox / "fresh", ec);
    const fs::path self = fs::canonical(binary, ec);
    {
        std::ofstream(sandbox / "stale" / ".claude.json") << claude_config("/nonexistent/gm-install-stale/gm");
        const std::string stale = install_note(binary, sandbox / "stale");
        if (stale.find("note: ") == std::string::npos || stale.find("is missing or is not this install") == std::string::npos) {
            result.failures.push_back("gm install did not note a stale mcpServers.gm entry: " + stale.substr(0, 400));
        }
        if (stale.find("/nonexistent/gm-install-stale/gm") == std::string::npos) {
            result.failures.push_back("the stale note does not name the command it found: " + stale.substr(0, 400));
        }
    }
    {
        std::ofstream(sandbox / "fresh" / ".claude.json") << claude_config(self.string());
        const std::string fresh = install_note(binary, sandbox / "fresh");
        if (fresh.find("is missing or is not this install") != std::string::npos) {
            result.failures.push_back("gm install noted a current mcpServers.gm entry as stale: " + fresh.substr(0, 400));
        }
    }
    fs::remove_all(sandbox, ec);
    if (result.failures.empty()) result.summary = "gm install notes a stale mcpServers.gm entry, naming its command, and stays quiet for an entry that runs this install";
    return result;
}

}
#else

namespace gm::tool {

CheckResult check_install_stale_note(const std::string&) {
    CheckResult result;
    result.summary = "skipped: POSIX-only check, runs on Linux and macOS";
    return result;
}

}
#endif
