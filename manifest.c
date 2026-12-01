#define _GNU_SOURCE
#include "manifest.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MANIFEST_LINE_LIMIT = 4096 };

bool valid_id(const char *id)
{
    size_t size = strnlen(id, SERVICE_ID_SIZE);
    if (!size || size == SERVICE_ID_SIZE || id[0] == '.')
        return false;
    for (size_t i = 0; i < size; ++i) {
        unsigned char c = (unsigned char)id[i];
        if ((c < 'a' || c > 'z') && (c < '0' || c > '9') && c != '-' && c != '.' && c != '_')
            return false;
    }
    return true;
}

static bool integer(const char *text, unsigned max, unsigned *value)
{
    if (!*text)
        return false;
    for (const char *p = text; *p; ++p)
        if (*p < '0' || *p > '9')
            return false;
    errno = 0;
    unsigned long parsed = strtoul(text, NULL, 10);
    if (errno || parsed > max)
        return false;
    *value = (unsigned)parsed;
    return true;
}

static int parse(struct definition *definition, char *row, char **requires)
{
    char *fields[12];
    char *rest = row;
    for (size_t i = 0; i < sizeof fields / sizeof *fields; ++i) {
        fields[i] = strsep(&rest, "\t");
        if (!fields[i] || !*fields[i])
            return -1;
    }

    definition->id = fields[0];
    if (!valid_id(definition->id))
        return -1;
    if (!strcmp(fields[1], "system"))
        definition->scope = SYSTEM;
    else if (!strcmp(fields[1], "user"))
        definition->scope = USER;
    else if (!strcmp(fields[1], "session"))
        definition->scope = SESSION;
    else
        return -1;

    unsigned uid;
    unsigned gid;
    if (!integer(fields[2], (unsigned)-2, &uid) ||
        !integer(fields[3], (unsigned)-2, &gid))
        return -1;
    definition->uid = (uid_t)uid;
    definition->gid = (gid_t)gid;

    definition->critical = !strcmp(fields[4], "critical");
    definition->automatic = definition->critical || !strcmp(fields[4], "auto");
    if ((!definition->automatic && strcmp(fields[4], "manual")) ||
        (definition->automatic && definition->scope != SYSTEM))
        return -1;
    definition->notify = !strcmp(fields[5], "notify");
    if (!definition->notify && strcmp(fields[5], "exec"))
        return -1;

    if (!integer(fields[6], 600000, &definition->start_ms) || !definition->start_ms ||
        !integer(fields[7], 600000, &definition->stop_ms) || !definition->stop_ms ||
        !integer(fields[8], 100, &definition->retries) ||
        !integer(fields[9], 3600000, &definition->window_ms) || !definition->window_ms)
        return -1;

    *requires = fields[10];
    if (fields[11][0] != '/')
        return -1;
    definition->argv[0] = fields[11];
    size_t argc = 1;
    while (rest) {
        if (argc == ARG_LIMIT)
            return -1;
        definition->argv[argc++] = strsep(&rest, "\t");
    }
    return 0;
}

static int resolve(struct manifest *manifest, char *requires[])
{
    for (size_t i = 0; i < manifest->count; ++i) {
        struct definition *definition = &manifest->definitions[i];
        for (size_t j = 0; j < i; ++j)
            if (!strcmp(definition->id, manifest->definitions[j].id))
                return -1;

        char *rest = requires[i];
        if (!strcmp(rest, "-"))
            continue;
        while (rest) {
            char *name = strsep(&rest, ",");
            size_t j = 0;
            while (j < manifest->count && strcmp(name, manifest->definitions[j].id))
                ++j;
            if (j == manifest->count || manifest->definitions[j].scope > definition->scope ||
                definition->required_count == SERVICE_LIMIT)
                return -1;
            for (size_t k = 0; k < definition->required_count; ++k)
                if (definition->required[k] == j)
                    return -1;
            definition->required[definition->required_count++] = j;
        }
    }

    /* Emit a deterministic topological order and reject cycles. */
    bool emitted[SERVICE_LIMIT] = {false};
    for (size_t k = 0; k < manifest->count; ++k) {
        size_t i;
        for (i = 0; i < manifest->count; ++i) {
            const struct definition *definition = &manifest->definitions[i];
            bool ready = !emitted[i];
            for (size_t j = 0; j < definition->required_count; ++j)
                ready &= emitted[definition->required[j]];
            if (ready)
                break;
        }
        if (i == manifest->count)
            return -1;
        emitted[i] = true;
        manifest->order[k] = i;
    }
    return 0;
}

int read_manifest(const char *path, struct manifest *manifest)
{
    FILE *file = fopen(path, "r");
    if (!file) {
        perror(path);
        return -1;
    }
    char row[MANIFEST_LINE_LIMIT + 2];
    char *requires[SERVICE_LIMIT];
    unsigned line = 1;
    int result = -1;
    if (!fgets(row, sizeof row, file) || strcmp(row, "garnet-v1\n"))
        goto done;
    while (fgets(row, sizeof row, file)) {
        ++line;
        size_t length = strlen(row);
        if (!length || row[length - 1] != '\n')
            goto done;
        row[length - 1] = '\0';
        if (!*row || *row == '#')
            continue;
        if (manifest->count == SERVICE_LIMIT)
            goto done;
        size_t index = manifest->count++;
        struct definition *definition = &manifest->definitions[index];
        definition->storage = strdup(row);
        if (!definition->storage || parse(definition, definition->storage, &requires[index]) < 0)
            goto done;
    }
    if (!ferror(file) && resolve(manifest, requires) == 0)
        result = 0;

done:
    fclose(file);
    if (result < 0)
        fprintf(stderr, "garnet: %s:%u: invalid manifest or service dependency\n", path, line);
    return result;
}

void free_manifest(struct manifest *manifest)
{
    for (size_t i = 0; i < manifest->count; ++i)
        free(manifest->definitions[i].storage);
}
