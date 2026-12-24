#include "gm/mcpclient.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <thread>

#include "client.hpp"
#include "config.hpp"

namespace gm::mcpclient {

namespace {

constexpr std::size_t MAX_DEPTH = 2;
constexpr std::size_t DESCRIPTION_UNITS = 300;

std::size_t sequence_length(unsigned char lead) {
    if (lead < 0x80) return 1;
    if (lead >= 0xF0) return 4;
    if (lead >= 0xE0) return 3;
    if (lead >= 0xC0) return 2;
    return 1;
}

std::string identifier_of(const std::string& text) {
    std::string out;
    for (std::size_t at = 0; at < text.size();) {
        const auto lead = static_cast<unsigned char>(text[at]);
        const std::size_t length = sequence_length(lead);
        const bool word = length == 1 && ((lead >= 'A' && lead <= 'Z') || (lead >= 'a' && lead <= 'z') || (lead >= '0' && lead <= '9') || lead == '_');
        if (word) out.push_back(static_cast<char>(lead));
        else out.append(length == 4 ? 2 : 1, '_');
        at += length;
    }
    return out;
}

std::string verb_name(const std::string& server, const std::string& tool) {
    const std::string prefix = identifier_of(server) + "_";
    const std::string own = identifier_of(tool);
    const std::string name = own.starts_with(prefix) ? own : prefix + own;
    return !name.empty() && name[0] >= '0' && name[0] <= '9' ? "mcp_" + name : name;
}

std::string verb_prefix(const std::string& server) { return verb_name(server, std::string()); }

std::string short_text(const std::string& text) {
    std::size_t units = 0;
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t length = sequence_length(static_cast<unsigned char>(text[at]));
        const std::size_t cost = length == 4 ? 2 : 1;
        if (units + cost > DESCRIPTION_UNITS) return text.substr(0, at) + "...";
        units += cost;
        at += length;
    }
    return text;
}

std::string describe(const std::string& server, const json::Value& tool, const std::string& name) {
    const json::Value* description = tool.find("description");
    const json::Value* title = tool.find("title");
    std::string text = name;
    if (description != nullptr && description->is_string()) text = description->as_string();
    else if (title != nullptr && title->is_string()) text = title->as_string();
    return short_text(text) + " (MCP server " + server + ", tool " + name + ")";
}

std::size_t depth_of(const char* text) {
    if (text == nullptr) return 0;
    const long parsed = std::strtol(text, nullptr, 10);
    return parsed > 0 ? static_cast<std::size_t>(parsed) : 0;
}

}

std::size_t depth_from_environment() { return depth_of(std::getenv("GMNEW_MCP_DEPTH")); }

struct Route {
    StdioClient* client = nullptr;
    std::string tool;
};

namespace {

constexpr std::uint64_t RETRY_FIRST_MS = 2000;
constexpr std::uint64_t RETRY_CAP_MS = 60000;
constexpr std::uint64_t MISSING_COMMAND_ATTEMPTS = 3;

struct Health {
    std::string error;
    std::uint64_t attempts = 0;
    std::chrono::steady_clock::time_point next_attempt;
    bool gave_up = false;
};

std::chrono::milliseconds retry_delay(std::uint64_t attempts) {
    std::uint64_t delay = RETRY_FIRST_MS;
    for (std::uint64_t step = 1; step < attempts && delay < RETRY_CAP_MS; ++step) delay *= 2;
    return std::chrono::milliseconds(std::min(delay, RETRY_CAP_MS));
}

std::int64_t remaining_ms(const Health& entry) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(entry.next_attempt - std::chrono::steady_clock::now()).count();
    return std::max<std::int64_t>(0, left);
}

std::string down_text(const std::string& server, const Health& entry) {
    if (entry.gave_up) return "MCP server " + server + " is not running: " + entry.error + "; gm stopped retrying after " + std::to_string(entry.attempts) + " attempts, so it stays down until gm restarts";
    return "MCP server " + server + " is not running: " + entry.error + "; gm retries it, the next try in " + std::to_string(remaining_ms(entry)) + " ms";
}

std::optional<std::vector<json::Value>> read_tool_cache(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    std::ostringstream text;
    text << in.rdbuf();
    auto parsed = json::parse(text.str());
    if (!parsed || !parsed->is_object()) return std::nullopt;
    const json::Value* tools = parsed->find("tools");
    if (tools == nullptr || !tools->is_array()) return std::nullopt;
    return tools->as_array();
}

void write_tool_cache(const std::filesystem::path& file, const std::vector<json::Value>& tools) {
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    const std::filesystem::path partial = file.string() + ".partial-" + std::to_string(std::hash<std::thread::id>{}(std::this_thread::get_id()));
    {
        std::ofstream out(partial, std::ios::binary | std::ios::trunc);
        out << json::dump(json::Value(json::Object{{"tools", json::Value(json::Array(tools))}}));
        out.close();
        if (!out) {
            std::filesystem::remove(partial, ec);
            return;
        }
    }
    std::filesystem::rename(partial, file, ec);
    if (ec) std::filesystem::remove(partial, ec);
}

}

struct McpVerbs::Impl {
    Emit emit;
    std::set<std::string, std::less<>> reserved;
    std::vector<std::unique_ptr<StdioClient>> clients;
    std::thread starter;
    std::mutex mutex;
    std::condition_variable ready_changed;
    bool ready = false;
    std::vector<VerbInfo> verbs;
    std::map<std::string, Route, std::less<>> routes;
    std::set<std::string> announced_skips;
    std::filesystem::path tool_cache;
    std::map<std::string, Health, std::less<>> health;
    std::vector<std::thread> retriers;
    std::condition_variable wake;
    std::mutex rebuild_mutex;
    bool stopping = false;

    void announce(std::string_view kind, json::Value fields) const {
        if (emit) emit(kind, std::move(fields));
    }

    void start_all() {
        std::vector<std::optional<std::string>> results(clients.size());
        std::vector<std::thread> connects;
        for (std::size_t i = 0; i < clients.size(); ++i) {
            if (clients[i]->preloaded() && clients[i]->spec().lazy) continue;
            connects.emplace_back([c = clients[i].get(), &result = results[i]] { result = c->connect(false); });
        }
        for (std::thread& connect : connects) connect.join();
        cache_discovered();
        build_routes();
        std::vector<StdioClient*> failed;
        {
            std::lock_guard lock(mutex);
            ready = true;
            for (std::size_t i = 0; i < clients.size(); ++i) {
                if (!results[i]) continue;
                health[clients[i]->spec().name] = Health{*results[i], 1, std::chrono::steady_clock::now() + retry_delay(1)};
                failed.push_back(clients[i].get());
            }
        }
        ready_changed.notify_all();
        for (StdioClient* client : failed) retriers.emplace_back([this, client] { retry(client); });
    }

    void retry(StdioClient* client) {
        const std::string name = client->spec().name;
        for (;;) {
            {
                std::unique_lock lock(mutex);
                const auto due = health.at(name).next_attempt;
                if (wake.wait_until(lock, due, [this] { return stopping; })) return;
            }
            const std::optional<std::string> error = client->connect(false, true);
            if (!error) {
                {
                    std::lock_guard lock(mutex);
                    health.erase(name);
                }
                cache_discovered();
                build_routes();
                return;
            }
            std::lock_guard lock(mutex);
            Health& entry = health.at(name);
            entry.error = *error;
            entry.attempts += 1;
            if (client->spawn_failed() && entry.attempts >= MISSING_COMMAND_ATTEMPTS) {
                entry.gave_up = true;
                return;
            }
            entry.next_attempt = std::chrono::steady_clock::now() + retry_delay(entry.attempts);
        }
    }

    std::optional<std::string> down_reason(std::string_view name) {
        std::lock_guard lock(mutex);
        for (const auto& [server, entry] : health) {
            if (name.starts_with(verb_prefix(server))) return down_text(server, entry);
        }
        return std::nullopt;
    }

    json::Value invoke(StdioClient* client, const std::string& tool, const json::Value& args) {
        const std::string server = client->spec().name;
        bool down = false;
        {
            std::lock_guard lock(mutex);
            const auto found = health.find(server);
            if (found != health.end()) {
                if (found->second.gave_up || remaining_ms(found->second) > 0) {
                    json::Value reply;
                    reply.set("ok", false).set("error", down_text(server, found->second));
                    return reply;
                }
                down = true;
            }
        }
        return client->call_tool(tool, args.is_null() ? json::Value(json::Object{}) : args, down);
    }

    void cache_discovered() const {
        if (tool_cache.empty()) return;
        for (const std::unique_ptr<StdioClient>& client : clients) {
            if ((client->preloaded() && client->spec().lazy) || client->tools().empty()) continue;
            write_tool_cache(tool_cache / (client->spec().name + ".json"), client->tools());
        }
    }

    void build_routes() {
        std::lock_guard rebuild(rebuild_mutex);
        std::vector<VerbInfo> built;
        std::map<std::string, Route, std::less<>> table;
        for (const std::unique_ptr<StdioClient>& client : clients) {
            const ServerSpec& spec = client->spec();
            for (const json::Value& tool : client->tools()) {
                const json::Value* name_value = tool.find("name");
                if (name_value == nullptr || !name_value->is_string()) continue;
                const std::string tool_name = name_value->as_string();
                const std::string verb = verb_name(spec.name, tool_name);
                if (std::find(spec.deny.begin(), spec.deny.end(), tool_name) != spec.deny.end()) {
                    skip(spec.name, tool_name, verb, "the server entry denies it");
                    continue;
                }
                if (reserved.count(verb) != 0 || table.count(verb) != 0) {
                    skip(spec.name, tool_name, verb, reserved.count(verb) != 0 ? "the name is a gm verb" : "the name is another MCP tool");
                    continue;
                }
                table.emplace(verb, Route{client.get(), tool_name});
                const json::Value* schema = tool.find("inputSchema");
                json::Value fallback{json::Object{}};
                fallback.set("type", "object");
                built.push_back({verb, describe(spec.name, tool, tool_name), json::dump(schema != nullptr ? *schema : fallback)});
            }
        }
        std::lock_guard lock(mutex);
        verbs = std::move(built);
        routes = std::move(table);
    }

    void release_leases(const std::string& reason, bool run_end) {
        for (const std::unique_ptr<StdioClient>& client : clients) {
            if (client->spec().lazy && (!run_end || client->spec().release_at_run_end)) client->release(reason);
        }
    }

    void skip(const std::string& server, const std::string& tool, const std::string& verb, const std::string& reason) {
        const std::string key = server + ":" + tool + ":" + verb + ":" + reason;
        {
            std::lock_guard lock(mutex);
            if (!announced_skips.insert(key).second) return;
        }
        json::Value fields;
        fields.set("server", server).set("tool", tool).set("verb", verb).set("reason", reason);
        announce("mcp-tool-skipped", std::move(fields));
    }
};

McpVerbs::McpVerbs(Options options) : impl_(std::make_unique<Impl>()) {
    impl_->emit = std::move(options.emit);
    impl_->reserved = std::move(options.reserved);
    impl_->tool_cache = options.tool_cache;
    ConfigReading reading = read_servers(options.config_files, options.workspace);
    for (const std::string& problem : reading.problems) {
        json::Value fields;
        fields.set("problem", problem);
        impl_->announce("mcp-config", std::move(fields));
    }
    std::vector<ServerSpec> specs = std::move(reading.servers);
    if (options.depth >= MAX_DEPTH) {
        if (!specs.empty()) {
            json::Value fields;
            fields.set("problem", "servers are not started at MCP depth " + std::to_string(options.depth) + ", the limit is " + std::to_string(MAX_DEPTH));
            impl_->announce("mcp-config", std::move(fields));
        }
        specs.clear();
    }
    for (ServerSpec& spec : specs) {
        const std::string name = spec.name;
        auto client = std::make_unique<StdioClient>(std::move(spec), options.depth, impl_->emit, options.resolve_argv);
        if (!options.tool_cache.empty()) {
            if (auto tools = read_tool_cache(options.tool_cache / (name + ".json"))) client->preload_tools(std::move(*tools));
        }
        impl_->clients.push_back(std::move(client));
    }
    impl_->build_routes();
    impl_->starter = std::thread([impl = impl_.get()] { impl->start_all(); });
}

McpVerbs::~McpVerbs() {
    if (!impl_) return;
    {
        std::lock_guard lock(impl_->mutex);
        impl_->stopping = true;
    }
    impl_->wake.notify_all();
    for (const std::unique_ptr<StdioClient>& client : impl_->clients) client->stop();
    if (impl_->starter.joinable()) impl_->starter.join();
    for (std::thread& retrier : impl_->retriers) retrier.join();
}

json::Value McpVerbs::health() const {
    std::lock_guard lock(impl_->mutex);
    json::Value rows{json::Array{}};
    for (const auto& [server, entry] : impl_->health) {
        json::Value row;
        row.set("server", server).set("state", "down").set("error", entry.error).set("attempts", entry.attempts).set("retryInMs", static_cast<std::uint64_t>(entry.gave_up ? 0 : remaining_ms(entry)));
        rows.push(row);
    }
    return rows;
}

void McpVerbs::release_leases(const std::string& reason, bool run_end) { impl_->release_leases(reason, run_end); }

bool McpVerbs::serves(std::string_view name) const {
    std::lock_guard lock(impl_->mutex);
    return impl_->routes.find(name) != impl_->routes.end();
}

std::vector<VerbInfo> McpVerbs::list() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->verbs;
}

json::Value McpVerbs::call(std::string_view name, const json::Value& args) {
    StdioClient* client = nullptr;
    std::string tool;
    {
        std::lock_guard lock(impl_->mutex);
        const auto found = impl_->routes.find(name);
        if (found != impl_->routes.end()) {
            client = found->second.client;
            tool = found->second.tool;
        }
    }
    if (client == nullptr) {
        json::Value reply;
        reply.set("ok", false).set("error", impl_->down_reason(name).value_or("unknown tool: " + std::string(name)));
        return reply;
    }
    return impl_->invoke(client, tool, args);
}

json::Value McpVerbs::call_sibling(std::string_view sibling, std::string_view tool, const json::Value& args) {
    StdioClient* client = nullptr;
    {
        std::lock_guard lock(impl_->mutex);
        const auto found = impl_->routes.find(sibling);
        if (found != impl_->routes.end()) client = found->second.client;
    }
    if (client == nullptr) {
        json::Value reply;
        reply.set("ok", false).set("error", "unknown tool: " + std::string(sibling));
        return reply;
    }
    return impl_->invoke(client, std::string(tool), args);
}

void McpVerbs::wait_for(std::string_view name) const {
    if (impl_->reserved.contains(name)) return;
    {
        std::lock_guard lock(impl_->mutex);
        if (impl_->routes.contains(name)) return;
        bool downstream = false;
        for (const std::unique_ptr<StdioClient>& client : impl_->clients) {
            if (name.starts_with(verb_prefix(client->spec().name))) {
                downstream = true;
                break;
            }
        }
        if (!downstream) return;
    }
    wait_ready();
}

void McpVerbs::wait_ready() const {
    std::unique_lock lock(impl_->mutex);
    impl_->ready_changed.wait(lock, [this] { return impl_->ready; });
}

void McpVerbs::wait_ready_for(std::chrono::milliseconds budget) const {
    std::unique_lock lock(impl_->mutex);
    impl_->ready_changed.wait_for(lock, budget, [this] { return impl_->ready; });
}

}
