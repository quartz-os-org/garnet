#define _GNU_SOURCE
#include "control.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <linux/magic.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/reboot.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { INSTANCE_LIMIT = 256, EVENT_LIMIT = 128 };

struct instance {
    const struct definition *definition;
    uint32_t uid;
    uint32_t session;
    gid_t gid;
    pid_t pid;
    int notify;
    enum garnet_state state;
    bool wanted;
    bool eligible;
    bool retiring;
    bool ready_once;
    bool blocked;
    unsigned retries;
    unsigned char exit_kind;
    unsigned char exit_value;
    bool exited;
    enum garnet_state reported_state;
    unsigned reported_retries;
    long long deadline;
    long long retry_at[100];
    char cgroup[128];
};

struct supervisor {
    struct manifest manifest;
    struct instance instances[INSTANCE_LIMIT];
    const char *cgroups;
    bool running;
    bool boot_failed;
    uint64_t sequence;
    unsigned char events[EVENT_LIMIT][GARNET_REPLY_SIZE];
};

static void write_u32(unsigned char *bytes, uint32_t value)
{
    value = htonl(value);
    memcpy(bytes, &value, sizeof value);
}

static void write_sequence(unsigned char *bytes, uint64_t sequence)
{
    write_u32(bytes, (uint32_t)(sequence >> 32));
    write_u32(bytes + 4, (uint32_t)sequence);
}

static void describe(const struct instance *instance, unsigned char *reply)
{
    reply[2] = instance->state;
    reply[3] = (unsigned char)instance->retries;
    write_u32(reply + GARNET_REPLY_UID, instance->uid);
    write_u32(reply + GARNET_REPLY_SESSION, instance->session);
    reply[GARNET_REPLY_EXIT] = instance->exit_kind;
    reply[GARNET_REPLY_EXIT + 1] = instance->exit_value;
    memcpy(reply + GARNET_REPLY_ID, instance->definition->id,
           strlen(instance->definition->id) + 1);
}

static void publish_changes(struct supervisor *supervisor)
{
    for (size_t i = 0; i < INSTANCE_LIMIT; ++i) {
        struct instance *instance = &supervisor->instances[i];
        if (!instance->definition ||
            (!instance->exited && instance->reported_state == instance->state &&
             instance->reported_retries == instance->retries))
            continue;

        uint64_t sequence = ++supervisor->sequence;
        unsigned char *event = supervisor->events[(sequence - 1) % EVENT_LIMIT];
        memset(event, 0, GARNET_REPLY_SIZE);
        event[0] = GARNET_VERSION;
        describe(instance, event);
        write_sequence(event + GARNET_REPLY_SEQUENCE, sequence);
        instance->reported_state = instance->state;
        instance->reported_retries = instance->retries;
        instance->exited = false;
    }
}

static long long milliseconds(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0) {
        perror("garnet: monotonic clock");
        abort();
    }
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void close_fd(int *fd)
{
    if (*fd >= 0)
        close(*fd);
    *fd = -1;
}

static int write_control(const char *directory, const char *file, const char *value)
{
    char path[192];
    int length = snprintf(path, sizeof path, "%s/%s", directory, file);
    if (length < 0 || (size_t)length >= sizeof path) {
        errno = ENAMETOOLONG;
        return -1;
    }
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    size_t size = strlen(value);
    ssize_t written = write(fd, value, size);
    int saved = written >= 0 ? EIO : errno;
    close(fd);
    if (written != (ssize_t)size) {
        errno = saved;
        return -1;
    }
    return 0;
}

static void kill_remaining(struct instance *instance)
{
    if (instance->cgroup[0]) {
        if (write_control(instance->cgroup, "cgroup.kill", "1") < 0)
            perror("garnet: cgroup.kill");
    }
    if (instance->pid > 0)
        (void)kill(-instance->pid, SIGKILL);
}

static bool retire_cgroup(struct instance *instance)
{
    if (!instance->cgroup[0])
        return true;
    if (rmdir(instance->cgroup) < 0 && errno != ENOENT)
        return false;
    instance->cgroup[0] = '\0';
    return true;
}

static void child_setup(void)
{
    sigset_t signals;
    sigemptyset(&signals);
    if (setpgid(0, 0) < 0 || sigprocmask(SIG_SETMASK, &signals, NULL) < 0)
        _exit(126);
}

static void child_failure(int fd, const char *operation)
{
    perror(operation);
    (void)write(fd, "E", 1);
    _exit(126);
}

static int pass_descriptor(const char *variable, int fd)
{
    char value[32];
    snprintf(value, sizeof value, "%d", fd);
    if (fcntl(fd, F_SETFD, 0) < 0)
        return -1;
    return setenv(variable, value, 1);
}

static pid_t spawn_core(const char *path, int *control)
{
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sockets) < 0)
        return -1;
    pid_t child = fork();
    if (!child) {
        close(sockets[0]);
        child_setup();
        if (pass_descriptor("GARNET_CONTROL_FD", sockets[1]) < 0)
            _exit(126);
        execl(path, path, (char *)NULL);
        perror(path);
        _exit(127);
    }
    close(sockets[1]);
    if (child < 0) {
        close(sockets[0]);
        return -1;
    }
    (void)setpgid(child, child);
    *control = sockets[0];
    return child;
}

static struct instance *get_instance(struct supervisor *supervisor,
                                     const struct definition *definition,
                                     uint32_t uid, uint32_t session, bool create)
{
    if (definition->scope == SYSTEM)
        uid = 0;
    if (definition->scope != SESSION)
        session = 0;

    struct instance *unused = NULL;
    for (size_t i = 0; i < INSTANCE_LIMIT; ++i) {
        struct instance *instance = &supervisor->instances[i];
        if (instance->definition == definition &&
            instance->uid == uid && instance->session == session)
            return instance;
        if (!unused && !instance->definition)
            unused = instance;
    }
    if (!create || !unused)
        return NULL;
    *unused = (struct instance){
        .definition = definition, .uid = uid, .session = session, .notify = -1,
        .gid = definition->gid
    };
    return unused;
}

static bool depend_on(const struct definition *definition, size_t index)
{
    for (size_t i = 0; i < definition->required_count; ++i)
        if (definition->required[i] == index)
            return true;
    return false;
}

static size_t slots_needed(struct supervisor *supervisor,
                           const struct definition *definition, uint32_t uid,
                           uint32_t session, bool seen[SERVICE_LIMIT])
{
    size_t index = (size_t)(definition - supervisor->manifest.definitions);
    if (seen[index])
        return 0;
    seen[index] = true;
    size_t count = !get_instance(supervisor, definition, uid, session, false);
    for (size_t i = 0; i < definition->required_count; ++i)
        count += slots_needed(supervisor,
            &supervisor->manifest.definitions[definition->required[i]], uid, session, seen);
    return count;
}

static bool has_capacity(struct supervisor *supervisor, const struct definition *definition,
                         uint32_t uid, uint32_t session)
{
    /* Reserve enough slots conceptually before making any service wanted. */
    bool seen[SERVICE_LIMIT] = {false};
    size_t available = 0;
    for (size_t i = 0; i < INSTANCE_LIMIT; ++i)
        available += !supervisor->instances[i].definition;
    return slots_needed(supervisor, definition, uid, session, seen) <= available;
}

static void want_service(struct supervisor *supervisor, struct instance *instance)
{
    if (instance->wanted)
        return;
    instance->wanted = true;
    instance->retries = 0;
    if (!instance->pid) {
        instance->state = GARNET_STARTING;
        instance->deadline = 0;
    }
    const struct definition *definition = instance->definition;
    for (size_t i = 0; i < definition->required_count; ++i) {
        size_t required = definition->required[i];
        struct instance *dependency = get_instance(supervisor,
            &supervisor->manifest.definitions[required], instance->uid, instance->session, true);
        if (dependency)
            want_service(supervisor, dependency);
    }
}

static void record_failure(struct instance *instance, long long now)
{
    const struct definition *definition = instance->definition;
    /* Count recent retry attempts only. A long healthy run restores the budget. */
    unsigned expired = 0;
    while (expired < instance->retries &&
           instance->retry_at[expired] <= now - definition->window_ms)
        ++expired;
    if (expired) {
        instance->retries -= expired;
        memmove(instance->retry_at, instance->retry_at + expired,
                instance->retries * sizeof *instance->retry_at);
    }
    instance->state = GARNET_FAILED;
    if (instance->retries >= definition->retries) {
        fprintf(stderr, "garnet: %s: restart budget exhausted\n", definition->id);
        instance->wanted = false;
    } else {
        instance->retry_at[instance->retries++] = now;
        unsigned step = instance->retries > 12 ? 12 : instance->retries;
        instance->deadline = now + 250 * step;
    }
}

static void start_service(struct supervisor *supervisor, struct instance *instance)
{
    const struct definition *definition = instance->definition;
    int pipes[2];
    if (pipe2(pipes, O_CLOEXEC | O_NONBLOCK) < 0) {
        perror("garnet: readiness pipe");
        record_failure(instance, milliseconds());
        return;
    }
    if (supervisor->cgroups) {
        size_t slot = (size_t)(instance - supervisor->instances);
        snprintf(instance->cgroup, sizeof instance->cgroup, "%s/service-%zu",
                 supervisor->cgroups, slot);
        if (mkdir(instance->cgroup, 0755) < 0) {
            perror("garnet: make service cgroup");
            instance->cgroup[0] = '\0';
            goto fail;
        }
    }
    pid_t child = fork();
    if (child == 0) {
        close(pipes[0]);
        child_setup();
        /* Join before exec so every descendant starts inside the same cgroup. */
        if (instance->cgroup[0] &&
            write_control(instance->cgroup, "cgroup.procs", "0") < 0) {
            child_failure(pipes[1], "garnet: join service cgroup");
        }
        if (definition->notify && pass_descriptor("GARNET_READY_FD", pipes[1]) < 0)
            child_failure(pipes[1], "garnet: pass readiness descriptor");
        uid_t uid = definition->scope == SYSTEM ? definition->uid : instance->uid;
        if ((geteuid() == 0 && setgroups(0, NULL) < 0) ||
            setgid(instance->gid) < 0 || setuid(uid) < 0) {
            child_failure(pipes[1], "garnet: service credentials");
        }
        execv(definition->argv[0], definition->argv);
        perror(definition->argv[0]);
        /* Exec-readiness distinguishes this failure from successful exec EOF. */
        (void)write(pipes[1], "E", 1);
        _exit(127);
    }
    if (child < 0) {
        perror("garnet: fork service");
        goto fail;
    }
    close(pipes[1]);
    (void)setpgid(child, child);
    instance->pid = child;
    instance->notify = pipes[0];
    instance->state = GARNET_STARTING;
    instance->deadline = milliseconds() + definition->start_ms;
    return;

fail:
    close(pipes[0]);
    close(pipes[1]);
    (void)retire_cgroup(instance);
    record_failure(instance, milliseconds());
}

static void stop_service(struct instance *instance, bool dependency)
{
    if (!dependency)
        instance->wanted = false;
    close_fd(&instance->notify);
    if (!instance->pid) {
        instance->state = dependency && instance->wanted ? GARNET_STARTING : GARNET_STOPPED;
        return;
    }
    if (instance->state != GARNET_STOPPING) {
        kill(-instance->pid, SIGTERM);
        instance->state = GARNET_STOPPING;
        instance->deadline = milliseconds() + instance->definition->stop_ms;
    }
}

static void service_exit(struct instance *instance, bool exited_cleanly)
{
    /* The caller still holds the leader's PID until waitpid. */
    kill_remaining(instance);
    instance->pid = 0;
    close_fd(&instance->notify);
    bool clean = exited_cleanly && instance->state == GARNET_READY;
    if (instance->state == GARNET_STOPPING && instance->wanted) {
        instance->state = GARNET_STARTING;
        instance->deadline = 0;
    } else if (!instance->wanted || clean) {
        instance->wanted = false;
        instance->state = GARNET_STOPPED;
    } else
        record_failure(instance, milliseconds());
}

static bool dependencies_ready(struct supervisor *supervisor, const struct instance *instance)
{
    const struct definition *definition = instance->definition;
    for (size_t i = 0; i < definition->required_count; ++i) {
        struct instance *dependency = get_instance(supervisor,
          &supervisor->manifest.definitions[definition->required[i]],
          instance->uid, instance->session, false);
        if (!dependency || dependency->state != GARNET_READY || !dependency->eligible)
            return false;
    }
    return true;
}

static bool has_live_dependents(const struct supervisor *supervisor,
                                const struct instance *instance)
{
    size_t index = (size_t)(instance->definition - supervisor->manifest.definitions);
    for (size_t i = 0; i < INSTANCE_LIMIT; ++i) {
        const struct instance *candidate = &supervisor->instances[i];
        if ((!candidate->pid && !candidate->cgroup[0]) ||
            !depend_on(candidate->definition, index))
            continue;
        if (instance->definition->scope != SYSTEM && candidate->uid != instance->uid)
            continue;
        if (instance->definition->scope == SESSION && candidate->session != instance->session)
            continue;
        return true;
    }
    return false;
}

static void update_services(struct supervisor *supervisor, long long now)
{
    /* Calculate effective readiness first. This propagates a lost dependency
     * through the graph even while an intermediate service is still alive. */
    for (size_t pos = 0; pos < supervisor->manifest.count; ++pos) {
        const struct definition *definition =
            &supervisor->manifest.definitions[supervisor->manifest.order[pos]];
        for (size_t i = 0; i < INSTANCE_LIMIT; ++i) {
            struct instance *instance = &supervisor->instances[i];
            if (instance->definition == definition) {
                instance->eligible = supervisor->running && instance->wanted &&
                                     dependencies_ready(supervisor, instance);
                instance->blocked = instance->state == GARNET_FAILED && !instance->wanted;
                for (size_t j = 0; j < definition->required_count; ++j) {
                    const struct instance *required = get_instance(supervisor,
                        &supervisor->manifest.definitions[definition->required[j]],
                        instance->uid, instance->session, false);
                    instance->blocked |= required && required->blocked;
                }
                if (definition->critical && !instance->ready_once && instance->blocked)
                    supervisor->boot_failed = true;
            }
        }
    }
    /* Drain dependents and their cgroups before stopping their prerequisites. */
    for (size_t pos = supervisor->manifest.count; pos > 0; --pos) {
        const struct definition *definition =
            &supervisor->manifest.definitions[supervisor->manifest.order[pos - 1]];
        for (size_t i = 0; i < INSTANCE_LIMIT; ++i) {
            struct instance *instance = &supervisor->instances[i];
            if (instance->definition != definition)
                continue;
            if (!instance->pid) {
                (void)retire_cgroup(instance);
                if (instance->retiring && !instance->cgroup[0]) {
                    instance->state = GARNET_STOPPED;
                    if (instance->reported_state == GARNET_STOPPED && !instance->exited)
                        *instance = (struct instance){0};
                }
                continue;
            }
            if (!instance->wanted || !supervisor->running) {
                if (!has_live_dependents(supervisor, instance))
                    stop_service(instance, false);
            } else if (!instance->eligible) {
                if (!has_live_dependents(supervisor, instance))
                    stop_service(instance, true);
            }
            if ((instance->state == GARNET_STARTING || instance->state == GARNET_STOPPING) &&
                now >= instance->deadline)
                kill_remaining(instance);
        }
    }

    if (!supervisor->running || supervisor->boot_failed)
        return;
    for (size_t pos = 0; pos < supervisor->manifest.count; ++pos) {
        const struct definition *definition =
            &supervisor->manifest.definitions[supervisor->manifest.order[pos]];
        for (size_t i = 0; i < INSTANCE_LIMIT; ++i) {
            struct instance *instance = &supervisor->instances[i];
            if (instance->definition == definition && instance->wanted && !instance->pid &&
                !instance->cgroup[0] && now >= instance->deadline &&
                instance->eligible)
                start_service(supervisor, instance);
        }
    }
}

static uint32_t read_u32(const unsigned char *bytes)
{
    uint32_t value;
    memcpy(&value, bytes, sizeof value);
    return ntohl(value);
}

static void handle_request(struct supervisor *supervisor, int fd)
{
    unsigned char message[GARNET_REQUEST_SIZE];
    ssize_t size = recv(fd, message, sizeof message, MSG_TRUNC | MSG_DONTWAIT);
    if (size <= 0)
        return;
    unsigned char response[GARNET_REPLY_SIZE] = {GARNET_VERSION, GARNET_INVALID, 0, 0};
    write_sequence(response + GARNET_REPLY_SEQUENCE, supervisor->sequence);
    if (size != sizeof message || message[0] != GARNET_VERSION)
        goto reply;

    unsigned operation = message[1];
    if (operation == GARNET_HELLO || operation == GARNET_SHUTDOWN) {
        if (operation == GARNET_SHUTDOWN)
            supervisor->running = false;
        response[1] = GARNET_OK;
        goto reply;
    }
    uint32_t uid = read_u32(message + GARNET_UID);
    uint32_t session = read_u32(message + GARNET_SESSION);
    if (operation == GARNET_NEXT_EVENT) {
        /* Reconnecting peers can resume or detect they need to refresh status. */
        uint64_t cursor = ((uint64_t)uid << 32) | session;
        if (cursor > supervisor->sequence || supervisor->sequence - cursor > EVENT_LIMIT)
            response[1] = GARNET_EVENT_GAP;
        else if (cursor == supervisor->sequence)
            response[1] = GARNET_NOT_FOUND;
        else
            memcpy(response, supervisor->events[cursor % EVENT_LIMIT], sizeof response);
        goto reply;
    }
    if (operation == GARNET_END_SESSION || operation == GARNET_END_USER) {
        if (!uid || uid == UINT32_MAX || session == UINT32_MAX ||
            (session == 0) != (operation == GARNET_END_USER))
            goto reply;
        for (size_t i = 0; i < INSTANCE_LIMIT; ++i) {
            struct instance *instance = &supervisor->instances[i];
            if (!instance->definition || instance->uid != uid ||
                (operation == GARNET_END_SESSION && instance->session != session))
                continue;
            instance->wanted = false;
            instance->retiring = true;
        }
        response[1] = GARNET_OK;
        goto reply;
    }

    const char *id = (const char *)message + GARNET_ID;
    if (!valid_id(id) || uid == UINT32_MAX || session == UINT32_MAX ||
        (operation != GARNET_START && operation != GARNET_STOP && operation != GARNET_STATUS))
        goto reply;
    const struct definition *definition = NULL;
    for (size_t i = 0; i < supervisor->manifest.count; ++i)
        if (!strcmp(id, supervisor->manifest.definitions[i].id)) {
            definition = &supervisor->manifest.definitions[i];
            break;
        }
    if (!definition) {
        response[1] = GARNET_NOT_FOUND;
        goto reply;
    }
    if ((definition->scope == SYSTEM && (uid || session)) ||
        (definition->scope == USER && (!uid || session)) ||
        (definition->scope == SESSION && (!uid || !session)))
        goto reply;

    if (operation == GARNET_START && !has_capacity(supervisor, definition, uid, session)) {
        response[1] = GARNET_BUSY;
        goto reply;
    }
    struct instance *instance = get_instance(supervisor, definition, uid, session,
                                              operation == GARNET_START);
    if (!instance) {
        response[1] = operation == GARNET_START ? GARNET_BUSY : GARNET_OK;
        goto reply;
    }
    if (instance->retiring) {
        response[1] = GARNET_BUSY;
        goto reply;
    }
    if (operation == GARNET_START)
        want_service(supervisor, instance);
    if (operation == GARNET_STOP)
        instance->wanted = false;
    if (operation == GARNET_STOP && !instance->pid)
        stop_service(instance, false);
    response[1] = GARNET_OK;
    describe(instance, response);

reply:
    (void)send(fd, response, sizeof response, MSG_NOSIGNAL | MSG_DONTWAIT);
}

static void reap(struct supervisor *supervisor, pid_t *core, int *control,
                 long long *core_retry)
{
    for (;;) {
        siginfo_t child = {0};
        /* Keep the leader unreaped while signaling its group, so its PID
         * cannot be recycled before cleanup. */
        if (waitid(P_ALL, 0, &child, WEXITED | WNOHANG | WNOWAIT) < 0 || !child.si_pid)
            return;
        pid_t pid = child.si_pid;
        for (size_t i = 0; i < INSTANCE_LIMIT; ++i) {
            struct instance *instance = &supervisor->instances[i];
            if (instance->pid == pid) {
                instance->exited = true;
                instance->exit_kind = child.si_code == CLD_EXITED ? 1 : 2;
                instance->exit_value = (unsigned char)child.si_status;
                service_exit(instance, child.si_code == CLD_EXITED && child.si_status == 0);
                break;
            }
        }
        if (pid == *core) {
            kill(-pid, SIGKILL);
            *core = 0;
            close_fd(control);
            *core_retry = milliseconds() + 1000;
        }
        int status;
        if (waitpid(pid, &status, 0) < 0)
            return;
    }
}

static void readiness(struct instance *instance)
{
    char message;
    ssize_t size = read(instance->notify, &message, 1);
    if ((instance->definition->notify && size == 1 && message == 'R') ||
        (!instance->definition->notify && size == 0)) {
        instance->state = GARNET_READY;
        instance->ready_once = true;
    } else
        kill_remaining(instance);
    close_fd(&instance->notify);
}

static bool services_live(struct supervisor *supervisor)
{
    bool live = false;
    for (size_t i = 0; i < INSTANCE_LIMIT; ++i) {
        struct instance *instance = &supervisor->instances[i];
        live |= instance->pid || instance->cgroup[0];
    }
    return live;
}

static void signal_notice(int signal)
{
    (void)signal;
}

static int signal_channel(void)
{
    struct sigaction action = {.sa_handler = signal_notice};
    sigemptyset(&action.sa_mask);
    /* Linux PID 1 needs installed handlers for externally sent signals. */
    if (sigaction(SIGTERM, &action, NULL) < 0 || sigaction(SIGINT, &action, NULL) < 0)
        return -1;
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGCHLD);
    sigaddset(&signals, SIGTERM);
    sigaddset(&signals, SIGINT);
    if (sigprocmask(SIG_BLOCK, &signals, NULL) < 0)
        return -1;
    return signalfd(-1, &signals, SFD_CLOEXEC | SFD_NONBLOCK);
}

static void supervise(struct supervisor *supervisor, int signal_fd, const char *core_path)
{
    pid_t core = 0;
    int control = -1;
    long long core_retry = 0;
    long long shutdown_deadline = 0;
    supervisor->running = true;
    while (supervisor->running || services_live(supervisor) || core) {
        long long now = milliseconds();
        if (supervisor->running && !core && now >= core_retry) {
            core = spawn_core(core_path, &control);
            if (core < 0) {
                perror("garnet: spawn quartz-core");
                core = 0;
                core_retry = now + 1000;
            }
        }
        update_services(supervisor, now);
        publish_changes(supervisor);
        if (supervisor->boot_failed)
            supervisor->running = false;
        if (!supervisor->running && !shutdown_deadline) {
            shutdown_deadline = now + 2000;
            if (core)
                kill(-core, SIGTERM);
        }
        if (shutdown_deadline && core && now >= shutdown_deadline)
            kill(-core, SIGKILL);

        struct pollfd events[INSTANCE_LIMIT + 2] = {
            {signal_fd, POLLIN, 0}, {control, POLLIN, 0}
        };
        for (size_t i = 0; i < INSTANCE_LIMIT; ++i)
            events[i + 2] = (struct pollfd){
                supervisor->instances[i].definition ? supervisor->instances[i].notify : -1,
                POLLIN, 0
            };
        if (poll(events, INSTANCE_LIMIT + 2, 100) < 0 && errno != EINTR) {
            perror("garnet: poll");
            supervisor->running = false;
        }
        if (events[0].revents & POLLIN) {
            struct signalfd_siginfo signal;
            while (read(signal_fd, &signal, sizeof signal) == sizeof signal)
                if (signal.ssi_signo != SIGCHLD)
                    supervisor->running = false;
        }
        /* A readiness token can arrive in the same poll cycle as SIGCHLD. */
        for (size_t i = 0; i < INSTANCE_LIMIT; ++i)
            if (events[i + 2].revents)
                readiness(&supervisor->instances[i]);
        reap(supervisor, &core, &control, &core_retry);
        publish_changes(supervisor);
        if (supervisor->running && control >= 0 && (events[1].revents & POLLIN))
            handle_request(supervisor, control);
        publish_changes(supervisor);
        if (events[1].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            close_fd(&control);
            if (core)
                kill(-core, SIGKILL);
        }
    }
}

static int recovery(const char *shell)
{
    if (getpid() != 1)
        return 1;
    fprintf(stderr, "garnet: entering boot recovery\n");
    if (shell) {
        pid_t child = fork();
        if (child == 0) {
            child_setup();
            execl(shell, shell, "-i", (char *)NULL);
            perror(shell);
            _exit(127);
        }
        if (child < 0)
            perror("garnet: fork recovery shell");
    }
    /* Keep PID 1 alive and reap children even if recovery exits. */
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGCHLD);
    (void)sigprocmask(SIG_BLOCK, &signals, NULL);
    for (;;) {
        while (waitpid(-1, NULL, WNOHANG) > 0)
            continue;
        int signal;
        (void)sigwait(&signals, &signal);
    }
}

int main(int argc, char **argv)
{
    static struct supervisor supervisor;
    if (argc == 3 && !strcmp(argv[1], "--check") && getpid() != 1) {
        int result = read_manifest(argv[2], &supervisor.manifest);
        free_manifest(&supervisor.manifest);
        return result < 0;
    }
    bool process_groups = argc >= 2 && !strcmp(argv[1], "--process-groups");
    int start = process_groups ? 2 : 1;
    if ((argc != start + 2 && argc != start + 3) || argv[start][0] != '/' ||
        argv[start + 1][0] != '/' || (argc == start + 3 && argv[start + 2][0] != '/')) {
        fputs("usage: garnet [--process-groups] /quartz-core /manifest [/recovery-shell]\n", stderr);
        return recovery(NULL);
    }
    const char *shell = argc == start + 3 ? argv[start + 2] : NULL;
    if (read_manifest(argv[start + 1], &supervisor.manifest) < 0)
        return recovery(shell);

    if (!process_groups) {
        const char *root = "/sys/fs/cgroup/garnet";
        struct statfs filesystem;
        if (statfs("/sys/fs/cgroup", &filesystem) < 0 ||
            filesystem.f_type != CGROUP2_SUPER_MAGIC ||
            (mkdir(root, 0755) < 0 && errno != EEXIST)) {
            fputs("garnet: writable cgroup v2 is required\n", stderr);
            return recovery(shell);
        }
        supervisor.cgroups = root;
    }

    int signal_fd = signal_channel();
    if (signal_fd < 0) {
        perror("garnet: signal channel");
        return recovery(shell);
    }
    for (size_t i = 0; i < supervisor.manifest.count; ++i) {
        const struct definition *definition = &supervisor.manifest.definitions[i];
        if (definition->automatic)
            want_service(&supervisor, get_instance(&supervisor, definition, 0, 0, true));
    }

    supervise(&supervisor, signal_fd, argv[start]);
    close(signal_fd);
    free_manifest(&supervisor.manifest);
    if (supervisor.boot_failed)
        return recovery(shell);
    if (getpid() == 1) {
        sync();
        if (reboot(RB_POWER_OFF) < 0)
            perror("garnet: power off");
        return recovery(shell);
    }
    return 0;
}
