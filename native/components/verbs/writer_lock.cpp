#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <csignal>
#include <sys/types.h>
#include <unistd.h>
#endif

#include "core_internal.hpp"

namespace gm::core {
namespace {

namespace fs = std::filesystem;

constexpr std::int64_t kStaleSeconds = 900;

struct Entry {
    fs::path file;
    std::string owner;
    std::string path;
};

fs::path lock_dir(const fs::path& workspace) {
    fs::path root = workspace;
    if (!root.has_filename()) root = root.parent_path();
    return workspace / ".gm" / "locks" / (root.filename().string() + ".paths");
}

std::string encode_name(const std::string& path) {
    std::string out;
    for (const char c : path) {
        if (c == '%') {
            out += "%25";
        } else if (c == '/') {
            out += "%2F";
        } else {
            out += c;
        }
    }
    return out;
}

std::string text_field(const json::Value& record, std::string_view key) {
    const json::Value* value = record.find(key);
    return value != nullptr && value->is_string() ? value->as_string() : std::string();
}

bool has_parent_segment(const std::string& text) {
    std::string piece;
    for (const char c : text + '/') {
        if (c == '/' || c == '\\') {
            if (piece == "..") return true;
            piece.clear();
        } else {
            piece += c;
        }
    }
    return false;
}

bool overlaps(const std::string& a, const std::string& b) {
    return a == b || a.starts_with(b + "/") || b.starts_with(a + "/");
}

std::optional<json::Value> repo_relative(const json::Value& item, std::string& out) {
    if (!item.is_string()) return failure("paths must be a non-empty array of strings");
    const std::string& text = item.as_string();
    if (is_absolute(text)) return refusal("absolute path " + text);
    if (has_parent_segment(text)) return refusal("path leaves the workspace: " + text);
    out = normalize_path(text);
    if (out.empty()) return refusal("path names the whole workspace: " + text);
    return std::nullopt;
}

long own_pid() {
#ifdef _WIN32
    return static_cast<long>(_getpid());
#else
    return static_cast<long>(getpid());
#endif
}

bool process_gone(double pid) {
#ifdef _WIN32
    (void)pid;
    return false;
#else
    return ::kill(static_cast<pid_t>(pid), 0) == -1 && errno == ESRCH;
#endif
}

bool is_stale(const fs::path& file, const json::Value& record) {
    std::error_code ec;
    const auto written = fs::last_write_time(file, ec);
    if (ec) return true;
    const auto age = std::chrono::duration_cast<std::chrono::seconds>(fs::file_time_type::clock::now() - written);
    if (age.count() > kStaleSeconds) return true;
    const json::Value* pid = record.find("pid");
    if (pid == nullptr || !is_whole_number(pid) || pid->as_number() < 1) return true;
    return process_gone(pid->as_number());
}

std::vector<Entry> scan(const fs::path& dir) {
    std::vector<Entry> live;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return live;
    for (const auto& item : fs::directory_iterator(dir)) {
        if (!item.is_regular_file()) continue;
        std::ifstream in(item.path(), std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        auto parsed = json::parse(text);
        if (!parsed || !parsed->is_object() || text_field(*parsed, "owner").empty() || text_field(*parsed, "path").empty() || is_stale(item.path(), *parsed)) {
            fs::remove(item.path(), ec);
            continue;
        }
        live.push_back(Entry{item.path(), text_field(*parsed, "owner"), text_field(*parsed, "path")});
    }
    return live;
}

bool write_lock(const fs::path& file, const std::string& body, std::vector<fs::path>& created) {
    const bool exists = fs::exists(file);
    std::FILE* out = std::fopen(file.string().c_str(), exists ? "wb" : "wbx");
    if (out == nullptr) return false;
    if (!exists) created.push_back(file);
    const std::size_t written = std::fwrite(body.data(), 1, body.size(), out);
    std::fclose(out);
    return written == body.size();
}

void rollback(const std::vector<fs::path>& created) {
    std::error_code ec;
    for (const auto& file : created) fs::remove(file, ec);
}

json::Value acquire(const json::Value& args, const fs::path& workspace) {
    const json::Value* paths = present(args, "paths");
    if (paths == nullptr || !paths->is_array() || paths->as_array().empty()) return failure("paths must be a non-empty array of strings");
    const json::Value* owner = present(args, "owner");
    if (owner == nullptr || !owner->is_string() || owner->as_string().empty()) return failure("owner must be a non-empty string");
    const json::Value* pid = present(args, "pid");
    if (pid != nullptr && (!is_whole_number(pid) || pid->as_number() < 1)) return failure("pid must be a whole number above 0");
    const json::Value* label = present(args, "label");
    if (label != nullptr && !label->is_string()) return failure("label must be a string");

    std::vector<std::string> rels;
    for (const auto& item : paths->as_array()) {
        std::string rel;
        if (auto refused = repo_relative(item, rel)) return *refused;
        rels.push_back(rel);
    }

    const std::string& name = owner->as_string();
    const fs::path dir = lock_dir(workspace);
    std::error_code ec;
    fs::create_directories(dir, ec);
    const std::vector<Entry> live = scan(dir);
    for (const auto& rel : rels) {
        for (const auto& entry : live) {
            if (entry.owner == name || !overlaps(rel, entry.path)) continue;
            json::Value reply;
            reply.set("ok", false);
            reply.set("error", "refused: " + rel + " is locked by " + entry.owner + " (" + entry.path + ")");
            reply.set("holder", entry.owner);
            reply.set("path", rel);
            return reply;
        }
    }

    const double holder_pid = pid != nullptr ? pid->as_number() : static_cast<double>(own_pid());
    const std::string since = iso_now();
    const std::string note = label != nullptr ? label->as_string() : std::string();
    std::vector<fs::path> created;
    json::Array locked;
    for (const auto& rel : rels) {
        json::Value record{json::Object{}};
        record.set("owner", name);
        record.set("pid", holder_pid);
        record.set("since", since);
        record.set("label", note);
        record.set("path", rel);
        if (!write_lock(dir / encode_name(rel), json::dump(record) + "\n", created)) {
            rollback(created);
            return failure("could not write the lock for " + rel);
        }
        locked.emplace_back(rel);
    }
    json::Value reply;
    reply.set("ok", true);
    reply.set("paths", std::move(locked));
    return reply;
}

json::Value release(const json::Value& args, const fs::path& workspace) {
    const json::Value* paths = present(args, "paths");
    const json::Value* owner = present(args, "owner");
    if (paths == nullptr && owner == nullptr) return failure("writer_unlock needs paths, owner or both");
    if (owner != nullptr && (!owner->is_string() || owner->as_string().empty())) return failure("owner must be a non-empty string");
    std::vector<std::string> rels;
    if (paths != nullptr) {
        if (!paths->is_array() || paths->as_array().empty()) return failure("paths must be a non-empty array of strings");
        for (const auto& item : paths->as_array()) {
            std::string rel;
            if (auto refused = repo_relative(item, rel)) return *refused;
            rels.push_back(rel);
        }
    }
    int removed = 0;
    for (const auto& entry : scan(lock_dir(workspace))) {
        if (owner != nullptr && entry.owner != owner->as_string()) continue;
        if (paths != nullptr && std::find(rels.begin(), rels.end(), entry.path) == rels.end()) continue;
        std::error_code ec;
        if (fs::remove(entry.file, ec)) ++removed;
    }
    json::Value reply;
    reply.set("ok", true);
    reply.set("removed", removed);
    return reply;
}

}

bool is_writer_lock_verb(std::string_view name) {
    return name == "writer_lock" || name == "writer_unlock";
}

json::Value writer_lock_call(std::string_view name, const json::Value& args, const fs::path& workspace) {
    return name == "writer_lock" ? acquire(args, workspace) : release(args, workspace);
}

}
