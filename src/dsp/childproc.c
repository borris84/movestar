/* Adapted from wwvsim-schwung's spawn_capture_stdout, adding stdin, a timeout
 * and cancellation.
 *
 * stdin and stdout are socketpairs rather than pipes so that writing to a child
 * that has already exited can never raise SIGPIPE inside the host process. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "childproc.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define POLL_SLICE_MS 50

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void close_fd(int *fd) {
    if (*fd >= 0) close(*fd);
    *fd = -1;
}

static int make_channel(int fds[2]) {
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) return -1;
    for (int i = 0; i < 2; i++) {
        fcntl(fds[i], F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
        int one = 1;
        setsockopt(fds[i], SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    }
    return 0;
}

mv_spawn_result_t mv_spawn(const char *path, char *const argv[],
                           const void *in, size_t in_len,
                           char *out, size_t out_cap,
                           int timeout_ms, const atomic_bool *cancel) {
    mv_spawn_result_t res = {MV_SPAWN_FAILED, -1, 0, 0};
    int to_child[2] = {-1, -1}, from_child[2] = {-1, -1};
    if (out_cap) out[0] = '\0';

    if (make_channel(to_child) != 0) return res;
    if (make_channel(from_child) != 0) {
        close_fd(&to_child[0]);
        close_fd(&to_child[1]);
        return res;
    }

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, to_child[1], STDIN_FILENO);
    posix_spawn_file_actions_adddup2(&actions, from_child[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);

    /* The host process's signal mask and ignored signals are not ours to pass
     * on. */
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    sigset_t none, all;
    sigemptyset(&none);
    sigfillset(&all);
    posix_spawnattr_setsigmask(&attr, &none);
    posix_spawnattr_setsigdefault(&attr, &all);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);

    /* A minimal environment: in particular, no inherited LD_PRELOAD. */
    char path_env[] = "PATH=/usr/bin:/bin";
    char *envp[] = {path_env, NULL};

    pid_t pid;
    int rc = posix_spawn(&pid, path, &actions, &attr, argv, envp);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);
    close_fd(&to_child[1]);
    close_fd(&from_child[1]);
    if (rc != 0) {
        close_fd(&to_child[0]);
        close_fd(&from_child[0]);
        return res;
    }

    fcntl(to_child[0], F_SETFL, O_NONBLOCK);
    fcntl(from_child[0], F_SETFL, O_NONBLOCK);

    const char *inp = in;
    size_t sent = 0;
    if (in_len == 0) close_fd(&to_child[0]);

    long long deadline = now_ms() + timeout_ms;
    mv_spawn_status_t killed = MV_SPAWN_EXITED;
    int reaped = 0, status = 0, have_status = 0;

    while (from_child[0] >= 0 || !reaped) {
        if (cancel && atomic_load(cancel)) killed = MV_SPAWN_CANCELLED;
        else if (now_ms() >= deadline) killed = MV_SPAWN_TIMEOUT;
        if (killed != MV_SPAWN_EXITED) break;

        struct pollfd pf[2];
        int n = 0, in_idx = -1, out_idx = -1;
        if (to_child[0] >= 0) {
            in_idx = n;
            pf[n++] = (struct pollfd){to_child[0], POLLOUT, 0};
        }
        if (from_child[0] >= 0) {
            out_idx = n;
            pf[n++] = (struct pollfd){from_child[0], POLLIN, 0};
        }
        poll(pf, (nfds_t)n, from_child[0] >= 0 ? POLL_SLICE_MS : 5);

        if (in_idx >= 0 && pf[in_idx].revents) {
            ssize_t w = send(to_child[0], inp + sent, in_len - sent, MSG_NOSIGNAL);
            if (w > 0) sent += (size_t)w;
            if (sent == in_len || (w < 0 && errno != EAGAIN && errno != EINTR))
                close_fd(&to_child[0]);
        }
        if (out_idx >= 0 && pf[out_idx].revents) {
            char tmp[1024];
            ssize_t r = recv(from_child[0], tmp, sizeof(tmp), 0);
            if (r > 0) {
                size_t room = out_cap ? out_cap - 1 - res.out_len : 0;
                size_t take = (size_t)r < room ? (size_t)r : room;
                memcpy(out + res.out_len, tmp, take);
                res.out_len += take;
                if (take < (size_t)r) res.truncated = 1;
            } else if (r == 0 || (errno != EAGAIN && errno != EINTR)) {
                close_fd(&from_child[0]);
            }
        }
        if (!reaped) {
            pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid) {
                reaped = 1;
                have_status = 1;
            } else if (w < 0 && errno == ECHILD) {
                /* The host reaps or ignores SIGCHLD; exit status is lost. */
                reaped = 1;
            }
        }
    }

    if (killed != MV_SPAWN_EXITED && !reaped) {
        kill(pid, SIGKILL);
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
    }
    close_fd(&to_child[0]);
    close_fd(&from_child[0]);
    if (out_cap) out[res.out_len] = '\0';

    if (killed != MV_SPAWN_EXITED) {
        res.status = killed;
    } else if (have_status && WIFSIGNALED(status)) {
        res.status = MV_SPAWN_SIGNALED;
    } else {
        res.status = MV_SPAWN_EXITED;
        if (have_status && WIFEXITED(status)) res.exit_code = WEXITSTATUS(status);
    }
    return res;
}
