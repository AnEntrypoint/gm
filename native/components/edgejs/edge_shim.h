#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct gm_edge gm_edge;

typedef char* (*gm_edge_host_fn)(void* user, const char* name, const char* args, int* failed);

typedef struct {
    int settled;
    int ok;
    char* value;
    int exit_code;
    int terminated;
    char* error;
} gm_edge_result;

int gm_edge_available(void);
int gm_edge_init(char* error, size_t capacity);
gm_edge* gm_edge_create(gm_edge_host_fn host, void* user, char* error, size_t capacity);
void gm_edge_run_file(gm_edge* edge, const char* path, gm_edge_result* out);
void gm_edge_terminate(gm_edge* edge);
void gm_edge_free_result(gm_edge_result* result);
void gm_edge_free(gm_edge* edge);
char* gm_edge_copy_string(const char* text, size_t length);

#ifdef __cplusplus
}
#endif
