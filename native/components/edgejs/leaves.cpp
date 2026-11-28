#include "gm/leaves.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <map>
#include <optional>
#include <string>

#include "engine.hpp"
#include "gm/runcode.hpp"
#include "platform.hpp"

namespace gm {
namespace {

using engine::Session;
namespace fs = std::filesystem;

constexpr std::chrono::milliseconds leaf_call_deadline{3600000};

struct Leaf {
    platform::FileStamp key;
    std::optional<platform::FileStamp> good_key;
    fs::path good_copy;
    bool loaded = false;
    std::vector<VerbInfo> verbs;
    std::optional<std::string> unreported_error;
};

void start_deadline(Session& session) {
    const auto body = thread_body_controls();
    const std::chrono::milliseconds budget = body ? body->js_budget : leaf_call_deadline;
    session.deadline_budget = budget;
    session.deadline = engine::Clock::now() + budget;
}

std::string host_failure(std::string_view name, std::string_view detail) {
    return "host." + std::string(name) + " failed" + (detail.empty() ? std::string() : ": " + std::string(detail));
}

std::string call_host(const HostServices& host, std::string_view name, std::string_view args_text, bool& failed) {
    json::Value args(json::Object{});
    auto parsed = json::parse(args_text);
    if (parsed && !parsed->is_null()) args = std::move(*parsed);
    json::Value reply;
#if defined(__cpp_exceptions)
    try {
#endif
        if (auto extra = host.extra.find(std::string(name)); extra != host.extra.end()) {
            reply = extra->second(args);
        } else if (host.native != nullptr) {
            reply = host.native->call(name, args);
        } else {
            failed = true;
            return "host has no verb " + std::string(name);
        }
#if defined(__cpp_exceptions)
    } catch (const std::exception& err) {
        failed = true;
        return host_failure(name, err.what());
    } catch (...) {
        failed = true;
        return host_failure(name, {});
    }
#endif
    return json::dump(reply);
}

deoxidene::Result<json::Value, std::string> host_names(const HostServices& host) {
    json::Value names(json::Array{});
    for (const auto& [name, primitive] : host.extra) names.push(name);
    if (host.native != nullptr) {
#if defined(__cpp_exceptions)
        try {
#endif
            for (const auto& verb : host.native->list()) names.push(verb.name);
#if defined(__cpp_exceptions)
        } catch (const std::exception& err) {
            return deoxidene::Err<std::string>(std::string("the host verb list failed: ") + err.what());
        } catch (...) {
            return deoxidene::Err<std::string>("the host verb list failed");
        }
#endif
    }
    return names;
}

deoxidene::Result<std::string, std::string> run_leaf(const HostServices& host, const fs::path& file, std::string_view op, std::string_view name,
                                                     std::string args_json) {
    using Fail = deoxidene::Err<std::string>;
    Session session;
    session.host = &host;
    start_deadline(session);
    auto names = host_names(host);
    if (!names) return Fail(names.error());
    json::Value config;
    config.set("kind", std::string("leaf"));
    config.set("op", std::string(op));
    config.set("file", platform::absolute_path(file).generic_string());
    config.set("name", std::string(name));
    config.set("args", std::move(args_json));
    config.set("workspace", host.workspace.generic_string());
    config.set("runDir", host.run_dir.generic_string());
    config.set("hostNames", std::move(*names));
    auto run = engine::execute(session, std::move(config), [&](std::string_view call, std::string_view args, bool& failed) -> std::string {
        if (call == "console") return {};
        if (call.starts_with("host:")) return call_host(host, call.substr(std::string_view("host:").size()), args, failed);
        failed = true;
        return "the host has no call " + std::string(call);
    });
    if (!run) return Fail(run.error());
    switch (run->outcome) {
        case engine::Outcome::Fulfilled:
            return run->text;
        case engine::Outcome::Rejected:
            return Fail(engine::deadline_or(session, run->text));
        case engine::Outcome::Stopped:
            return Fail(engine::deadline_or(session, "the call did not finish"));
        case engine::Outcome::Unsettled:
            break;
    }
    return Fail("the leaf stopped before it returned");
}

deoxidene::Result<std::vector<VerbInfo>, std::string> read_metadata(const HostServices& host, const fs::path& file) {
    auto text = run_leaf(host, file, "metadata", {}, "{}");
    if (!text) return deoxidene::Err<std::string>(text.error());
    auto parsed = json::parse(*text);
    if (!parsed || !parsed->is_array()) return deoxidene::Err<std::string>("the leaf metadata is not a list");
    std::vector<VerbInfo> out;
    for (const json::Value& verb : parsed->as_array()) {
        VerbInfo info;
        const json::Value* name = verb.find("name");
        const json::Value* description = verb.find("description");
        const json::Value* schema = verb.find("inputSchema");
        info.name = name != nullptr && name->is_string() ? name->as_string() : std::string();
        info.description = description != nullptr && description->is_string() ? description->as_string() : std::string();
        info.input_schema_json = schema != nullptr && !schema->is_null() ? json::dump(*schema) : "{}";
        out.push_back(std::move(info));
    }
    return out;
}

json::Value run_leaf_verb(const HostServices& host, const fs::path& file, std::string_view name, const json::Value& args) {
    auto text = run_leaf(host, file, "call", name, json::dump(args));
    if (!text) return engine::failed_reply(text.error());
    auto parsed = json::parse(*text);
    if (!parsed) return engine::failed_reply(parsed.error());
    return std::move(*parsed);
}

std::string hex_of(std::string_view text) {
    std::uint64_t hash = 1469598103934665603ULL;
    for (const unsigned char c : text) {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    char out[17];
    std::snprintf(out, sizeof out, "%016llx", static_cast<unsigned long long>(hash));
    return out;
}

fs::path good_copy_of(const fs::path& file) {
    std::error_code ec;
    return fs::temp_directory_path(ec) / ("gm-leaves-" + std::to_string(platform::user_id())) / (hex_of(platform::absolute_path(file).generic_string()) + ".mjs");
}

}

struct LeafVerbs::State {
    std::filesystem::path leaves_dir;
    HostServices host;
    mutable platform::Mutex mutex;
    mutable std::map<std::filesystem::path, Leaf> leaves;
    mutable std::atomic<std::uint64_t> generation{0};

    void log_refusal(const std::filesystem::path& file, const std::string& error) const {
        auto log = host.extra.find("logAppend");
        if (log == host.extra.end()) return;
        json::Value fields;
        fields.set("leaf", file.generic_string());
        fields.set("error", error);
        json::Value event;
        event.set("kind", "leaf-refused");
        event.set("fields", std::move(fields));
#if defined(__cpp_exceptions)
        try {
#endif
            log->second(event);
#if defined(__cpp_exceptions)
        } catch (...) {
        }
#endif
    }

    std::vector<std::filesystem::path> leaf_files() const {
        std::vector<std::filesystem::path> files;
        for (auto& file : platform::regular_files_in(leaves_dir)) {
            if (file.extension() == ".mjs") files.push_back(file);
        }
        std::sort(files.begin(), files.end());
        return files;
    }

    void refresh_locked() const {
        auto files = leaf_files();
        for (auto it = leaves.begin(); it != leaves.end();) {
            if (std::find(files.begin(), files.end(), it->first) == files.end()) {
                it = leaves.erase(it);
                generation.fetch_add(1);
            } else {
                ++it;
            }
        }
        for (const auto& file : files) {
            auto key = platform::stamp_of(file);
            if (!key) continue;
            auto existing = leaves.find(file);
            if (existing != leaves.end() && existing->second.key == *key) continue;
            Leaf& leaf = leaves[file];
            const bool replacing = leaf.loaded;
            leaf.key = *key;
            auto loaded = load(file);
            if (!loaded) {
                leaf.unreported_error = file.filename().string() + " does not load, so its last good code is kept: " + loaded.error();
                log_refusal(file, loaded.error());
                continue;
            }
            leaf.good_key = *key;
            leaf.good_copy = good_copy_of(file);
            keep_copy(file, leaf.good_copy);
            leaf.loaded = true;
            leaf.verbs = std::move(*loaded);
            leaf.unreported_error.reset();
            if (replacing) generation.fetch_add(1);
        }
    }

    static void keep_copy(const std::filesystem::path& file, const std::filesystem::path& copy) {
        std::error_code ec;
        std::filesystem::create_directories(copy.parent_path(), ec);
        std::filesystem::copy_file(file, copy, std::filesystem::copy_options::overwrite_existing, ec);
    }

    deoxidene::Result<std::vector<VerbInfo>, std::string> load(const std::filesystem::path& file) const {
        if (!platform::read_file(file)) return deoxidene::Err<std::string>("the file cannot be read");
        return read_metadata(host, file);
    }
};

LeafVerbs::LeafVerbs(std::filesystem::path leaves_dir, const HostServices& host) : state_(std::make_unique<State>()) {
    state_->leaves_dir = std::move(leaves_dir);
    state_->host = host;
}

LeafVerbs::~LeafVerbs() = default;

std::vector<VerbInfo> LeafVerbs::list() const {
    platform::LockGuard<platform::Mutex> lock(state_->mutex);
    state_->refresh_locked();
    std::vector<VerbInfo> out;
    for (const auto& [file, leaf] : state_->leaves) {
        out.insert(out.end(), leaf.verbs.begin(), leaf.verbs.end());
    }
    return out;
}

json::Value LeafVerbs::call(std::string_view name, const json::Value& args) {
    std::filesystem::path import_path;
    HostServices host;
    {
        platform::LockGuard<platform::Mutex> lock(state_->mutex);
        host = state_->host;
        state_->refresh_locked();
        for (auto& [file, leaf] : state_->leaves) {
            bool owns = std::any_of(leaf.verbs.begin(), leaf.verbs.end(), [&](const VerbInfo& verb) { return verb.name == name; });
            if (!owns) continue;
            if (leaf.unreported_error) {
                std::string error = std::move(*leaf.unreported_error);
                leaf.unreported_error.reset();
                return engine::failed_reply(std::move(error));
            }
            if (!leaf.loaded) continue;
            const auto current = platform::stamp_of(file);
            import_path = current && leaf.good_key && *current == *leaf.good_key ? file : leaf.good_copy;
            break;
        }
        if (import_path.empty()) {
            std::string error = "unknown verb: " + std::string(name);
            for (const auto& [file, leaf] : state_->leaves) {
                if (!leaf.loaded) error += "; " + file.filename().string() + " does not load";
            }
            return engine::failed_reply(std::move(error));
        }
    }
    return run_leaf_verb(host, import_path, name, args);
}

void LeafVerbs::set_run_dir(std::filesystem::path run_dir) {
    platform::LockGuard<platform::Mutex> lock(state_->mutex);
    state_->host.run_dir = std::move(run_dir);
}

std::uint64_t LeafVerbs::generation() const {
    platform::LockGuard<platform::Mutex> lock(state_->mutex);
    state_->refresh_locked();
    return state_->generation.load();
}

}
