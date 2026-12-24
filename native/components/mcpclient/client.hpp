#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <vector>

#include "config.hpp"
#include "gm/json.hpp"

namespace gm::mcpclient {

struct Core;

class StdioClient {
public:
    StdioClient(ServerSpec spec, std::size_t depth, Emit emit, ResolveArgv resolve_argv);
    ~StdioClient();
    StdioClient(const StdioClient&) = delete;
    StdioClient& operator=(const StdioClient&) = delete;

    std::optional<std::string> connect(bool again, bool single_attempt = false);
    const ServerSpec& spec() const;
    std::vector<json::Value> tools() const;
    json::Value call_tool(const std::string& tool, const json::Value& args, bool single_attempt = false);
    void preload_tools(std::vector<json::Value> tools);
    bool preloaded() const { return preloaded_; }
    bool spawn_failed() const { return spawn_failed_; }
    void stop();
    bool release(const std::string& reason);

private:
    std::shared_ptr<Core> core_;
    std::mutex start_mutex_;
    std::shared_mutex use_;
    mutable std::mutex tools_mutex_;
    std::vector<json::Value> tools_;
    bool preloaded_ = false;
    std::atomic<bool> spawn_failed_{false};
};

}
