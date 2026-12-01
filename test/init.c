#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <sys/mount.h>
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
    int console = open("/dev/console", O_RDWR);
    if (console >= 0) {
        for (int fd = 0; fd < 3; ++fd)
            if (dup2(console, fd) < 0)
                return 1;
        if (console > 2)
            close(console);
    }
    pid_t test = fork();
    if (test < 0)
        return 1;
    if (!test) {
        execl("/service-smoke", "/service-smoke", (char *)NULL);
        _exit(127);
    }
    /* exec preserves PID 1 and leaves the smoke client as its child. */
    execl("/garnet", "/garnet", "/quartz-core", "/services.tsv", (char *)NULL);
    perror("test init: exec garnet");
    return 1;
}
