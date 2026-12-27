#include "visualizer.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

struct Visualizer {
    pid_t pid;
    int fd;
    int fps;
    unsigned char pending[VISUALIZER_BARS];
    size_t pending_len;
    unsigned char prev[VISUALIZER_BARS];
    int has_prev;
    float bars[VISUALIZER_BARS];
    int playing;
    int missing;
    int64_t last_rx_ms;
    int64_t retry_at_ms;
};

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int make_conf_fd(int fps)
{
    int fd = memfd_create("ulisten-cava", 0);
    if (fd < 0)
        return -1;
    char buf[512];
    int len = snprintf(buf, sizeof(buf),
                       "[general]\n"
                       "framerate = %d\n"
                       "autosens = 1\n"
                       "sensitivity = 100\n"
                       "bars = %d\n"
                       "lower_cutoff_freq = 50\n"
                       "higher_cutoff_freq = 10000\n"
                       "sleep_timer = 2\n"
                       "\n"
                       "[output]\n"
                       "method = raw\n"
                       "raw_target = /dev/stdout\n"
                       "data_format = binary\n"
                       "bit_format = 8bit\n"
                       "channels = stereo\n",
                       fps, VISUALIZER_BARS);
    if (len <= 0 || len >= (int)sizeof(buf) ||
        write(fd, buf, (size_t)len) != len || lseek(fd, 0, SEEK_SET) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void close_fd(Visualizer *v)
{
    if (v->fd >= 0)
        close(v->fd);
    v->fd = -1;
    v->pending_len = 0;
}

Visualizer *visualizer_new(int fps)
{
    Visualizer *v = calloc(1, sizeof(*v));
    if (!v)
        abort();
    v->fd = -1;
    visualizer_set_fps(v, fps);
    return v;
}

void visualizer_set_fps(Visualizer *v, int fps)
{
    if (!v)
        return;
    if (fps < VISUALIZER_MIN_FPS)
        fps = VISUALIZER_MIN_FPS;
    if (fps > VISUALIZER_MAX_FPS)
        fps = VISUALIZER_MAX_FPS;
    v->fps = fps;
}

int visualizer_start(Visualizer *v)
{
    if (!v)
        return -1;
    if (v->pid > 0)
        return 0;
    if (v->missing)
        return -1;
    int64_t now = now_ms();
    if (now < v->retry_at_ms)
        return -1;
    int conf_fd = make_conf_fd(v->fps);
    if (conf_fd < 0) {
        v->retry_at_ms = now + 5000;
        return -1;
    }
    char conf_path[64];
    snprintf(conf_path, sizeof(conf_path), "/proc/self/fd/%d", conf_fd);

    int fds[2];
    if (pipe2(fds, O_CLOEXEC) < 0) {
        close(conf_fd);
        v->retry_at_ms = now + 5000;
        return -1;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(conf_fd);
        close(fds[0]);
        close(fds[1]);
        v->retry_at_ms = now + 5000;
        return -1;
    }
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (getppid() == 1)
            _exit(0);
        if (dup2(fds[1], STDOUT_FILENO) < 0)
            _exit(127);
        close(fds[0]);
        close(fds[1]);
        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) {
            if (dn != STDERR_FILENO)
                dup2(dn, STDERR_FILENO);
            if (dn != STDERR_FILENO)
                close(dn);
        }
        const char *bin = getenv("ULISTEN_CAVA");
        if (!bin || !bin[0])
            bin = "cava";
        execlp(bin, bin, "-p", conf_path, (char *)NULL);
        _exit(127);
    }

    close(conf_fd);
    close(fds[1]);
    int fl = fcntl(fds[0], F_GETFL, 0);
    if (fl >= 0)
        fcntl(fds[0], F_SETFL, fl | O_NONBLOCK);
    v->pid = pid;
    v->fd = fds[0];
    v->pending_len = 0;
    v->has_prev = 0;
    return 0;
}

void visualizer_stop(Visualizer *v)
{
    if (!v)
        return;
    close_fd(v);
    if (v->pid > 0) {
        pid_t pid = v->pid;
        v->pid = 0;
        kill(pid, SIGTERM);
        int64_t deadline = now_ms() + 100;
        for (;;) {
            int st = 0;
            pid_t r = waitpid(pid, &st, WNOHANG);
            if (r == pid || (r < 0 && errno != EINTR))
                break;
            if (now_ms() >= deadline) {
                kill(pid, SIGKILL);
                while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
                }
                break;
            }
            struct timespec ts = { 0, 1000000 };
            nanosleep(&ts, NULL);
        }
    }
    memset(v->bars, 0, sizeof(v->bars));
    v->pending_len = 0;
    v->has_prev = 0;
}

void visualizer_free(Visualizer *v)
{
    if (!v)
        return;
    visualizer_stop(v);
    free(v);
}

int visualizer_fd(const Visualizer *v)
{
    return v ? v->fd : -1;
}

int visualizer_handle_fd(Visualizer *v)
{
    if (!v || v->fd < 0)
        return 0;
    int changed = 0;
    for (;;) {
        unsigned char buf[512];
        ssize_t n = read(v->fd, buf, sizeof(buf));
        if (n > 0) {
            for (ssize_t i = 0; i < n; i++) {
                v->pending[v->pending_len++] = buf[i];
                if (v->pending_len < VISUALIZER_BARS)
                    continue;
                v->pending_len = 0;
                if (!v->playing)
                    continue;
                int diff = !v->has_prev ||
                           memcmp(v->pending, v->prev, VISUALIZER_BARS) != 0;
                v->last_rx_ms = now_ms();
                if (!diff)
                    continue;
                memcpy(v->prev, v->pending, VISUALIZER_BARS);
                v->has_prev = 1;
                for (int b = 0; b < VISUALIZER_BARS; b++)
                    v->bars[b] = (float)v->pending[b] / 255.0f;
                changed = 1;
            }
            continue;
        }
        if (n == 0) {
            close_fd(v);
            break;
        }
        if (errno == EINTR)
            continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            break;
        close_fd(v);
        break;
    }
    return changed;
}

int visualizer_tick(Visualizer *v, int playing)
{
    if (!v)
        return 0;
    int changed = 0;
    int64_t now = now_ms();
    if (v->pid > 0) {
        int st = 0;
        pid_t r = waitpid(v->pid, &st, WNOHANG);
        if (r == v->pid) {
            v->pid = 0;
            close_fd(v);
            if (WIFEXITED(st) && WEXITSTATUS(st) == 127)
                v->missing = 1;
            else
                v->retry_at_ms = now + 5000;
        } else if (r < 0 && errno == ECHILD) {
            v->pid = 0;
            close_fd(v);
        }
    }

    if (!playing) {
        v->playing = 0;
        int any = 0;
        for (int i = 0; i < VISUALIZER_BARS; i++) {
            if (v->bars[i] != 0.0f) {
                v->bars[i] = 0.0f;
                any = 1;
            }
        }
        if (any) {
            v->has_prev = 0;
            changed = 1;
        }
        return changed;
    }

    v->playing = 1;
    if (now - v->last_rx_ms > 250) {
        int any = 0;
        for (int i = 0; i < VISUALIZER_BARS; i++) {
            if (v->bars[i] > 0.0f) {
                float nb = v->bars[i] * 0.5f;
                if (nb < 0.01f)
                    nb = 0.0f;
                v->bars[i] = nb;
                any = 1;
            }
        }
        if (any) {
            v->has_prev = 0;
            changed = 1;
        }
    }
    return changed;
}

const float *visualizer_bars(const Visualizer *v, int *count)
{
    if (count)
        *count = v ? VISUALIZER_BARS : 0;
    return v ? v->bars : NULL;
}
