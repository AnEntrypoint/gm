#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <iosfwd>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "deoxidene/result.hpp"
#include "gm/json.hpp"
#include "gm/log.hpp"
#include "gm/verbs.hpp"

namespace gm::mcp {

using BodyRunner = std::function<deoxidene::Result<json::Value, std::string>(VerbTable&, std::string_view body,
                                                                             const std::filesystem::path& project_root, std::string_view format)>;
using LineWriter = std::function<void(std::string_view line)>;

struct ServerOptions {
    std::filesystem::path workspace;
    std::filesystem::path runs;
    std::filesystem::path skills;
    std::string task;
    std::optional<std::filesystem::path> run_dir;
    std::optional<int> max_steps;
    std::optional<int> max_inflight;
    bool supervised = false;
    bool child = false;
    bool protocol_2026_07_28 = false;
    std::string connection;
    std::string restart_reason = "resumed an open run without a restart reason";
    std::string version = GMNEW_MCP_VERSION;
    std::optional<std::uint64_t> job_lifetime_ms;
    std::optional<std::uint64_t> stuck_ms;
    std::optional<std::uint64_t> monitor_ms;
    std::uint64_t notice_ms = 180000;
    std::string wait_program = "gm";
    BodyRunner run_body;
    std::function<void(std::shared_ptr<RunLog> log)> on_run_open;
    std::function<json::Value()> job_snapshot;
    std::function<bool()> browser_held;
    std::function<void(const std::string& reason)> close_jobs;
    std::function<void(const std::string& reason, bool run_end)> release_leases;
    std::function<json::Value()> mcp_health;
    std::function<void()> flush_job_events;
    std::shared_ptr<std::function<std::optional<std::string>(const std::string& uri)>> serve_skill_hook;
};

std::string process_identity();
bool process_identity_alive(const std::string& identity);

class Server {
public:
    static deoxidene::Result<std::unique_ptr<Server>, std::string> open(VerbTable& verbs, ServerOptions options,
                                                                       LineWriter write);
    ~Server();

    void accept(std::string_view line);
    void dispatch(std::string_view line);
    void drain();
    void input_ended();

    struct State;

private:
    explicit Server(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

int serve_stream(std::istream& in, std::ostream& out, VerbTable& verbs, ServerOptions options);

int serve(std::istream& in, std::ostream& out, VerbTable& verbs, std::filesystem::path workspace,
          std::filesystem::path runs, std::filesystem::path skills, ServerOptions options = {});

std::string sha256_hex(std::string_view bytes);

std::optional<std::string> served_skill_text(const std::filesystem::path& skills, const std::string& uri);

void enqueue_pending(const RunLog& log, std::string_view kind, std::uint64_t seq);

}
