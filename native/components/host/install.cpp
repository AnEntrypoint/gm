#include "gm/playwriter_pin.hpp"
#include "gm/playwriter_hooks.hpp"
#include "gm/host/install.hpp"
#include "gm/file.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <chrono>
#include <cstdlib>
#include <map>
#include <set>
#include <vector>
#include <fstream>
#include <iterator>
#include <utility>
#include <iostream>
#include <sstream>
#include <system_error>
#include <thread>

#if !defined(_WIN32)
#include <unistd.h>
#endif

#if defined(__APPLE__)
#include <libproc.h>
#include <sys/proc_info.h>
#include <sys/sysctl.h>
#endif

#include "gm/host/child.hpp"
#include "gm/mcp.hpp"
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


std::vector<std::string> npm_argv(const std::vector<std::string>& args) {
#if defined(_WIN32)
    std::vector<std::string> argv{"cmd.exe", "/c", "npm"};
#else
    std::vector<std::string> argv{"npm"};
#endif
    argv.insert(argv.end(), args.begin(), args.end());
    return argv;
}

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

std::optional<std::string> check_playwriter_launch(const fs::path& dir, std::ostream& out) {
    const std::string server = (dir / "node_modules" / "playwriter" / "bin.js").string();
    const std::string launcher = (dir / "bin" / "playwriter-project").string();
    if (auto error = playwriter_launch_probe(dir, "the playwriter server", {"node", server})) return error;
    if (auto error = playwriter_launch_probe(dir, "the launcher", {"node", launcher})) return error;
    out << "playwriter launch check passed in " << dir.string() << ": the server and the launcher start with stdin closed and exit 0\n";
    return std::nullopt;
}

constexpr std::string_view kPlaywriterDeferred = "deferred: ";

#include <functional>

#if defined(__APPLE__)
std::vector<std::string> apple_process_args(long pid) {
    int mib[3] = {CTL_KERN, KERN_PROCARGS2, static_cast<int>(pid)};
    std::size_t size = 0;
    if (sysctl(mib, 3, nullptr, &size, nullptr, 0) != 0 || size <= sizeof(int)) return {};
    std::vector<char> buffer(size);
    if (sysctl(mib, 3, buffer.data(), &size, nullptr, 0) != 0) return {};
    int argc = 0;
    std::memcpy(&argc, buffer.data(), sizeof argc);
    std::size_t at = sizeof argc;
    while (at < size && buffer[at] != '\0') ++at;
    while (at < size && buffer[at] == '\0') ++at;
    std::vector<std::string> args;
    for (int i = 0; i < argc && at < size; ++i) {
        const std::string arg(buffer.data() + at);
        args.push_back(arg);
        at += arg.size() + 1;
    }
    return args;
}

std::string apple_cwd(long pid) {
    proc_vnodepathinfo info{};
    if (proc_pidinfo(static_cast<int>(pid), PROC_PIDVNODEPATHINFO, 0, &info, sizeof info) != static_cast<int>(sizeof info)) return {};
    return info.pvi_cdir.vip_path;
}

std::vector<long> apple_pids() {
    std::vector<pid_t> pids(static_cast<std::size_t>(proc_listallpids(nullptr, 0)) + 256);
    const int count = proc_listallpids(pids.data(), static_cast<int>(pids.size() * sizeof(pid_t)));
    std::vector<long> found;
    for (int i = 0; i < count; ++i) found.push_back(pids[static_cast<std::size_t>(i)]);
    return found;
}
#endif

void for_each_process_string(const std::function<bool(long, const std::string&)>& visit) {
#if defined(_WIN32)
    (void)visit;
#elif defined(__APPLE__)
    for (const long pid : apple_pids()) {
        if (pid == static_cast<long>(::getpid())) continue;
        if (const std::string cwd = apple_cwd(pid); !cwd.empty() && visit(pid, cwd)) return;
        for (const std::string& arg : apple_process_args(pid)) {
            if (visit(pid, arg)) return;
        }
    }
#else
    std::error_code ec;
    for (const fs::directory_entry& entry : fs::directory_iterator("/proc", ec)) {
        const std::string name = entry.path().filename().string();
        if (name.empty() || !std::all_of(name.begin(), name.end(), [](unsigned char c) { return std::isdigit(c) != 0; })) continue;
        const long pid = std::stol(name);
        if (pid == static_cast<long>(::getpid())) continue;
        std::error_code cwd_ec;
        const fs::path cwd = fs::read_symlink(entry.path() / "cwd", cwd_ec);
        if (!cwd_ec && !cwd.empty() && visit(pid, cwd.string())) return;
        std::ifstream cmdline(entry.path() / "cmdline", std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(cmdline)), std::istreambuf_iterator<char>());
        std::size_t begin = 0;
        while (begin < text.size()) {
            const std::size_t end = text.find('\0', begin);
            const std::string arg = text.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
            if (visit(pid, arg)) return;
            if (end == std::string::npos) break;
            begin = end + 1;
        }
    }
#endif
}

struct PlaywriterRefs {
    long pid = 0;
    std::set<std::string> versions;
    bool other = false;
};

PlaywriterRefs playwriter_refs(const fs::path& pwdir) {
    PlaywriterRefs refs;
    std::error_code ec;
    const std::string root = fs::weakly_canonical(pwdir, ec).string();
    const std::string base = root + "/";
    const std::string raw = pwdir.string() + "/";
    for_each_process_string([&](long pid, const std::string& text) {
        if (text.empty()) return false;
        std::error_code canon_ec;
        const std::string canon = fs::weakly_canonical(text, canon_ec).string();
        const bool raw_under = text.rfind(raw, 0) == 0 || text == pwdir.string();
        const bool canon_under = canon == root || canon.rfind(base, 0) == 0;
        if (!raw_under && !canon_under) return false;
        if (refs.pid == 0) refs.pid = pid;
        std::string rest;
        if (raw_under) {
            const std::string under_raw = text == pwdir.string() ? std::string() : text.substr(raw.size());
            if (under_raw.rfind("versions/", 0) != 0) {
                refs.other = true;
                return false;
            }
            rest = under_raw.substr(std::string("versions/").size());
        } else {
            if (canon.rfind(base + "versions/", 0) != 0) {
                refs.other = true;
                return false;
            }
            rest = canon.substr((base + "versions/").size());
        }
        const std::size_t slash = rest.find('/');
        refs.versions.insert(slash == std::string::npos ? rest : rest.substr(0, slash));
        return false;
    });
    return refs;
}

long playwriter_user(const fs::path& pwdir) {
    return playwriter_refs(pwdir).pid;
}

bool playwriter_head_is_pin(const fs::path& dir) {
    std::ifstream head(dir / ".git" / "HEAD");
    std::string sha;
    std::getline(head, sha);
    return sha.rfind(kPlaywriterPin, 0) == 0;
}

bool playwriter_has_pin(const std::string& repo) {
    const auto probe = proc::run({"git", "-C", repo, "cat-file", "-e", std::string(kPlaywriterPin) + "^{commit}"}, fs::path(repo), {}, 20000);
    return probe.started && probe.exit_code == 0;
}

std::string local_playwriter_source() {
    const char* given = std::getenv("GMNEW_PLAYWRITER_SOURCE");
    if (given == nullptr || *given == '\0') return {};
    std::error_code ec;
    if (!fs::is_directory(fs::path(given) / ".git", ec)) return {};
    if (!playwriter_has_pin(given)) proc::run({"git", "-C", given, "fetch", "--quiet", "origin"}, fs::path(given), {}, 120000);
    return playwriter_has_pin(given) ? std::string(given) : std::string{};
}

std::string pinned_of(const fs::path& dir) {
    std::ifstream in(dir / "gm-pin");
    std::string text;
    std::getline(in, text);
    while (!text.empty() && (text.back() == '\r' || text.back() == ' ')) text.pop_back();
    return text;
}

bool playwriter_valid(const fs::path& dir) {
    std::error_code ec;
    return pinned_of(dir) == kPlaywriterPin && fs::exists(dir / "bin" / "playwriter-project", ec) && fs::exists(dir / "node_modules", ec) &&
           playwriter_head_is_pin(dir) && playwriter_missing_hooks(dir).empty();
}

std::string playwriter_current_version(const fs::path& pwdir) {
    std::error_code ec;
    if (fs::is_symlink(pwdir / "current", ec)) return fs::read_symlink(pwdir / "current", ec).filename().string();
    if (fs::is_regular_file(pwdir / "current", ec)) {
        std::ifstream in(pwdir / "current");
        std::string name;
        std::getline(in, name);
        return name;
    }
    return {};
}

fs::path playwriter_current_dir(const fs::path& pwdir) {
    const std::string name = playwriter_current_version(pwdir);
    return name.empty() ? pwdir / "current" : pwdir / "versions" / name;
}

std::string current_name(const fs::path& pwdir) {
    return playwriter_current_version(pwdir);
}

bool holds_only_module_cache(const fs::path& version) {
    std::error_code ec;
    int cached = 0;
    for (fs::directory_iterator entry(version, ec), end; !ec && entry != end; entry.increment(ec)) {
        if (entry->path().filename() != "modules") return false;
        ++cached;
    }
    return !ec && cached > 0;
}

void remove_moved_module_caches(const fs::path& pwdir) {
    std::error_code ec;
    std::vector<fs::path> moved;
    for (fs::directory_iterator entry(pwdir / "versions", ec), end; !ec && entry != end; entry.increment(ec)) {
        if (entry->path().filename().string().starts_with("legacy") && holds_only_module_cache(entry->path())) moved.push_back(entry->path());
    }
    for (const fs::path& version : moved) fs::remove_all(version, ec);
}

std::optional<std::string> migrate_playwriter_layout(const fs::path& pwdir) {
    std::error_code ec;
    if (!fs::is_directory(pwdir, ec)) return std::nullopt;
    remove_moved_module_caches(pwdir);
    const bool current_valid = fs::exists(pwdir / "current", ec) && playwriter_valid(playwriter_current_dir(pwdir));
    std::vector<std::string> entries;
    for (const fs::directory_entry& entry : fs::directory_iterator(pwdir, ec)) {
        const std::string name = entry.path().filename().string();
        if (name == "versions" || name == "current" || name == "modules" || entry.is_symlink(ec)) continue;
        entries.push_back(name);
    }
    if (entries.empty()) return std::nullopt;
    if (playwriter_user(pwdir)) {
        if (!current_valid) return std::nullopt;
        if (std::find(entries.begin(), entries.end(), "bin") == entries.end()) return std::nullopt;
        entries = {"bin"};
    }
    std::string name = pinned_of(pwdir);
    if (name.empty()) name = "legacy";
    fs::path target = pwdir / "versions" / name;
    if (fs::exists(target, ec)) target = pwdir / "versions" / (name + "-" + std::to_string(wall_ms()));
    fs::create_directories(target, ec);
    for (const std::string& entry : entries) {
        fs::rename(pwdir / entry, target / entry, ec);
        if (ec) return "cannot move " + (pwdir / entry).string() + " into " + target.string() + ": " + ec.message();
    }
    return std::nullopt;
}

void link_playwriter_compat(const fs::path& pwdir) {
#if defined(_WIN32)
    (void)pwdir;
    return;
#endif
    std::error_code ec;
    for (const char* name : {"bin", "node_modules", "gm-pin"}) {
        const fs::path link = pwdir / name;
        const fs::path target = fs::path("current") / name;
        if (fs::is_symlink(link, ec) && fs::read_symlink(link, ec) == target) continue;
        if (fs::is_directory(link, ec) && !fs::is_symlink(link, ec)) continue;
        const fs::path next = pwdir / (std::string(name) + ".next");
        fs::remove(next, ec);
        fs::create_symlink(target, next, ec);
        if (!ec) fs::rename(next, link, ec);
    }
}

std::optional<std::string> switch_playwriter_current(const fs::path& pwdir, const std::string& name) {
    std::error_code ec;
    const fs::path next = pwdir / "current.next";
    fs::remove(next, ec);
#if defined(_WIN32)
    {
        std::ofstream out(next, std::ios::binary | std::ios::trunc);
        out << name << "\n";
        if (!out) return "cannot write " + next.string();
    }
#else
    fs::create_directory_symlink(fs::path("versions") / name, next, ec);
    if (ec) return "cannot link " + next.string() + ": " + ec.message();
#endif
#if defined(_WIN32)
    if (fs::is_symlink(pwdir / "current", ec) || fs::is_directory(pwdir / "current", ec)) fs::remove(pwdir / "current", ec);
    ec.clear();
    for (int attempt = 0; attempt < 100; ++attempt) {
        fs::rename(next, pwdir / "current", ec);
        if (!ec) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
#else
    fs::rename(next, pwdir / "current", ec);
#endif
    if (ec) return "cannot switch " + (pwdir / "current").string() + ": " + ec.message();
    return std::nullopt;
}

void prune_playwriter_versions(const fs::path& pwdir, const std::string& keep) {
    std::error_code ec;
    const PlaywriterRefs refs = playwriter_refs(pwdir);
    if (refs.other) return;
    std::vector<std::string> names;
    for (const fs::directory_entry& entry : fs::directory_iterator(pwdir / "versions", ec)) names.push_back(entry.path().filename().string());
    for (const std::string& name : names) {
        if (name == keep || refs.versions.count(name) != 0) continue;
        fs::remove_all(pwdir / "versions" / name, ec);
    }
}

std::string playwriter_lock_key(const fs::path& dir) {
    const std::string bytes = gm::read_binary(dir / "package-lock.json");
    return mcp::sha256_hex(bytes).substr(0, 16);
}

std::optional<std::string> build_playwriter_version(const fs::path& root, const fs::path& pwdir, const std::optional<fs::path>& copy_from, bool allow_npm, std::ostream& out) {
    const fs::path work = pwdir / "versions" / (std::string(kPlaywriterPin) + ".building");
    std::error_code ec;
    std::map<std::string, std::int64_t> wall;
    const std::int64_t began = wall_ms();
    fs::remove_all(work, ec);
    const std::string local = local_playwriter_source();
    if (copy_from) {
        if (auto error = playwriter_step("copy version", {"cp", "-a", copy_from->string(), work.string()}, root, 900000, wall)) return error;
        if (auto error = playwriter_step("fetch", {"git", "-C", work.string(), "fetch", "--quiet", "origin"}, root, 300000, wall)) return error;
    } else if (!local.empty()) {
        if (auto error = playwriter_step("clone", {"git", "clone", "--quiet", local, work.string()}, root, 180000, wall)) return error;
    } else {
        constexpr int kCloneAttempts = 2;
        for (int attempt = 1;; ++attempt) {
            fs::remove_all(work, ec);
            const auto cloned = playwriter_step("clone", {"git", "clone", "--quiet", kPlaywriterRepo, work.string()}, root, 180000, wall);
            if (!cloned) break;
            if (attempt == kCloneAttempts) return cloned;
        }
    }
    const auto has_pin = proc::run({"git", "-C", work.string(), "cat-file", "-e", std::string(kPlaywriterPin) + "^{commit}"}, work, {}, 20000);
    if (!has_pin.started || has_pin.exit_code != 0) {
        if (auto error = playwriter_step("fetch pin", {"git", "-C", work.string(), "fetch", "--quiet", kPlaywriterRepo, kPlaywriterPin}, root, 300000, wall)) return error;
    }
    if (auto error = playwriter_step("checkout", {"git", "-C", work.string(), "checkout", "--quiet", "--force", "--detach", kPlaywriterPin}, root, 120000, wall)) return error;
    if (!copy_from && !local.empty() && fs::is_directory(fs::path(local) / "node_modules", ec) && !fs::exists(work / "node_modules", ec)) {
        if (auto error = playwriter_step("copy node_modules", {"cp", "-a", (fs::path(local) / "node_modules").string(), work.string() + "/"}, root, 900000, wall)) return error;
    }
    if (auto error = copy_playwriter_patches(root, work)) return error;
    if (auto error = playwriter_step("launcher reset", {"git", "-C", work.string(), "checkout", "--quiet", "--", "bin/playwriter-project"}, work, 120000, wall)) return error;
    if (auto error = apply_launcher_diffs(root, work, wall)) return error;
    if (!fs::exists(work / "node_modules", ec)) {
        const std::string key = playwriter_lock_key(work);
        const fs::path cached = pwdir / "modules" / key / "node_modules";
        if (fs::is_directory(cached, ec)) {
            if (auto error = playwriter_step("reuse node_modules", {"cp", "-a", cached.string(), (work / "node_modules").string()}, root, 900000, wall)) return error;
        } else {
            if (!allow_npm) {
                fs::remove_all(work, ec);
                return std::string(kPlaywriterDeferred) + "no cached node_modules for the playwriter lockfile " + key + "; gm install builds it";
            }
            if (auto error = playwriter_step("npm ci", npm_argv({"ci", "--ignore-scripts", "--no-audit", "--no-fund"}), work, 1200000, wall)) return error;
            if (auto error = playwriter_step("patch-package", {"node", (work / "node_modules" / "patch-package" / "index.js").string(), "--error-on-fail"}, work, 300000, wall))
                return error;
            fs::create_directories(pwdir / "modules" / key, ec);
            if (auto error = playwriter_step("cache node_modules", {"cp", "-a", (work / "node_modules").string(), cached.string()}, root, 900000, wall)) return error;
            for (const fs::directory_entry& entry : fs::directory_iterator(pwdir / "modules", ec)) {
                if (entry.path().filename().string() != key) fs::remove_all(entry.path(), ec);
            }
        }
    }
    const std::vector<std::string> missing = playwriter_missing_hooks(work);
    if (!missing.empty()) {
        std::string names;
        for (const std::string& hook : missing) names += (names.empty() ? "" : "; ") + hook;
        return "playwriter " + std::string(kPlaywriterPin) + " built, but these hooks are missing in " + work.string() + " after patch-package: " + names;
    }
    if (!playwriter_head_is_pin(work)) {
        std::ifstream seen(work / ".git" / "HEAD");
        std::string text;
        std::getline(seen, text);
        return "playwriter in " + work.string() + " is not at the pin " + std::string(kPlaywriterPin) + " (HEAD file: " + text + ")";
    }
    if (auto error = link_playwriter_command(work)) return error;
    std::ofstream(work / "gm-pin") << kPlaywriterPin << "\n";
    const fs::path final_dir = pwdir / "versions" / kPlaywriterPin;
    if (fs::exists(final_dir, ec)) fs::rename(final_dir, pwdir / "versions" / (std::string(kPlaywriterPin) + ".retired-" + std::to_string(wall_ms())), ec);
    fs::rename(work, final_dir, ec);
    if (ec) return "cannot place the playwriter build in " + final_dir.string() + ": " + ec.message();
    std::string longest;
    for (const auto& [step, ms] : wall) {
        if (longest.empty() || ms > wall[longest]) longest = step;
    }
    out << "built playwriter " << kPlaywriterPin << " at " << final_dir.string() << " in " << (wall_ms() - began) << " ms; longest step: " << longest << " (" << wall[longest] << " ms)\n";
    return std::nullopt;
}

std::optional<std::string> install_playwriter_files(const fs::path& root, bool allow_npm, std::ostream& out) {
    const fs::path pwdir = root / "pw";
    std::error_code ec;
    if (auto error = migrate_playwriter_layout(pwdir)) return error;
    fs::create_directories(pwdir / "versions", ec);
    if (ec) return "cannot create " + (pwdir / "versions").string() + ": " + ec.message();
    const fs::path current = playwriter_current_dir(pwdir);
    if (fs::exists(current, ec) && playwriter_valid(current)) {
        if (auto error = migrate_playwriter_layout(pwdir)) return error;
        link_playwriter_compat(pwdir);
        if (fs::exists(current / "node_modules" / "playwriter" / "bin.js", ec)) {
            if (auto error = link_playwriter_command(current)) return error;
        }
        prune_playwriter_versions(pwdir, current_name(pwdir));
        out << "playwriter " << kPlaywriterPin << " is already in " << pwdir.string() << " with its hooks\n";
        return std::nullopt;
    }
    if (fs::is_directory(pwdir / "versions" / kPlaywriterPin, ec) && playwriter_valid(pwdir / "versions" / kPlaywriterPin)) {
        if (auto error = switch_playwriter_current(pwdir, kPlaywriterPin)) return error;
    } else {
        std::optional<fs::path> copy_from;
        if (fs::exists(current, ec)) copy_from = fs::canonical(current, ec);
        if (ec) copy_from.reset();
        if (auto error = build_playwriter_version(root, pwdir, copy_from, allow_npm, out)) return error;
        if (auto error = switch_playwriter_current(pwdir, kPlaywriterPin)) return error;
    }
    if (auto error = migrate_playwriter_layout(pwdir)) return error;
    link_playwriter_compat(pwdir);
    prune_playwriter_versions(pwdir, kPlaywriterPin);
    out << "playwriter " << kPlaywriterPin << " is current in " << pwdir.string() << "\n";
    return std::nullopt;
}

constexpr const char* kPlaywriterLockName = ".playwriter.lock";
constexpr auto kPlaywriterLockWait = std::chrono::minutes(20);

enum class WhenBusy { Skip, Wait };

std::optional<std::string> install_playwriter(const fs::path& root, bool allow_npm, WhenBusy when_busy, std::ostream& out) {
    std::optional<UpdateLock> held = acquire_file_lock(root / kPlaywriterLockName);
    const auto deadline = std::chrono::steady_clock::now() + kPlaywriterLockWait;
    while (!held) {
        if (when_busy == WhenBusy::Skip) return std::nullopt;
        if (std::chrono::steady_clock::now() >= deadline) return "another gm kept " + (root / kPlaywriterLockName).string() + " for 20 minutes";
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        held = acquire_file_lock(root / kPlaywriterLockName);
    }
    if (auto error = install_playwriter_files(root, allow_npm, out)) return error;
    return check_playwriter_launch(playwriter_current_dir(root / "pw"), out);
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

bool gm_command_is_this_install(const std::string& command, const fs::path& exe) {
    std::error_code ec;
    if (!fs::exists(command, ec)) return false;
    const fs::path left = fs::canonical(command, ec);
    if (ec) return false;
    const fs::path right = fs::canonical(exe, ec);
    if (ec) return false;
    return left == right;
}

void report_stale_server_entry(const fs::path& exe) {
    const char* home = std::getenv("HOME");
    if (home == nullptr || *home == '\0') return;
    const fs::path config = fs::path(home) / ".claude.json";
    std::ifstream in(config);
    if (!in) return;
    std::ostringstream text;
    text << in.rdbuf();
    auto parsed = json::parse(text.str());
    if (!parsed) return;
    const json::Value* servers = (*parsed).find("mcpServers");
    if (servers == nullptr || !servers->is_object()) return;
    const json::Value* gm = servers->find("gm");
    if (gm == nullptr || !gm->is_object()) return;
    const json::Value* command = gm->find("command");
    if (command == nullptr || !command->is_string()) return;
    if (gm_command_is_this_install(command->as_string(), exe)) return;
    std::cout << "note: " << config.string() << " has mcpServers.gm running " << command->as_string()
              << ", which is missing or is not this install (" << exe.string() << "). A stale entry leaves every session's gm MCP with no server: set its command to "
              << exe.string() << " and its args to [\"serve\"], or run tools/restore-config.sh.\n";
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
              << json::dump(root) << "\n"
              << "note: /config can be wiped by a sandbox restart, which removes this install, the playwriter launcher and the Chromium wrapper that PLAYWRITER_BROWSER_PATH names. After a restart, run tools/restore-config.sh from the gm checkout to restore all three.\n";
    report_stale_server_entry(exe);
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
    if (auto error = install_playwriter(*root, true, WhenBusy::Wait, std::cout)) {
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

bool is_installed_build(const fs::path& root) {
    const fs::path version_dir = current_executable().parent_path();
    const auto own_root = install_root_of(version_dir);
    std::error_code ec;
    return own_root && fs::equivalent(*own_root, root, ec) && linked_version(root) == version_dir.filename().string();
}

std::vector<std::string> with_pinned_playwriter(std::vector<std::string> argv) {
    const auto root = install_root();
    if (!root) return argv;
    const fs::path pwdir = *root / "pw";
    const auto shared = std::find(argv.begin(), argv.end(), (pwdir / "bin" / "playwriter-project").string());
    const fs::path pinned = pwdir / "versions" / kPlaywriterPin;
    if (shared == argv.end()) return argv;
    if (!playwriter_valid(pinned) && is_installed_build(*root)) {
        if (const auto error = install_playwriter(*root, false, WhenBusy::Wait, std::cerr)) std::cerr << "gm: " << *error << "\n";
    }
    if (playwriter_valid(pinned)) *shared = (pinned / "bin" / "playwriter-project").string();
    return argv;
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


struct PlaywriterCacheLock {
    fs::path dir;
    ~PlaywriterCacheLock() {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

std::string shell_quote(const std::string& text) {
    std::string quoted = "'";
    for (const char c : text) {
        if (c == '\'') quoted += "'\\''";
        else quoted += c;
    }
    return quoted + "'";
}

int run_playwriter_cache(const HostArgs& args) {
    const auto flagged = args.flag("--root");
    if (!flagged) {
        std::cerr << "gm: playwriter-cache: --root is required\n";
        return 1;
    }
    const fs::path root = fs::absolute(*flagged);
    const fs::path modules = root / "pw" / "modules";
    const fs::path tmp = modules / "cache.tmp";
    std::error_code ec;
    fs::create_directories(modules, ec);
    const PlaywriterCacheLock lock{modules / "cache.building"};
    fs::remove_all(tmp, ec);
    std::map<std::string, std::int64_t> wall;
    const std::string local = local_playwriter_source();
    const auto cloned = local.empty() ? playwriter_step("clone", {"git", "clone", "--quiet", kPlaywriterRepo, tmp.string()}, root, 180000, wall)
                                      : playwriter_step("clone", {"git", "clone", "--quiet", local, tmp.string()}, root, 180000, wall);
    if (cloned) {
        std::cerr << "gm: playwriter-cache: " << *cloned << "\n";
        return 1;
    }
    if (auto error = playwriter_step("checkout", {"git", "-C", tmp.string(), "checkout", "--quiet", "--force", "--detach", kPlaywriterPin}, root, 120000, wall)) {
        std::cerr << "gm: playwriter-cache: " << *error << "\n";
        return 1;
    }
    const std::string key = playwriter_lock_key(tmp);
    const fs::path target = modules / key;
    if (!fs::is_directory(target / "node_modules", ec)) {
        if (auto error = playwriter_step("npm ci", npm_argv({"ci", "--ignore-scripts", "--no-audit", "--no-fund"}), tmp, 1200000, wall)) {
            std::cerr << "gm: playwriter-cache: " << *error << "\n";
            return 1;
        }
        if (auto error = playwriter_step("patch-package", {"node", (tmp / "node_modules" / "patch-package" / "index.js").string(), "--error-on-fail"}, tmp, 300000, wall)) {
            std::cerr << "gm: playwriter-cache: " << *error << "\n";
            return 1;
        }
        fs::create_directories(target, ec);
        fs::rename(tmp / "node_modules", target / "node_modules", ec);
        if (ec) {
            std::cerr << "gm: playwriter-cache: cannot place node_modules in " << target.string() << ": " << ec.message() << "\n";
            return 1;
        }
    }
    fs::remove_all(tmp, ec);
    std::vector<std::string> stale;
    for (const fs::directory_entry& entry : fs::directory_iterator(modules, ec)) {
        const std::string name = entry.path().filename().string();
        if (name != key && name != "cache.building" && name != "cache.tmp" && name != "cache.log") stale.push_back(name);
    }
    for (const std::string& name : stale) fs::remove_all(modules / name, ec);
    std::cout << "playwriter node_modules cached for lockfile " << key << " at " << (target / "node_modules").string() << "\n";
    return 0;
}

void start_playwriter_cache(const fs::path& root) {
#if defined(_WIN32)
    (void)root;
#else
    std::error_code ec;
    const fs::path modules = root / "pw" / "modules";
    const fs::path lock = modules / "cache.building";
    fs::create_directories(modules, ec);
    if (fs::exists(lock, ec)) {
        const auto age = fs::file_time_type::clock::now() - fs::last_write_time(lock, ec);
        if (!ec && age < std::chrono::hours(6)) return;
        fs::remove_all(lock, ec);
    }
    if (!fs::create_directory(lock, ec) || ec) return;
    const std::string exe = current_executable().string();
    const std::string command = shell_quote(exe) + " playwriter-cache --root " + shell_quote(root.string()) + " </dev/null >>" + shell_quote((modules / "cache.log").string()) + " 2>&1";
    const std::string detach = "pipe(R, W) or die; my $p = fork; die unless defined $p; if (!$p) { close R; POSIX::setsid(); print W \"1\"; close W; exec { $ARGV[0] } @ARGV or die; } close W; <R>; exit 0;";
    proc::run({"sh", "-c", "if command -v perl >/dev/null 2>&1; then perl -MPOSIX -e '" + detach + "' -- " + command + "; else (" + command + ") & fi"}, {}, {}, 20000);
#endif
}

PlaywriterFollow follow_playwriter(const fs::path& root) {
    if (!fs::is_directory(root / "pw")) return {};
    const auto error = install_playwriter(root, false, WhenBusy::Skip, std::cerr);
    if (!error) return {};
    if (error->rfind(std::string(kPlaywriterDeferred), 0) == 0) {
        start_playwriter_cache(root);
        return PlaywriterFollow{true, std::nullopt};
    }
    return PlaywriterFollow{false, error};
}

}

