#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mount.h>
#include <sys/wait.h>
#include <unistd.h>

int main(void)
{
    if (getpid() != 1)
        return 2;
    if (mount("devtmpfs", "/dev", "devtmpfs", 0, NULL) < 0)
        perror("test init: mount devtmpfs");
    if (mount("proc", "/proc", "proc", 0, NULL) < 0)
        perror("test init: mount proc");
    if (mount("cgroup2", "/sys/fs/cgroup", "cgroup2", 0, NULL) < 0)
        perror("test init: mount cgroup2");
    /* The persistence test attaches a disposable ext4 volume. */
    if (access("/dev/vda", F_OK) == 0 &&
        (mount("/dev/vda", "/logs", "ext4", 0, NULL) < 0 ||
         setenv("QUARTZ_LOG_DIRECTORY", "/logs/boots", 1) < 0)) {
        perror("test init: persistent log store");
        return 1;
    }
    int console = open("/dev/console", O_RDWR);
    if (console >= 0) {
        for (int fd = 0; fd < 3; ++fd)
            if (dup2(console, fd) < 0)
                return 1;
        if (console > 2)
            close(console);
    }
    const char *previous = access("/logs/boots/current", F_OK) == 0 ? "--previous" : NULL;
    pid_t test = fork();
    if (test < 0)
        return 1;
    if (!test) {
        pid_t logs = fork();
        if (logs == 0) {
            execl("/log-smoke", "log-smoke", previous, (char *)NULL);
            _exit(127);
        }
        int status;
        if (logs < 0 || waitpid(logs, &status, 0) != logs || !WIFEXITED(status) || WEXITSTATUS(status))
            _exit(1);
        execl("/service-smoke", "/service-smoke", (char *)NULL);
        _exit(127);
    }
    /* exec preserves PID 1 and leaves the smoke client as its child. */
    execl("/garnet", "/garnet", "/quartz-core", "/services.tsv", (char *)NULL);
    perror("test init: exec garnet");
    return 1;
}
