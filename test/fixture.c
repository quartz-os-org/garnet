#define _POSIX_C_SOURCE 200809L
#include "quartz.h"
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void terminate(int signal)
{
    (void)signal;
    static const char message[] = "garnet fixture received SIGTERM\n";
    (void)write(STDOUT_FILENO, message, sizeof message - 1);
    _exit(0);
}

static int leave_group(int notify)
{
    int ready[2];
    if (pipe(ready) < 0)
        return -1;
    pid_t child = fork();
    if (child == 0) {
        close(notify);
        close(ready[0]);
        if (setsid() < 0)
            _exit(1);
        FILE *pid = fopen("/run/garnet-test-descendant", "w");
        if (!pid || fprintf(pid, "%ld\n", (long)getpid()) < 0 || fclose(pid) < 0)
            _exit(1);
        if (write(ready[1], "R", 1) != 1)
            _exit(1);
        close(ready[1]);
        for (;;)
            pause();
    }
    close(ready[1]);
    char token;
    ssize_t count = read(ready[0], &token, 1);
    close(ready[0]);
    return child > 0 && count == 1 && token == 'R' ? 0 : -1;
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        if (strcmp(argv[1], "session-probe") == 0) {
            const char *runtime = getenv("XDG_RUNTIME_DIR");
            const char *bus = getenv("DBUS_SESSION_BUS_ADDRESS");
            if (!runtime || strcmp(runtime, "/run/user/65534") || !bus ||
                strcmp(bus, "unix:path=/run/user/65534/bus") || !getenv("QUARTZ_SESSION_ID"))
                return 3;
            printf("session service running as %lu\n", (unsigned long)getuid());
            fflush(stdout);
        }
        for (;;)
            pause();
    }
    if (access("/run/garnet-test-crash", F_OK) == 0) {
        fputs("garnet fixture forced failure\n", stderr);
        return 1;
    }
    struct sigaction action = {.sa_handler = terminate};
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGTERM, &action, NULL) < 0)
        return 2;
    const char *fd = getenv("GARNET_READY_FD");
    if (!fd)
        return 2;
    char *end;
    long notify = strtol(fd, &end, 10);
    if (end == fd || *end || notify < 3 || notify > INT_MAX)
        return 2;
    FILE *file = fopen("/run/garnet-test-pid", "w");
    if (!file || fprintf(file, "%ld\n", (long)getpid()) < 0 || fclose(file) < 0)
        return 2;
    if (leave_group((int)notify) < 0)
        return 2;
    if (quartz_service_ready() != QUARTZ_OK)
        return 2;
    close((int)notify);
    for (;;)
        pause();
}
