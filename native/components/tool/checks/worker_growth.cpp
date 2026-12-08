#include "gm/tool.hpp"
#include "support.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <thread>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace gm::tool {
namespace {

namespace fs = std::filesystem;

constexpr int kWarm = 100;
constexpr int kCalls = 400;
constexpr int kWindows = 3;
constexpr int kQuietWaitSeconds = 600;

constexpr long long kLimitKb = 2048;

std::string join(const std::vector<long long>& values) {
    std::string text;
    for (long long value : values) text += (text.empty() ? "" : " ") + std::to_string(value);
    return text;
}

}

#if !defined(_WIN32)
double worker_growth_host_load_per_core() {
    std::ifstream in("/proc/loadavg");
    double one_minute = -1;
    in >> one_minute;
    const long cores = std::max(1L, sysconf(_SC_NPROCESSORS_ONLN));
    return one_minute < 0 ? -1 : one_minute / static_cast<double>(cores);
}
#else
double worker_growth_host_load_per_core() {
    return -1;
}
#endif

double wait_for_quiet_host() {
    double load = worker_growth_host_load_per_core();
    for (int waited = 0; (load < 0 || load > 0.5) && waited < kQuietWaitSeconds; waited += 5) {
        std::this_thread::sleep_for(std::chrono::seconds(5));
        load = worker_growth_host_load_per_core();
    }
    return load;
}

CheckResult check_worker_growth(const std::string& binary) {
    CheckResult result;
    const double load = wait_for_quiet_host();
    if (load < 0 || load > 0.5) {
        result.failures.push_back("not measured: the host stayed above 0.5 load per core for " + std::to_string(kQuietWaitSeconds) + " s (1-minute load " + std::to_string(load) + "); a timing check that is not measured does not pass");
        return result;
    }
    const auto started = std::chrono::steady_clock::now();
    const auto stamp = started.time_since_epoch().count();
    const fs::path sandbox = fs::temp_directory_path() / ("gm-worker-growth-" + std::to_string(stamp));
    const fs::path workspace = sandbox / "ws";
    fs::create_directories(workspace);
    std::vector<long long> samples;
    const char* prior_asan = std::getenv("ASAN_OPTIONS");
    const std::string asan_options = std::string(prior_asan != nullptr ? prior_asan : "") + (prior_asan != nullptr && *prior_asan != '\0' ? ":" : "") + "quarantine_size_mb=0";
    set_env("ASAN_OPTIONS", asan_options.c_str());
    {
        Session session(binary, workspace, sandbox, 600000, true);
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            start_session(session, "check-worker-growth");
            for (int i = 0; i < kWarm; ++i) session.body("return 1;");
            const long long pid = worker_pid(session);
            if (pid < 0) {
                result.failures.push_back("no gm-core worker process was found under the session");
            } else {
                samples.push_back(resident_kb(pid));
                for (int window = 0; window < kWindows; ++window) {
                    for (int i = 0; i < kCalls; ++i) session.body("return 1;");
                    samples.push_back(resident_kb(pid));
                }
            }
        }
        session.stop();
    }
    if (prior_asan != nullptr) {
        set_env("ASAN_OPTIONS", prior_asan);
    } else {
        unset_env("ASAN_OPTIONS");
    }
    std::error_code ignored;
    fs::remove_all(sandbox, ignored);
    std::vector<long long> steps;
    for (std::size_t i = 1; i < samples.size(); ++i) steps.push_back(samples[i] - samples[i - 1]);
    if (steps.size() >= 2 && steps[steps.size() - 1] > kLimitKb && steps[steps.size() - 2] > kLimitKb) {
        result.failures.push_back("the worker's resident memory kept rising: the last two " + std::to_string(kCalls) + "-call windows grew " + std::to_string(steps[steps.size() - 2]) + " KB and " +
                                  std::to_string(steps[steps.size() - 1]) + " KB (limit " + std::to_string(kLimitKb) + " KB each; samples KB " + join(samples) + ")");
    }
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    result.summary = "the worker's resident memory did not keep rising: " + std::to_string(kWindows) + " windows of " + std::to_string(kCalls) + " run_code calls after " + std::to_string(kWarm) +
                     " warm calls, steps KB " + join(steps) + " (a leak is two consecutive windows above " + std::to_string(kLimitKb) + " KB; wall " + std::to_string(wall) + " s)";
    return result;
}

}
