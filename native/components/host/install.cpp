#include "gm/playwriter_pin.hpp"
#include "gm/host/install.hpp"
#include "gm/file.hpp"

#include <algorithm>
#include <cstring>
#include <chrono>
#include <cstdlib>
#include <map>
#include <vector>
#include <fstream>
#include <iterator>
#include <utility>
#include <iostream>
#include <sstream>
#include <system_error>

#include "gm/host/child.hpp"
#include "gm/host/update.hpp"
#include "gm/json.hpp"
#include "gm/proc.hpp"

namespace gm::host {
namespace {

namespace fs = std::filesystem;
}

std::string exe_name(const std::string& name) {
#if defined(_WIN32)
    return name + ".exe";
#else
    return name;
#endif
}

std::optional<fs::path> install_root() {
#if defined(_WIN32)
    const char* home = std::getenv("USERPROFILE");
#else
    const char* home = std::getenv("HOME");
#endif
    if (home == nullptr || *home == '\0') return std::nullopt;
    return fs::path(home) / ".gmnew";
}

std::optional<std::map<std::string, std::string>> tree_bytes(const fs::path& root) {
    std::error_code ec;
    if (!fs::is_directory(root, ec)) return std::nullopt;
    std::map<std::string, std::string> files;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        files[it->path().lexically_relative(root).generic_string()] = gm::read_binary(it->path());
    }
    if (ec) return std::nullopt;
    return files;
}

bool same_tree(const fs::path& a, const fs::path& b) {
    const auto left = tree_bytes(a);
    const auto right = tree_bytes(b);
    return left && right && *left == *right;
}

std::optional<std::string> copy_tree(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    if (!fs::exists(from, ec)) return std::nullopt;
    fs::copy(from, to, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    if (ec) return "cannot copy " + from.string() + ": " + ec.message();
    return std::nullopt;
}

std::optional<std::string> refresh_tree(const fs::path& from, const fs::path& to) {
    if (!fs::is_directory(from) || same_tree(from, to)) return std::nullopt;
    std::error_code ec;
    fs::remove_all(to, ec);
    return copy_tree(from, to);
}

deoxidene::Result<std::string, std::string> build_version(const fs::path& exe) {
    const auto outcome = proc::run({exe.string(), "--version"}, {}, {}, 20000);
    if (!outcome.started || outcome.exit_code != 0) return deoxidene::Err<std::string>("cannot run " + exe.string() + " --version");
    std::istringstream words(outcome.out);
    std::string version;
    words >> version;
    if (version.empty() || version.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-") != std::string::npos)
        return deoxidene::Err<std::string>("unexpected build version from " + exe.string() + ": '" + version + "'");
    return version;
}

std::int64_t wall_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string linked_to(const fs::path& link) {
    std::error_code ec;
    if (!fs::is_symlink(link, ec)) return {};
    return fs::read_symlink(link, ec).filename().string();
}

int start_check(const fs::path& exe, const std::string& version) {
    const auto outcome = proc::run({exe.string(), "--version"}, {}, {}, 20000);
    if (!outcome.started || outcome.exit_code != 0 || outcome.out.find(version) == std::string::npos) {
        std::cerr << "gm: install: the installed " << exe.string() << " did not answer --version with " << version << "\n";
        return 1;
    }
    return 0;
}


std::optional<std::string> playwriter_step(const std::string& what, const std::vector<std::string>& argv, const fs::path& cwd, std::uint64_t timeout_ms,
                                           std::map<std::string, std::int64_t>& wall) {
    const std::int64_t began = wall_ms();
    const auto outcome = proc::run(argv, cwd, {}, timeout_ms);
    wall[what] = wall_ms() - began;
    if (!outcome.started || outcome.timed_out || outcome.exit_code != 0) {
        const std::string detail = outcome.timed_out ? std::string("timed out") : !outcome.started ? "could not start " + argv.front() : outcome.err.empty() ? outcome.out : outcome.err;
        return "playwriter " + what + " failed: " + detail.substr(0, 400);
    }
    return std::nullopt;
}

struct PlaywriterHook {
    const char* name;
    const char* file;
    const char* needle;
};

constexpr PlaywriterHook kPlaywriterHooks[] = {
    {"executor PLAYWRITER_CHROMIUM_ARGS", "node_modules/playwriter/dist/executor.js", "process.env.PLAYWRITER_CHROMIUM_ARGS"},
    {"executor chromiumLaunchArgs spread", "node_modules/playwriter/dist/executor.js", "...chromiumLaunchArgs(),"},
    {"executor displayStatus", "node_modules/playwriter/dist/executor.js", "function displayStatus("},
    {"executor quiet close warning", "node_modules/playwriter/dist/executor.js", "namedByCall"},
    {"launcher CHROMIUM_ARGS_VARIABLE", "bin/playwriter-project", "CHROMIUM_ARGS_VARIABLE"},
    {"launcher browser listing", "bin/playwriter-project", "lastBrowserLines"},
    {"launcher listing ignores the scan time", "bin/playwriter-project", "SCAN_TIME_PATTERN"},
    {"launcher fixed-wait hint", "bin/playwriter-project", "WAIT_HINT_MS"},
    {"launcher start reason", "bin/playwriter-project", "START_REASON_CHARS"},
    {"launcher sanitized 503 text", "bin/playwriter-project", "res.end(startReason(error.message))"},
    {"launcher blank-tab grace", "bin/playwriter-project", "BLANK_GRACE_MS"},
    {"launcher keeps the first gate's browser when its port is taken", "bin/playwriter-project", "keepBrowser: true"},
    {"launcher reads the browser's websocket address with the probe's client", "bin/playwriter-project", "gave no websocket address"},
    {"launcher hands an idle gate over to a newer launcher build", "bin/playwriter-project", "/__pwp/handoff"},
    {"launcher keeps the browser profile's caches under a limit", "bin/playwriter-project", "trimProfileCaches"},
    {"launcher keeps a browser that does not answer while it is alive", "bin/playwriter-project", "listed === null"},
    {"launcher restores the last session unless PLAYWRITER_RESTORE_SESSION is 0", "bin/playwriter-project", "PLAYWRITER_RESTORE_SESSION !== "},
    {"launcher falls back to an installed Chromium when PLAYWRITER_BROWSER_PATH is missing", "bin/playwriter-project", "does not exist; using an installed Chromium"},
    {"launcher starts a browser only after a closing one has exited, and reports ready only for one that stays up", "bin/playwriter-project", "START_ATTEMPTS"},
    {"launcher moves a browser or gate log past its size limit to .1", "bin/playwriter-project", "rotateLog"},
    {"launcher keeps a running browser when a caller computes another browser fingerprint", "bin/playwriter-project", "fingerprintNote"},
    {"launcher logs an adopted browser whose fingerprint differs, for any recorded or unrecorded browser", "bin/playwriter-project", "an unrecorded browser"},
    {"launcher records the configured browser path in its fingerprint, as an older launcher compares it", "bin/playwriter-project", "const browserFingerprint = () => [browserBinary(),"},
    {"launcher keeps a window the client does not own, so closing a client's last page does not exit the browser", "bin/playwriter-project", "keepAnchor"},
    {"launcher hands the gate over when its leases are idle, and only to a newer caller", "bin/playwriter-project", "HANDOVER_IDLE_MS"},
};

std::vector<std::string> playwriter_missing_hooks(const fs::path& dir) {
    std::map<std::string, std::string> sources;
    std::vector<std::string> missing;
    for (const PlaywriterHook& hook : kPlaywriterHooks) {
        if (!sources.count(hook.file)) {
            std::ifstream in(dir / hook.file);
            std::stringstream text;
            text << in.rdbuf();
            sources[hook.file] = text.str();
        }
        if (sources[hook.file].find(hook.needle) == std::string::npos) missing.push_back(std::string(hook.name) + " (" + hook.file + ")");
    }
    return missing;
}

bool only_launcher_missing(const std::vector<std::string>& missing) {
    const std::string tail = " (bin/playwriter-project)";
    return !missing.empty() && std::all_of(missing.begin(), missing.end(), [&](const std::string& name) { return name.size() >= tail.size() && name.compare(name.size() - tail.size(), tail.size(), tail) == 0; });
}

std::optional<std::string> apply_launcher_diffs(const fs::path& root, const fs::path& dir, std::map<std::string, std::int64_t>& wall) {
    std::vector<fs::path> diffs;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(root / "current" / "defaults" / "playwriter", ec)) {
        if (entry.path().extension() == ".diff") diffs.push_back(entry.path());
    }
    std::sort(diffs.begin(), diffs.end());
    for (const auto& diff : diffs) {
        if (auto error = playwriter_step("launcher patch " + diff.filename().string(), {"git", "-C", dir.string(), "apply", diff.string()}, dir, 120000, wall)) return error;
    }
    return std::nullopt;
}

std::optional<std::string> copy_playwriter_patches(const fs::path& root, const fs::path& dir) {
    const fs::path from = root / "current" / "defaults" / "playwriter";
    std::error_code ec;
    if (!fs::is_directory(from, ec)) return std::nullopt;
    fs::create_directories(dir / "patches", ec);
    for (const auto& entry : fs::directory_iterator(from, ec)) {
        if (entry.path().extension() != ".patch") continue;
        fs::copy_file(entry.path(), dir / "patches" / entry.path().filename(), fs::copy_options::overwrite_existing, ec);
        if (ec) return "cannot copy " + entry.path().string() + " into the playwriter patches: " + ec.message();
    }
    return std::nullopt;
}

#if defined(_WIN32)
std::optional<std::string> write_playwriter_shims(const fs::path& dir) {
    const fs::path bin = dir / "bin";
    std::ofstream cmd(bin / "playwriter.cmd", std::ios::binary | std::ios::trunc);
    cmd << "@node \"%~dp0..\\node_modules\\playwriter\\bin.js\" %*\r\n";
    std::ofstream sh(bin / "playwriter", std::ios::binary | std::ios::trunc);
    sh << "#!/bin/sh\nexec node \"$(dirname \"$0\")/../node_modules/playwriter/bin.js\" \"$@\"\n";
    if (!cmd || !sh) return "cannot write the playwriter shims in " + bin.string();
    return std::nullopt;
}
#endif

std::optional<std::string> link_playwriter_command(const fs::path& dir) {
#if defined(_WIN32)
    if (!fs::exists(dir / "node_modules" / "playwriter" / "bin.js")) return "playwriter's command is missing: " + (dir / "node_modules" / "playwriter" / "bin.js").string();
    return write_playwriter_shims(dir);
#else
    const fs::path target = dir / "node_modules" / "playwriter" / "bin.js";
    const fs::path link = dir / "bin" / "playwriter";
    std::error_code ec;
    if (!fs::exists(target, ec)) return "playwriter's command is missing: " + target.string();
    fs::remove(link, ec);
    ec.clear();
    fs::create_symlink(target, link, ec);
    if (ec) return "cannot link " + link.string() + " to " + target.string() + ": " + ec.message();
    return std::nullopt;
#endif
}

std::optional<std::string> playwriter_launch_probe(const fs::path& dir, const std::string& what, const std::vector<std::string>& argv) {
    const auto outcome = proc::run(argv, dir, {}, 60000);
    const bool unresolved = outcome.err.find("Cannot find module") != std::string::npos || outcome.err.find("Cannot find package") != std::string::npos ||
                            outcome.err.find("ERR_MODULE_NOT_FOUND") != std::string::npos;
    if (outcome.started && !outcome.timed_out && outcome.exit_code == 0 && !unresolved) return std::nullopt;
    const std::string detail = outcome.timed_out ? std::string("timed out") : !outcome.started ? "could not start " + argv.front() : outcome.err.empty() ? outcome.out : outcome.err;
    return "playwriter launch check: " + what + " did not start with stdin closed and exit 0: " + detail.substr(0, 400);
}

std::optional<std::string> check_playwriter_launch(const fs::path& dir) {
    const std::string server = (dir / "node_modules" / "playwriter" / "bin.js").string();
    const std::string launcher = (dir / "bin" / "playwriter-project").string();
    if (auto error = playwriter_launch_probe(dir, "the playwriter server", {"node", server})) return error;
    if (auto error = playwriter_launch_probe(dir, "the launcher", {"node", launcher})) return error;
    std::cout << "playwriter launch check passed in " << dir.string() << ": the server and the launcher start with stdin closed and exit 0\n";
    return std::nullopt;
}

std::string local_playwriter_source() {
    const char* given = std::getenv("GMNEW_PLAYWRITER_SOURCE");
    if (given == nullptr || *given == '\0') return {};
    std::error_code ec;
    if (!fs::is_directory(fs::path(given) / ".git", ec)) return {};
    const auto has_pin = proc::run({"git", "-C", given, "cat-file", "-e", std::string(kPlaywriterPin) + "^{commit}"}, fs::path(given), {}, 20000);
    return has_pin.started && has_pin.exit_code == 0 ? std::string(given) : std::string{};
}

std::optional<std::string> install_playwriter_files(const fs::path& root) {
    const fs::path dir = root / "pw";
    const fs::path pin_file = dir / "gm-pin";
    std::ifstream known(pin_file);
    std::string pinned;
    std::getline(known, pinned);
    const bool present = pinned == kPlaywriterPin && fs::exists(dir / "bin" / "playwriter-project");
    const std::vector<std::string> stale = present ? playwriter_missing_hooks(dir) : std::vector<std::string>{};
    std::error_code installed_ec;
    if (present && only_launcher_missing(stale) && fs::exists(dir / "node_modules" / "playwriter" / "bin.js", installed_ec)) {
        std::map<std::string, std::int64_t> refresh_wall;
        if (auto error = copy_playwriter_patches(root, dir)) return error;
        if (auto error = playwriter_step("launcher reset", {"git", "-C", dir.string(), "checkout", "--quiet", "--", "bin/playwriter-project"}, dir, 120000, refresh_wall)) return error;
        if (auto error = apply_launcher_diffs(root, dir, refresh_wall)) return error;
        const std::vector<std::string> still = playwriter_missing_hooks(dir);
        if (!still.empty()) return "the launcher in " + dir.string() + " still lacks " + still.front() + " after the patches were applied again";
        std::cout << "playwriter " << kPlaywriterPin << " launcher patches refreshed in " << dir.string() << ", node_modules untouched\n";
        return std::nullopt;
    }
    if (present && stale.empty()) {
        std::error_code linked;
        if (fs::exists(dir / "node_modules" / "playwriter" / "bin.js", linked)) {
            if (auto error = link_playwriter_command(dir)) return error;
        }
        std::cout << "playwriter " << kPlaywriterPin << " is already in " << dir.string() << " with its hooks\n";
        return std::nullopt;
    }
    std::error_code ec;
    std::map<std::string, std::int64_t> wall;
    const std::int64_t began = wall_ms();
    const std::string local = local_playwriter_source();
    if (!present) {
        fs::remove_all(dir, ec);
        if (!local.empty()) {
            if (auto error = playwriter_step("clone", {"git", "clone", "--quiet", local, dir.string()}, root, 900000, wall)) return error;
        } else {
            constexpr int kCloneAttempts = 3;
            for (int attempt = 1;; ++attempt) {
                fs::remove_all(dir, ec);
                const auto cloned = playwriter_step("clone", {"git", "clone", "--quiet", kPlaywriterRepo, dir.string()}, root, 900000, wall);
                if (!cloned) break;
                if (attempt == kCloneAttempts) return cloned;
            }
        }
        if (auto error = playwriter_step("checkout", {"git", "-C", dir.string(), "checkout", "--quiet", "--detach", kPlaywriterPin}, root, 120000, wall)) return error;
        if (!local.empty() && fs::is_directory(fs::path(local) / "node_modules", ec)) {
            if (auto error = playwriter_step("copy node_modules", {"cp", "-a", (fs::path(local) / "node_modules").string(), dir.string() + "/"}, root, 900000, wall)) return error;
        }
    }
    if (auto error = copy_playwriter_patches(root, dir)) return error;
    if (auto error = playwriter_step("launcher reset", {"git", "-C", dir.string(), "checkout", "--quiet", "--", "bin/playwriter-project"}, dir, 120000, wall)) return error;
    if (auto error = apply_launcher_diffs(root, dir, wall)) return error;
    if (!fs::exists(dir / "node_modules", ec)) {
        if (auto error = playwriter_step("npm ci", {"npm", "ci", "--ignore-scripts", "--no-audit", "--no-fund"}, dir, 1200000, wall)) return error;
        if (auto error = playwriter_step("patch-package", {"node", (dir / "node_modules" / "patch-package" / "index.js").string(), "--error-on-fail"}, dir, 300000, wall))
            return error;
    }
    const std::vector<std::string> missing = playwriter_missing_hooks(dir);
    if (!missing.empty()) {
        std::string names;
        for (const std::string& hook : missing) names += (names.empty() ? "" : "; ") + hook;
        return "playwriter " + std::string(kPlaywriterPin) + " installed, but these hooks are missing in " + dir.string() + " after patch-package: " + names;
    }
    if (auto error = link_playwriter_command(dir)) return error;
    std::ofstream(pin_file) << kPlaywriterPin << "\n";
    std::string longest;
    for (const auto& [name, ms] : wall) {
        if (longest.empty() || ms > wall[longest]) longest = name;
    }
    std::cout << "installed playwriter " << kPlaywriterPin << " at " << dir.string() << " in " << (wall_ms() - began) << " ms; longest step: " << longest << " (" << wall[longest] << " ms)\n";
    return std::nullopt;
}

std::optional<std::string> install_playwriter(const fs::path& root) {
    if (auto error = install_playwriter_files(root)) return error;
    return check_playwriter_launch(root / "pw");
}

std::map<std::string, std::string> tree_marks(const fs::path& root) {
    std::map<std::string, std::string> marks;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entry_ec;
        if (!it->is_regular_file(entry_ec)) continue;
        marks[it->path().lexically_relative(root).generic_string()] =
            std::to_string(it->file_size(entry_ec)) + ":" + std::to_string(static_cast<long long>(it->last_write_time(entry_ec).time_since_epoch().count()));
    }
    return marks;
}

void report_touched(const fs::path& root, const std::map<std::string, std::string>& before) {
    const auto after = tree_marks(root);
    std::vector<std::string> touched;
    for (const auto& [path, mark] : after) {
        const auto known = before.find(path);
        if (known == before.end() || known->second != mark) touched.push_back(path);
    }
    for (const auto& [path, mark] : before) {
        if (after.find(path) == after.end()) touched.push_back(path);
    }
    std::sort(touched.begin(), touched.end());
    std::cout << "files touched under " << root.string() << ": " << touched.size() << "\n";
    for (const std::string& path : touched) std::cout << "  " << (root / path).string() << "\n";
}

fs::path stable_binary(const fs::path& root) {
    return root / "bin" / exe_name("gm");
}

std::optional<std::string> link_stable_binary(const fs::path& root) {
    const fs::path bin = root / "bin";
    const fs::path stable = stable_binary(root);
    const fs::path build = root / "current" / exe_name("gm");
    std::error_code ec;
    fs::create_directories(bin, ec);
    if (ec) return "cannot create " + bin.string() + ": " + ec.message();
    fs::remove(stable, ec);
    ec.clear();
#if defined(_WIN32)
    fs::copy_file(build, stable, fs::copy_options::overwrite_existing, ec);
#else
    fs::create_symlink(build, stable, ec);
#endif
    if (ec) return "cannot place " + stable.string() + ": " + ec.message();
    return std::nullopt;
}

void print_server_entry(const HostArgs& args, const fs::path& exe) {
    json::Array argv;
    argv.push_back(json::Value(std::string("serve")));
    if (auto mcp_config = args.flag("--mcp-config")) {
        argv.push_back(json::Value(std::string("--mcp-config")));
        argv.push_back(json::Value(*mcp_config));
    }
    json::Value entry = json::Object{};
    entry.set("command", json::Value(exe.string()));
    entry.set("args", json::Value(argv));
    json::Value servers = json::Object{};
    servers.set("gm", entry);
    json::Value root = json::Object{};
    root.set("mcpServers", servers);
    std::cout << "gm writes no harness settings file. Add this entry to the mcpServers object of your MCP client's configuration:\n"
              << json::dump(root) << "\n";
}

constexpr std::size_t kCompareBlock = 1 << 20;

bool same_file(const fs::path& left, const fs::path& right) {
    std::error_code ec;
    if (!fs::is_regular_file(left, ec) || !fs::is_regular_file(right, ec)) return false;
    if (fs::file_size(left, ec) != fs::file_size(right, ec)) return false;
    std::ifstream first(left, std::ios::binary);
    std::ifstream second(right, std::ios::binary);
    std::vector<char> one(kCompareBlock);
    std::vector<char> two(kCompareBlock);
    for (;;) {
        first.read(one.data(), static_cast<std::streamsize>(one.size()));
        second.read(two.data(), static_cast<std::streamsize>(two.size()));
        const std::streamsize count = first.gcount();
        if (count != second.gcount() || std::memcmp(one.data(), two.data(), static_cast<std::size_t>(count)) != 0) return false;
        if (count == 0) return true;
    }
}

int install_local(const HostArgs& args, const fs::path& local) {
    const fs::path nested = local / "native" / "components" / "host";
    const fs::path host = fs::exists(nested / exe_name("gm")) ? nested : local;
    std::error_code ec;
    if (!fs::exists(host / exe_name("gm"), ec) || !fs::exists(host / exe_name("gm-core"), ec)) {
        std::cerr << "gm: install: no gm and gm-core in " << host.string() << ": build the gm target first\n";
        return 1;
    }
    if (!fs::is_directory(host / "skills", ec)) {
        std::cerr << "gm: install: no skills in " << host.string() << ": build the gm_skills target first\n";
        return 1;
    }
    if (auto source = args.flag("--source")) {
        if (!same_tree(host / "skills", fs::path(*source) / "skills")) {
            std::cerr << "gm: install: the build skills in " << host.string() << " differ from " << *source
                      << "/skills: run cmake --build with the gm_skills target, then install again\n";
            return 1;
        }
    }
    const auto root = install_root();
    if (!root) {
        std::cerr << "gm: install: neither HOME nor USERPROFILE is set\n";
        return 1;
    }
    const auto before_marks = tree_marks(*root);
    const std::optional<fs::path> source = args.flag("--source") ? std::optional<fs::path>(fs::absolute(*args.flag("--source"))) : std::nullopt;
    const fs::path leaves_from = source ? *source / "native" / "leaves" : host / "leaves";
    const fs::path defaults_from = source ? *source / "defaults" : host / "defaults";
    const auto built = build_version(host / exe_name("gm"));
    if (!built) {
        std::cerr << "gm: install: " << built.error() << "\n";
        return 1;
    }
    const std::string version = *built;
    const fs::path current = *root / "current";
    const bool same_build = linked_to(current) == version && same_file(host / exe_name("gm"), current / exe_name("gm")) &&
                            same_file(host / exe_name("gm-core"), current / exe_name("gm-core"));
    if (same_build) {
        const std::pair<fs::path, const char*> trees[] = {{host / "skills", "skills"}, {leaves_from, "leaves"}, {defaults_from, "defaults"}};
        for (const auto& [from, name] : trees) {
            if (auto error = refresh_tree(from, current / name)) {
                std::cerr << "gm: install: " << *error << "\n";
                return 1;
            }
        }
        std::cout << "installed local build " << version << " from " << local.string() << " at " << (current / exe_name("gm")).string()
                  << "; the build is unchanged, so the binaries and their processes were kept\n";
    } else {
        const fs::path stage = *root / ("stage." + version + ".new");
        fs::remove_all(stage, ec);
        fs::create_directories(stage / "new", ec);
        fs::copy_file(host / exe_name("gm"), stage / "new" / exe_name("gm"), fs::copy_options::overwrite_existing, ec);
        fs::copy_file(host / exe_name("gm-core"), stage / "new" / exe_name("gm-core"), fs::copy_options::overwrite_existing, ec);
        if (ec) {
            std::cerr << "gm: install: cannot stage the binaries: " << ec.message() << "\n";
            return 1;
        }
        const std::pair<fs::path, const char*> trees[] = {{host / "skills", "skills"}, {leaves_from, "leaves"}, {defaults_from, "defaults"}};
        for (const auto& [from, name] : trees) {
            if (auto error = copy_tree(from, stage / "new" / name)) {
                std::cerr << "gm: install: " << *error << "\n";
                return 1;
            }
        }
        UpdateState state;
        state.checked_ms = wall_ms();
        state.version = version;
        write_update_state(stage / "new", state);
        PruneResult pruned;
        if (auto error = switch_version(stage / "new", *root, version, &pruned)) {
            std::cerr << "gm: install: " << *error << "\n";
            return 1;
        }
        fs::remove_all(stage, ec);
        std::cout << "installed local build " << version << " from " << local.string() << " at " << (current / exe_name("gm")).string() << "\n";
        if (const std::string text = describe_prune(pruned); !text.empty()) std::cout << text << "\n";
    }
    if (auto error = install_playwriter(*root)) {
        std::cerr << "gm: install: " << *error << "\n";
        return 1;
    }
    if (auto error = link_stable_binary(*root)) {
        std::cerr << "gm: install: " << *error << "\n";
        return 1;
    }
    if (start_check(current / exe_name("gm"), version) != 0) return 1;
    report_touched(*root, before_marks);
    print_server_entry(args, stable_binary(*root));
    return 0;
}

void prepend_playwriter_bin() {
    const auto root = install_root();
    if (!root) return;
    const fs::path bin = *root / "pw" / "bin";
    std::error_code ec;
    if (!fs::is_directory(bin, ec)) return;
    const fs::path package = *root / "pw" / "node_modules" / "playwriter" / "bin.js";
#if defined(_WIN32)
    if (!fs::exists(bin / "playwriter.cmd", ec) && fs::exists(package, ec)) write_playwriter_shims(*root / "pw");
#else
    if (!fs::exists(fs::symlink_status(bin / "playwriter", ec)) && fs::exists(package, ec)) fs::create_symlink(package, bin / "playwriter", ec);
#endif
#if defined(_WIN32)
    constexpr char kSeparator = ';';
#else
    constexpr char kSeparator = ':';
#endif
    const std::string entry = bin.string();
    const char* current = std::getenv("PATH");
    const std::string path = current != nullptr ? current : "";
    if (path == entry || path.starts_with(entry + kSeparator)) return;
    const std::string value = path.empty() ? entry : entry + kSeparator + path;
#if defined(_WIN32)
    _putenv_s("PATH", value.c_str());
#else
    setenv("PATH", value.c_str(), 1);
#endif
}

int run_uninstall_command(const HostArgs&) {
    std::cout << "gm writes no harness settings file, so uninstall changed nothing. Remove the gm entry from the mcpServers object of your MCP client's configuration; the installed binaries were kept\n";
    std::cout << "files touched: 0\n";
    return 0;
}

int run_install_command(const HostArgs& args) {
    if (auto local = args.flag("--local")) return install_local(args, fs::absolute(*local));
    const auto root = install_root();
    const fs::path stable = root ? stable_binary(*root) : stable_executable(current_executable());
    print_server_entry(args, fs::exists(stable) ? stable : stable_executable(current_executable()));
    std::cout << "files touched: 0\n";
    return 0;
}

}

