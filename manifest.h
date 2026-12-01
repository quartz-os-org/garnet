#ifndef GARNET_MANIFEST_H
#define GARNET_MANIFEST_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

enum { SERVICE_LIMIT = 64, ARG_LIMIT = 16, SERVICE_ID_SIZE = 32 };

enum service_scope { SYSTEM, USER, SESSION };

struct definition {
    char *storage;
    char *id;
    char *argv[ARG_LIMIT + 1];
    size_t required[SERVICE_LIMIT];
    size_t required_count;
    enum service_scope scope;
    uid_t uid;
    gid_t gid;
    bool automatic;
    bool critical;
    bool notify;
    unsigned start_ms;
    unsigned stop_ms;
    unsigned retries;
    unsigned window_ms;
};

struct manifest {
    struct definition definitions[SERVICE_LIMIT];
    size_t order[SERVICE_LIMIT];
    size_t count;
};

bool valid_id(const char *id);
int read_manifest(const char *path, struct manifest *manifest);
void free_manifest(struct manifest *manifest);

#endif
