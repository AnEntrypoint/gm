#include "ephemeral.hpp"

#include <algorithm>
#include <fstream>
#include <set>
#include <system_error>

#include "core_internal.hpp"
#include "gm/proc.hpp"

namespace gm::core {
namespace {

constexpr const char* kMarks = ".keep";

json::Value ok_reply(std::string output) {
    json::Value reply;
    reply.set("ok", true);
    reply.set("output", std::move(output));
    return reply;
}

json::Value fail_reply(std::string message) {
    json::Value reply;
    reply.set("ok", false);
    reply.set("error", std::move(message));
    return reply;
}

bool safe_name(const std::string& name) {
    if (name.empty() || name == "." || name == "..") return false;
    return name.find('/') == std::string::npos && name.find('\\') == std::string::npos && name != kMarks;
}

std::filesystem::path area_of(const std::filesystem::path& workspace, const std::string& run) {
    return workspace / "work" / "ephemeral" / run;
}

std::string text_arg(const json::Value& args, const char* key) {
    const json::Value* value = args.find(key);
    return value != nullptr && value->is_string() ? value->as_string() : std::string();
}

bool flag_arg(const json::Value& args, const char* key) {
    const json::Value* value = args.find(key);
    return value != nullptr && value->is_bool() && value->as_bool();
}

std::set<std::string> kept_names(const std::filesystem::path& dir) {
    std::set<std::string> kept;
    std::ifstream in(dir / kMarks);
    for (std::string line; std::getline(in, line);) {
        if (!line.empty()) kept.insert(line);
    }
    return kept;
}

}

std::vector<std::string> unmarked_assets(const std::filesystem::path& workspace, const std::string& run) {
    std::vector<std::string> left;
    std::error_code ec;
    const std::filesystem::path root = workspace / "work" / "ephemeral";
    if (!std::filesystem::is_directory(root, ec)) return left;
    for (const auto& area : std::filesystem::directory_iterator(root, ec)) {
        if (!area.is_directory(ec)) continue;
        const auto kept = kept_names(area.path());
        for (const auto& entry : std::filesystem::directory_iterator(area.path(), ec)) {
            const std::string name = entry.path().filename().string();
            if (name == kMarks || kept.count(name) != 0) continue;
            left.push_back(area.path().filename().string() + "/" + name);
        }
    }
    std::sort(left.begin(), left.end());
    return left;
}

bool is_ephemeral_verb(std::string_view name) {
    return name == "tdd_begin" || name == "tdd_add" || name == "tdd_run" || name == "tdd_clean";
}

json::Value ephemeral_call(std::string_view name, const json::Value& args, const std::filesystem::path& workspace, LockedLog& log) {
    (void)log;
    const std::string run = text_arg(args, "run").empty() ? std::string("current") : text_arg(args, "run");
    if (!safe_name(run)) return fail_reply("run must be a plain name, not a path");
    const std::filesystem::path dir = area_of(workspace, run);
    std::error_code ec;

    if (name == "tdd_begin") {
        std::filesystem::create_directories(dir, ec);
        if (ec) return fail_reply("cannot create " + dir.string() + ": " + ec.message());
        return ok_reply("ephemeral area " + dir.string() + " is ready");
    }

    if (name == "tdd_add") {
        const std::string asset = text_arg(args, "name");
        if (!safe_name(asset)) return fail_reply("name must be a plain file name");
        if (!std::filesystem::is_directory(dir, ec)) return fail_reply("no ephemeral area for run " + run + ": call tdd_begin first");
        {
            std::ofstream out(dir / asset, std::ios::binary | std::ios::trunc);
            out << text_arg(args, "body");
        }
        if (flag_arg(args, "keep")) {
            std::ofstream marks(dir / kMarks, std::ios::app);
            marks << asset << "\n";
        }
        return ok_reply("added " + asset + (flag_arg(args, "keep") ? " (kept)" : ""));
    }

    if (name == "tdd_run") {
        if (!std::filesystem::is_directory(dir, ec)) return fail_reply("no ephemeral area for run " + run);
        const auto kept = kept_names(dir);
        std::vector<std::string> rows;
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            const std::string file = entry.path().filename().string();
            if (file == kMarks) continue;
            rows.push_back(file + (kept.count(file) != 0 ? " kept" : " unmarked"));
        }
        std::sort(rows.begin(), rows.end());
        std::string out;
        for (const auto& row : rows) out += (out.empty() ? "" : "\n") + row;
        return ok_reply(out.empty() ? "no assets" : out);
    }

    if (name == "tdd_clean") {
        if (!std::filesystem::is_directory(dir, ec)) return ok_reply("no ephemeral area for run " + run + "; nothing removed");
        const auto kept = kept_names(dir);
        std::vector<std::string> removed;
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            const std::string file = entry.path().filename().string();
            if (file == kMarks || kept.count(file) != 0) continue;
            std::filesystem::remove(entry.path(), ec);
            if (!ec) removed.push_back(file);
        }
        std::sort(removed.begin(), removed.end());
        std::string out = "removed " + std::to_string(removed.size());
        for (const auto& file : removed) out += "; " + file;
        return ok_reply(out);
    }

    return fail_reply("unknown ephemeral verb " + std::string(name));
}

}

namespace gm {

std::vector<std::string> ephemeral_unmarked(const std::filesystem::path& workspace, const std::string& run) {
    return core::unmarked_assets(workspace, run);
}

}
