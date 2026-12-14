#include "gm/target.hpp"
#include "gm/tool.hpp"
#include "support.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

namespace gm::tool {
using namespace support;

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

constexpr long long kRunLimitMs = 60000;
constexpr long long kStampLimitMs = 30000;
constexpr std::uint64_t kFutureCommit = 31536000;

const std::string kPlatformTarget = gm::platform_target();

struct Scratch {
    fs::path path;
    ~Scratch() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

struct Archive {
    fs::path file;
    std::string name;
    std::string digest;
    std::uintmax_t size = 0;
};

std::optional<Archive> pack(const fs::path& dir, const std::string& binary, bool runnable) {
    const std::string name = std::string("gmnew-") + kPlatformTarget + ".tar.gz";
    const fs::path staged = dir / "pack" / ("gmnew-" + kPlatformTarget);
    std::error_code ec;
    for (const char* name_dir : {"leaves", "skills", "defaults"}) fs::create_directories(staged / name_dir, ec);
    if (runnable) {
        fs::copy_file(binary, staged / "gm", fs::copy_options::overwrite_existing, ec);
        if (ec) return std::nullopt;
    } else {
        std::ofstream(staged / "gm") << "#!/bin/sh\nexit 3\n";
    }
    std::ofstream(staged / "gm-core") << "#!/bin/sh\nexit 0\n";
    make_executable(staged / "gm");
    make_executable(staged / "gm-core");
    const fs::path archive = dir / name;
    if (!succeeded(proc::run({"tar", "-czf", archive.string(), "-C", (dir / "pack").string(), staged.filename().string()}, {}, {}, kRunLimitMs))) return std::nullopt;
    const std::string digest = first_word(proc::run({"sha256sum", archive.string()}, {}, {}, kRunLimitMs).out);
    const std::uintmax_t size = fs::file_size(archive, ec);
    if (digest.empty() || ec) return std::nullopt;
    return Archive{archive, name, digest, size};
}

bool truncate_copy(const fs::path& from, const fs::path& to, std::uintmax_t keep) {
    std::ifstream in(from, std::ios::binary);
    std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (bytes.size() < 2) return false;
    std::ofstream(to, std::ios::binary) << bytes.substr(0, static_cast<std::size_t>(keep));
    return true;
}

std::string linked_to(const fs::path& install) {
    std::error_code ec;
    if (!fs::is_symlink(install / "current", ec)) return {};
    return fs::read_symlink(install / "current", ec).filename().string();
}

}

CheckResult check_update_verify(const std::string& binary) {
    CheckResult result;
#if !defined(__linux__)
    result.summary = "skipped (not on this platform: the check packs placeholder builds with tar and runs them through env)";
    return result;
#else
    const auto started = Clock::now();
    const std::string version_line = proc::run({binary, "--version"}, {}, {}, kStampLimitMs).out;
    const std::string stamp = first_word(version_line);
    if (stamp.empty()) {
        result.failures.push_back("the build reports no stamp: " + version_line.substr(0, 200));
        return result;
    }
    const std::string offered = "ffff555-7";
    const fs::path scratch = fs::temp_directory_path() / ("gm-update-verify-" + std::to_string(started.time_since_epoch().count()));
    const Scratch guard{scratch};
    std::error_code ec;
    fs::create_directories(scratch, ec);

    const auto intact = pack(scratch / "intact", binary, true);
    const auto broken = pack(scratch / "broken", binary, false);
    if (!intact || !broken) {
        result.failures.push_back("could not pack the placeholder archives under " + scratch.string());
        return result;
    }
    const fs::path cut = scratch / "cut" / intact->name;
    fs::create_directories(cut.parent_path(), ec);
    if (!truncate_copy(intact->file, cut, intact->size / 2)) {
        result.failures.push_back("could not write the interrupted copy of " + intact->name);
        return result;
    }

    struct Leg {
        const char* label;
        const Archive* served;
        fs::path file;
        bool expect_taken;
        const char* reason;
    };
    const std::vector<Leg> legs = {
        {"intact download of a runnable build", &*intact, intact->file, true, ""},
        {"download interrupted at half its bytes", &*intact, cut, false, "the manifest says"},
        {"complete download of a build that does not run", &*broken, broken->file, false, "does not run"},
    };

    std::vector<std::string> outcomes;
    for (std::size_t index = 0; index < legs.size(); ++index) {
        const Leg& leg = legs[index];
        const fs::path root = scratch / ("leg-" + std::to_string(index));
        const fs::path install = root / "install";
        const fs::path published = root / "published";
        fs::create_directories(install / "versions" / stamp, ec);
        fs::create_directories(published, ec);
        fs::copy_file(binary, install / "versions" / stamp / "gm", fs::copy_options::overwrite_existing, ec);
        std::ofstream(install / "versions" / stamp / "gm-core") << "#!/bin/sh\nexit 0\n";
        for (const char* dir : {"leaves", "skills", "defaults"}) fs::create_directories(install / "versions" / stamp / dir, ec);
        make_executable(install / "versions" / stamp / "gm");
        make_executable(install / "versions" / stamp / "gm-core");
        fs::create_directory_symlink(fs::path("versions") / stamp, install / "current", ec);
        fs::copy_file(leg.file, published / leg.served->name, fs::copy_options::overwrite_existing, ec);

        const std::uint64_t committed = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count()) + kFutureCommit;
        json::Object asset{{"file", leg.served->name}, {"sha256", leg.served->digest}, {"size", static_cast<std::uint64_t>(leg.served->size)}, {"version", offered}, {"committed", committed}};
        json::Value manifest = json::Object{
            {"version", offered},
            {"commit", std::string(40, 'd')},
            {"built", "2026-12-14T00:00:00Z"},
            {"repo", "AnEntrypoint/gm"},
            {"assets", json::Object{{kPlatformTarget, json::Value(asset)}}}};
        std::ofstream(published / "manifest.json") << json::dump(manifest);

        const std::string manifest_url = "file://" + (published / "manifest.json").string();
        const proc::Outcome run = proc::run({"env", "GMNEW_UPDATE_URL=" + manifest_url, (install / "current" / "gm").string(), "update"}, {}, {}, kRunLimitMs);
        const std::optional<json::Value> reply = reply_of(run.out);
        const std::string label = leg.label;
        if (!reply) {
            result.failures.push_back(label + ": gm update printed no JSON reply: " + run.out.substr(0, 200) + run.err.substr(0, 200));
            continue;
        }
        const std::string linked = linked_to(install);
        const bool updated = flag_of(*reply, "updated");
        const bool ran_previous = succeeded(proc::run({(install / "current" / "gm").string(), "--version"}, {}, {}, kStampLimitMs));
        if (leg.expect_taken) {
            if (!updated) result.failures.push_back(label + ": the build was not taken: " + json::dump(*reply).substr(0, 300));
            if (linked != offered) result.failures.push_back(label + ": current points at " + linked + ", not " + offered);
            if (!ran_previous) result.failures.push_back(label + ": the installed build does not run after the switch");
        } else {
            if (updated) result.failures.push_back(label + ": the build was switched in despite the failure");
            if (flag_of(*reply, "ok")) result.failures.push_back(label + ": gm update reported ok for a build that must be refused");
            if (json::dump(*reply).find(leg.reason) == std::string::npos) result.failures.push_back(label + ": the refusal does not name '" + std::string(leg.reason) + "': " + json::dump(*reply).substr(0, 300));
            if (linked != stamp) result.failures.push_back(label + ": current moved to " + linked + "; it must stay on " + stamp);
            if (fs::exists(install / "versions" / offered, ec)) result.failures.push_back(label + ": the refused version " + offered + " was left in versions/");
            if (!ran_previous) result.failures.push_back(label + ": the previous build no longer runs after the refusal");
        }
        outcomes.push_back(label + (updated ? " taken" : " kept " + stamp));
    }
    const double wall = std::chrono::duration<double>(Clock::now() - started).count();
    if (result.failures.empty()) {
        result.summary = "an update takes a version only after the whole version runs: an intact download is switched to, while an interrupted download (size mismatch) and a complete build that does not run are refused, current stays on " + stamp + ", and the previous build still runs (" + std::to_string(legs.size()) + " legs, " + std::to_string(static_cast<int>(wall)) + " s)";
    }
    return result;
#endif
}

}
