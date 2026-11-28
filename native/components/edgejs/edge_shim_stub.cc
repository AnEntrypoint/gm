#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "edge_shim.h"

extern "C" {

int gm_edge_available(void) { return 0; }

int gm_edge_init(char* error, size_t capacity) {
    if (error != nullptr && capacity > 0) std::snprintf(error, capacity, "this build does not carry edge.js");
    return 1;
}

gm_edge* gm_edge_create(gm_edge_host_fn, void*, char* error, size_t capacity) {
    gm_edge_init(error, capacity);
    return nullptr;
}

void gm_edge_run_file(gm_edge*, const char*, gm_edge_result* out) { std::memset(out, 0, sizeof(*out)); }

void gm_edge_terminate(gm_edge*) {}

void gm_edge_free_result(gm_edge_result* result) {
    std::free(result->value);
    std::free(result->error);
}

void gm_edge_free(gm_edge*) {}

char* gm_edge_copy_string(const char* text, size_t length) {
    char* copy = static_cast<char*>(std::malloc(length + 1));
    if (copy == nullptr) return nullptr;
    if (length > 0) std::memcpy(copy, text, length);
    copy[length] = '\0';
    return copy;
}

}
