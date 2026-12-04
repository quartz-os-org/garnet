#define _POSIX_C_SOURCE 200809L
#include "quartz.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int log_contains(quartz_connection *connection, const char *text)
{
    int fd;
    if (quartz_log_open_boot(connection, QUARTZ_LOG_CURRENT, &fd) != QUARTZ_OK)
        return 0;
    char contents[4096];
    ssize_t count = read(fd, contents, sizeof contents - 1);
    close(fd);
    if (count < 0)
        return 0;
    contents[count] = '\0';
    return strstr(contents, text) != NULL;
}

static int wait_for_log(quartz_connection *connection, const char *text)
{
    for (int i = 0; i < 100; ++i) {
        if (log_contains(connection, text))
            return 1;
        nanosleep(&(struct timespec){.tv_nsec = 20000000}, NULL);
    }
    return 0;
}

int main(int argc, char **argv)
{
    quartz_connection *connection;
    if (quartz_open(&connection) != QUARTZ_OK)
        return 1;
    quartz_result result = QUARTZ_UNAVAILABLE;
    int fd;
    for (int i = 0; i < 100 && result != QUARTZ_OK; ++i) {
        result = quartz_log_open_boot(connection, QUARTZ_LOG_CURRENT, &fd);
        if (result != QUARTZ_OK)
            nanosleep(&(struct timespec){.tv_nsec = 20000000}, NULL);
    }
    char header[5];
    if (result != QUARTZ_OK || (fcntl(fd, F_GETFL) & O_ACCMODE) != O_RDONLY ||
        read(fd, header, sizeof header) != sizeof header || memcmp(header, "boot ", sizeof header))
        return 1;
    close(fd);
    if (argc > 1) {
        if (quartz_log_open_boot(connection, QUARTZ_LOG_PREVIOUS, &fd) != QUARTZ_OK)
            return 1;
        close(fd);
        puts("previous boot log API passed");
    }

    pid_t child = fork();
    if (child == 0) {
        if (setuid(65534) < 0)
            _exit(1);
        uint32_t session;
        _exit(quartz_log_open_boot(connection, QUARTZ_LOG_CURRENT, &fd) == QUARTZ_DENIED && fd == -1 &&
              quartz_session_register(connection, 65534, &session) == QUARTZ_DENIED && session == 0 &&
              quartz_session_service_start(connection, 65534, 1, "session-probe") == QUARTZ_DENIED &&
              quartz_session_end(connection, 65534, 1) == QUARTZ_DENIED ? 0 : 1);
    }
    int status;
    if (child < 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status))
        return 1;
    uint32_t first, second;
    struct stat runtime;
    if (quartz_session_register(connection, 65534, &first) != QUARTZ_OK ||
        stat("/run/user/65534", &runtime) < 0 || runtime.st_uid != 65534 ||
        (runtime.st_mode & 07777) != 0700 ||
        quartz_session_register(connection, 65534, &second) != QUARTZ_OK || first == second ||
        quartz_session_service_start(connection, 65533, first, "session-probe") != QUARTZ_NOT_FOUND ||
        quartz_session_service_start(connection, 65534, first, "session-probe") != QUARTZ_OK ||
        quartz_session_service_start(connection, 65534, second, "session-probe") != QUARTZ_OK)
        return 1;
    char first_output[80], second_output[80], first_exit[40], second_exit[40];
    snprintf(first_output, sizeof first_output, "session=%u output: session service running as 65534", first);
    snprintf(second_output, sizeof second_output, "session=%u output: session service running as 65534", second);
    snprintf(first_exit, sizeof first_exit, "session=%u exit:", first);
    snprintf(second_exit, sizeof second_exit, "session=%u exit:", second);
    if (!wait_for_log(connection, first_output) || !wait_for_log(connection, second_output) ||
        quartz_session_end(connection, 65534, first) != QUARTZ_OK ||
        !wait_for_log(connection, first_exit) || log_contains(connection, second_exit) ||
        quartz_session_service_start(connection, 65534, first, "session-probe") != QUARTZ_NOT_FOUND ||
        quartz_session_end(connection, 65534, second) != QUARTZ_OK ||
        !wait_for_log(connection, second_exit))
        return 1;
    puts("scoped session startup and logout passed");
    quartz_close(connection);
    puts("boot log API authorization passed");
    fflush(stdout);
    execl("/quartz-logs", "quartz-logs", argc > 1 ? argv[1] : NULL, (char *)NULL);
    return 1;
}
