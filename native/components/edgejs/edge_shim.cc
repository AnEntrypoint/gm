#include "edge_shim.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "edge_cli.h"
#include "edge_env_loop.h"
#include "edge_environment.h"
#include "edge_environment_runtime.h"
#include "edge_napi_embedder_hooks.h"
#include "edge_runtime.h"
#include "node_api.h"
#include "unofficial_napi.h"
#include "uv.h"

struct gm_edge {
    napi_env env = nullptr;
    unofficial_napi_env_owner owner = nullptr;
    gm_edge_host_fn host = nullptr;
    void* user = nullptr;
    uv_async_t wake{};
    bool wake_ready = false;
    bool boot_held = false;
    std::mutex state;
    bool active = false;
    std::atomic<bool> terminated{false};
    bool settled = false;
    bool ok = false;
    std::string value;
    int exit_code = 0;
};

namespace {

std::mutex& creating() {
    static std::mutex mutex;
    return mutex;
}

std::mutex& booting() {
    static std::mutex mutex;
    return mutex;
}

std::string utf8_of(napi_env env, napi_value value) {
    size_t length = 0;
    if (napi_get_value_string_utf8(env, value, nullptr, 0, &length) != napi_ok) return {};
    std::string text(length, '\0');
    napi_get_value_string_utf8(env, value, text.data(), length + 1, &length);
    return text;
}

napi_value string_of(napi_env env, const std::string& text) {
    napi_value out = nullptr;
    napi_create_string_utf8(env, text.data(), text.size(), &out);
    return out;
}

void release_boot(gm_edge* edge) {
    if (!edge->boot_held) return;
    edge->boot_held = false;
    booting().unlock();
}

void wake_stop(uv_async_t* handle) { uv_stop(handle->loop); }

void mark_exiting(gm_edge* edge) {
    if (edge::Environment* environment = EdgeEnvironmentGet(edge->env)) environment->set_exiting(true);
}

void end_script(gm_edge* edge) {
    mark_exiting(edge);
    uv_stop(EdgeGetEnvLoop(edge->env));
    unofficial_napi_terminate_execution(edge->env);
}

napi_value host_call(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2];
    void* data = nullptr;
    if (napi_get_cb_info(env, info, &argc, argv, nullptr, &data) != napi_ok || argc < 2) return string_of(env, "1the host call needs a name and its arguments");
    auto* edge = static_cast<gm_edge*>(data);
    const std::string name = utf8_of(env, argv[0]);
    const std::string args = utf8_of(env, argv[1]);
    int failed = 0;
    char* reply = edge->host != nullptr ? edge->host(edge->user, name.c_str(), args.c_str(), &failed) : nullptr;
    std::string text = std::string(failed != 0 ? "1" : "0") + (reply != nullptr ? reply : "");
    std::free(reply);
    return string_of(env, text);
}

napi_value start_script(napi_env env, napi_callback_info info) {
    void* data = nullptr;
    napi_get_cb_info(env, info, nullptr, nullptr, nullptr, &data);
    auto* edge = static_cast<gm_edge*>(data);
    uv_loop_t* loop = EdgeGetEnvLoop(env);
    if (!edge->wake_ready && uv_async_init(loop, &edge->wake, wake_stop) == 0) {
        uv_unref(reinterpret_cast<uv_handle_t*>(&edge->wake));
        edge->wake_ready = true;
    }
    release_boot(edge);
    return nullptr;
}

napi_value finish_script(napi_env env, napi_callback_info info, bool ok) {
    size_t argc = 2;
    napi_value argv[2];
    void* data = nullptr;
    napi_get_cb_info(env, info, &argc, argv, nullptr, &data);
    auto* edge = static_cast<gm_edge*>(data);
    if (!edge->settled) {
        edge->settled = true;
        edge->ok = ok;
        edge->value = argc > 0 ? utf8_of(env, argv[0]) : std::string();
        double code = 0;
        if (argc > 1 && napi_get_value_double(env, argv[1], &code) == napi_ok) edge->exit_code = static_cast<int>(code);
    }
    end_script(edge);
    return nullptr;
}

napi_value done_script(napi_env env, napi_callback_info info) { return finish_script(env, info, true); }

napi_value fail_script(napi_env env, napi_callback_info info) { return finish_script(env, info, false); }

bool define(napi_env env, napi_value target, const char* name, napi_callback function, void* data) {
    napi_value created = nullptr;
    return napi_create_function(env, name, NAPI_AUTO_LENGTH, function, data, &created) == napi_ok &&
           napi_set_named_property(env, target, name, created) == napi_ok;
}

bool install_natives(gm_edge* edge) {
    napi_value global = nullptr;
    napi_value host = nullptr;
    if (napi_get_global(edge->env, &global) != napi_ok || napi_create_object(edge->env, &host) != napi_ok) return false;
    return define(edge->env, host, "call", host_call, edge) && define(edge->env, host, "start", start_script, edge) &&
           define(edge->env, host, "done", done_script, edge) && define(edge->env, host, "fail", fail_script, edge) &&
           napi_set_named_property(edge->env, global, "__gm", host) == napi_ok;
}

void copy_error(char* error, size_t capacity, const std::string& text) {
    if (error == nullptr || capacity == 0) return;
    std::snprintf(error, capacity, "%s", text.c_str());
}

}

extern "C" {

int gm_edge_available(void) { return 1; }

int gm_edge_init(char* error, size_t capacity) {
    static std::once_flag once;
    static int status = 0;
    static std::string text;
    std::call_once(once, [] {
        std::string failure;
        const std::vector<std::string> exec_argv;
        unofficial_napi_runtime_options options{};
        options.size = sizeof(options);
        options.version = UNOFFICIAL_NAPI_RUNTIME_OPTIONS_VERSION;
        if (!EdgeInitializeOpenSslForExecArgv(exec_argv, false, &failure)) {
            status = 1;
            text = failure.empty() ? "edge.js could not initialise OpenSSL" : failure;
        } else if (unofficial_napi_configure_runtime(&options) != napi_ok) {
            status = 1;
            text = "edge.js refused its runtime options";
        }
    });
    if (status != 0) copy_error(error, capacity, text);
    return status;
}

gm_edge* gm_edge_create(gm_edge_host_fn host, void* user, char* error, size_t capacity) {
    if (gm_edge_init(error, capacity) != 0) return nullptr;
    std::lock_guard<std::mutex> lock(creating());
    auto* edge = new gm_edge();
    edge->host = host;
    edge->user = user;
    unofficial_napi_env_create_options options{};
    EdgeInitializeNapiEnvCreateOptions(&options);
    if (unofficial_napi_create_env(8, &options, &edge->env, &edge->owner) != napi_ok || !EdgeAttachEnvironmentForRuntime(edge->env) ||
        !install_natives(edge)) {
        copy_error(error, capacity, "edge.js could not create an environment");
        if (edge->owner != nullptr) unofficial_napi_release_env(edge->owner, nullptr);
        delete edge;
        return nullptr;
    }
    return edge;
}

void gm_edge_run_file(gm_edge* edge, const char* path, gm_edge_result* out) {
    std::memset(out, 0, sizeof(*out));
    booting().lock();
    edge->boot_held = true;
    int code = 1;
    std::string error;
    if (!edge->terminated.load()) {
        {
            std::lock_guard<std::mutex> lock(edge->state);
            edge->active = true;
        }
        code = EdgeRunScriptFileWithLoop(edge->env, path, &error, true);
        std::lock_guard<std::mutex> lock(edge->state);
        edge->active = false;
    }
    release_boot(edge);
    if (edge->wake_ready) {
        uv_close(reinterpret_cast<uv_handle_t*>(&edge->wake), nullptr);
        uv_run(EdgeGetEnvLoop(edge->env), UV_RUN_NOWAIT);
        edge->wake_ready = false;
    }
    out->settled = edge->settled ? 1 : 0;
    out->ok = edge->ok ? 1 : 0;
    out->terminated = edge->terminated.load() ? 1 : 0;
    out->exit_code = edge->settled ? edge->exit_code : code;
    out->value = gm_edge_copy_string(edge->value.data(), edge->value.size());
    out->error = gm_edge_copy_string(error.data(), error.size());
}

void gm_edge_terminate(gm_edge* edge) {
    edge->terminated = true;
    std::lock_guard<std::mutex> lock(edge->state);
    if (!edge->active) return;
    mark_exiting(edge);
    unofficial_napi_terminate_execution(edge->env);
    if (edge->wake_ready) uv_async_send(&edge->wake);
}

void gm_edge_free_result(gm_edge_result* result) {
    std::free(result->value);
    std::free(result->error);
    result->value = nullptr;
    result->error = nullptr;
}

void gm_edge_free(gm_edge* edge) {
    if (edge == nullptr) return;
    EdgeEnvironmentRunCleanup(edge->env);
    EdgeEnvironmentRunAtExitCallbacks(edge->env);
    EdgeEnvironmentDetach(edge->env);
    if (edge->owner != nullptr) unofficial_napi_release_env(edge->owner, nullptr);
    delete edge;
}

char* gm_edge_copy_string(const char* text, size_t length) {
    char* copy = static_cast<char*>(std::malloc(length + 1));
    if (copy == nullptr) return nullptr;
    if (length > 0) std::memcpy(copy, text, length);
    copy[length] = '\0';
    return copy;
}

}
