#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "deoxidene/result.hpp"

namespace gm::proc {

struct Outcome {
    bool started = false;
    int exit_code = -1;
    int signal = 0;
    long long pid = 0;
    bool timed_out = false;
    std::string out;
    std::string err;
    std::string launcher;
};

struct RunOptions {
    std::filesystem::path cwd;
    std::optional<std::vector<std::string>> env;
    std::string_view stdin_text;
    std::uint64_t timeout_ms = 0;
    int kill_signal = 0;
};

Outcome run(const std::vector<std::string>& argv, const RunOptions& options);

Outcome run(const std::vector<std::string>& argv, const std::filesystem::path& cwd = {},
            std::string_view stdin_text = {}, std::uint64_t timeout_ms = 0);

std::vector<std::string> environment_with(const std::vector<std::pair<std::string, std::string>>& overrides);

Outcome shell(std::string_view command, const std::filesystem::path& cwd = {}, std::uint64_t timeout_ms = 0,
              const std::vector<std::pair<std::string, std::string>>& env = {});

const char* signal_name(int signal_number);

std::filesystem::path current_executable();

struct ProcessRow {
    long long pid = 0;
    long long parent = 0;
    bool zombie = false;
};

std::vector<ProcessRow> process_table();
std::filesystem::path process_exe(long long pid);
std::string read_text_of(const std::string& path);
std::vector<std::string> command_of(long long pid);
long long start_time_of(long long pid);
long long resident_kb(long long pid);

struct SwapSample {
    long long in = 0;
    long long out = 0;
};

std::optional<SwapSample> parse_vmstat(const std::string& text);
bool swap_gate_open(const SwapSample& sample);
bool wait_for_gate(std::uint64_t limit_ms);

unsigned long hidden_creation_flags(unsigned long flags);

#if defined(_WIN32)
long long parent_pid_of_self();
#endif

using Owner = std::uint64_t;

class OwnerScope {
public:
    explicit OwnerScope(Owner owner, std::filesystem::path ledger = {});
    ~OwnerScope();
    OwnerScope(const OwnerScope&) = delete;
    OwnerScope& operator=(const OwnerScope&) = delete;

private:
    Owner previous_;
    std::filesystem::path previous_ledger_;
};

void kill_owned(Owner owner);
#if !defined(_WIN32)
void signal_session(long long leader, int signal_number);

inline constexpr std::string_view kTreeMarkVariable = "GMNEW_JOB_TREE";

struct ProcessTree {
    long long leader = 0;
    long long leader_start = 0;
    std::string mark;
};

std::size_t stop_process_tree(const ProcessTree& tree, std::chrono::milliseconds grace);
#endif
void reap_ledger(const std::filesystem::path& ledger);
void reap_ledgers(const std::filesystem::path& dir);

struct SpawnOptions {
    std::filesystem::path cwd;
    std::vector<std::pair<std::string, std::string>> env;
    bool own_group = false;
    bool capture_stderr = false;

    SpawnOptions(std::filesystem::path dir = {}) : cwd(std::move(dir)) {}
};

class Child {
public:
    static deoxidene::Result<std::shared_ptr<Child>, std::string> spawn(const std::vector<std::string>& argv,
                                                                        const SpawnOptions& options = {});
    ~Child();
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;

    bool write_line(std::string_view line);
    std::optional<std::string> read_line();
    std::optional<std::string> read_error_chunk();
    void close_input();
    void terminate();
    void kill();
    std::optional<int> wait_for(std::chrono::milliseconds timeout);
    long long pid() const;

private:
    Child() = default;
    struct Handles;
    std::unique_ptr<Handles> handles_;
    std::mutex write_mutex_;
    std::mutex wait_mutex_;
    std::string read_buffer_;
    std::optional<int> exit_code_;
    bool own_group_ = false;
};

}
