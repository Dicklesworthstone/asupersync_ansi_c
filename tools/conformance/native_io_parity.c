/*
 * native_io_parity.c — live POSIX native reactor & real I/O parity probe
 *
 * Exercises named POSIX reactor backends (epoll on Linux, kqueue on macOS/BSD,
 * poll(2) everywhere) with strict no-substitution verification and four real
 * I/O workloads matching tools/conformance/native_io_parity_rust.rs:
 *   1. tcp_loopback: short 3-chunk transfer + peer EOF + deadline timeout + wakeup race
 *   2. file_io: write + short 4-byte chunked read + EOF + missing-file NOT_FOUND
 *   3. subprocess: stdout capture + non-zero exit (42) + cancel/kill
 *   4. http_loopback: split-transfer HTTP/1.1 200 OK + slow-peer deadline timeout
 *
 * Also enforces:
 *   - negative control: requesting native kernel backend (epoll/kqueue) with
 *     substituted poll(2) hooks must fail closed with ASX_E_CONFIG_MISMATCH
 *   - process-wide open FD leak check (fd_delta == 0 across the entire run)
 *
 * Build (POSIX live):
 *   cc -std=c99 -Wall -Wextra -Wpedantic -Werror -Iinclude -DASX_PROFILE_POSIX \
 *      -DASX_CODEC_JSON -DASX_DETERMINISTIC=0 -o native_io_parity \
 *      tools/conformance/native_io_parity.c build-posix-live/lib/libasx.a -lpthread
 *
 * SPDX-License-Identifier: MIT
 */

#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include <asx/asx.h>
#include <asx/fs/fs.h>
#include <asx/net/net.h>
#include <asx/platform/posix.h>
#include <asx/process/process.h>
#include <asx/runtime/io_driver.h>
#include <asx/runtime/rt.h>
#include <asx/time/sleep.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#if defined(ASX_PROFILE_POSIX) && !ASX_DETERMINISTIC

#define IGNORE_ST(expr)                                                                            \
    do {                                                                                           \
        asx_status st_ign_ = (expr);                                                               \
        (void)st_ign_;                                                                             \
    } while (0)

static int count_open_fds(void) {
    int fd;
    int count = 0;
    for (fd = 0; fd < 1024; fd++) {
        if (fcntl(fd, F_GETFD) != -1) count++;
    }
    return count;
}

static asx_io_backend parse_backend_arg(const char *arg, int *ok) {
    *ok = 1;
    if (strcmp(arg, "epoll") == 0) return ASX_IO_BACKEND_EPOLL;
    if (strcmp(arg, "kqueue") == 0) return ASX_IO_BACKEND_KQUEUE;
    if (strcmp(arg, "poll") == 0) return ASX_IO_BACKEND_POLL;
    if (strcmp(arg, "io_uring") == 0) return ASX_IO_BACKEND_IO_URING;
    if (strcmp(arg, "iocp") == 0) return ASX_IO_BACKEND_IOCP;
    if (strcmp(arg, "ghost") == 0) return ASX_IO_BACKEND_GHOST;
    *ok = 0;
    return ASX_IO_BACKEND_GHOST;
}

/* -------------------------------------------------------------------
 * Workload 1: TCP loopback (3-chunk short transfer + EOF + deadline + wakeup)
 * ------------------------------------------------------------------- */

typedef struct {
    asx_tcp_listener listener;
    asx_tcp_stream conn;
    int accepted;
    uint32_t chunk_idx;
    uint32_t chunk_off;
    int done;
    int failed;
} tcp_sender_ctx;

static const char *g_tcp_chunks[3] = {"alpha|", "beta|", "gamma"};

static asx_status tcp_sender_poll(void *ud, asx_task_id self) {
    tcp_sender_ctx *s = (tcp_sender_ctx *)ud;
    asx_status st;
    (void)self;

    if (!s->accepted) {
        st = asx_tcp_listener_poll_accept(s->listener, &s->conn, NULL);
        if (st == ASX_E_PENDING) return ASX_E_PENDING;
        if (st != ASX_OK) {
            s->failed = 1;
            return st;
        }
        s->accepted = 1;
        IGNORE_ST(asx_tcp_stream_set_nodelay(s->conn, 1));
    }

    while (s->chunk_idx < 3u) {
        const char *c = g_tcp_chunks[s->chunk_idx];
        uint32_t clen = (uint32_t)strlen(c);
        uint32_t wrote = 0u;
        st = asx_tcp_stream_write(s->conn, (const uint8_t *)(c + s->chunk_off), clen - s->chunk_off,
                                  &wrote);
        if (st == ASX_E_PENDING) return ASX_E_PENDING;
        if (st != ASX_OK) {
            s->failed = 1;
            return st;
        }
        s->chunk_off += wrote;
        if (s->chunk_off >= clen) {
            s->chunk_idx++;
            s->chunk_off = 0u;
            if (s->chunk_idx < 3u) return ASX_E_PENDING; /* yield between chunks */
        }
    }

    IGNORE_ST(asx_tcp_stream_shutdown_write(s->conn));
    IGNORE_ST(asx_tcp_stream_close(s->conn));
    s->done = 1;
    return ASX_OK;
}

typedef struct {
    asx_socket_addr addr;
    asx_tcp_stream conn;
    int connected;
    char received[64];
    uint32_t len;
    int eof_observed;
    int failed;
} tcp_reader_ctx;

static asx_status tcp_reader_poll(void *ud, asx_task_id self) {
    tcp_reader_ctx *r = (tcp_reader_ctx *)ud;
    asx_status st;
    (void)self;

    if (!r->connected) {
        st = asx_tcp_connect(&r->conn, &r->addr);
        if (st != ASX_OK) {
            r->failed = 1;
            return st;
        }
        r->connected = 1;
    }

    for (;;) {
        uint8_t tmp[5]; /* force short reads */
        uint32_t n = 0u;
        st = asx_tcp_stream_read(r->conn, tmp, sizeof(tmp), &n);
        if (st == ASX_E_PENDING) return ASX_E_PENDING;
        if (st != ASX_OK) {
            r->failed = 1;
            return st;
        }
        if (n == 0u) {
            r->eof_observed = 1;
            IGNORE_ST(asx_tcp_stream_close(r->conn));
            return ASX_OK;
        }
        if (r->len + n < sizeof(r->received)) {
            memcpy(r->received + r->len, tmp, n);
            r->len += n;
            r->received[r->len] = '\0';
        }
    }
}

typedef struct {
    asx_tcp_listener listener;
    asx_tcp_stream conn;
    int accepted;
} silent_peer_ctx;

static asx_status silent_peer_poll(void *ud, asx_task_id self) {
    silent_peer_ctx *p = (silent_peer_ctx *)ud;
    asx_checkpoint_result cr;
    if (asx_checkpoint(self, &cr) == ASX_OK && cr.cancelled) {
        if (p->accepted) IGNORE_ST(asx_tcp_stream_close(p->conn));
        return ASX_E_CANCELLED;
    }
    if (!p->accepted) {
        asx_status st = asx_tcp_listener_poll_accept(p->listener, &p->conn, NULL);
        if (st == ASX_E_PENDING) return ASX_E_PENDING;
        if (st == ASX_OK) p->accepted = 1;
    }
    IGNORE_ST(asx_task_park(self));
    return ASX_E_PENDING;
}

typedef struct {
    asx_socket_addr addr;
    asx_tcp_stream conn;
    int connected;
    asx_sleep_state timer;
    int timer_armed;
    int timed_out;
} timeout_reader_ctx;

static asx_status timeout_reader_poll(void *ud, asx_task_id self) {
    timeout_reader_ctx *c = (timeout_reader_ctx *)ud;
    asx_status st;
    uint8_t b[8];
    uint32_t n = 0u;
    (void)self;

    if (!c->connected) {
        st = asx_tcp_connect(&c->conn, &c->addr);
        if (st != ASX_OK) return st;
        c->connected = 1;
    }
    if (!c->timer_armed) {
        st = asx_sleep_init(&c->timer, UINT64_C(30000000)); /* 30 ms deadline */
        if (st != ASX_OK) return st;
        c->timer_armed = 1;
    }
    st = asx_tcp_stream_read(c->conn, b, sizeof(b), &n);
    if (st == ASX_OK) {
        IGNORE_ST(asx_tcp_stream_close(c->conn));
        return ASX_OK;
    }
    st = asx_sleep_poll(&c->timer, self);
    if (st == ASX_OK) {
        c->timed_out = 1;
        IGNORE_ST(asx_tcp_stream_close(c->conn));
        return ASX_E_TIMED_OUT;
    }
    return ASX_E_PENDING;
}

typedef struct {
    int write_fd;
} wake_thread_arg;

static void *wake_writer_thread(void *arg) {
    wake_thread_arg *w = (wake_thread_arg *)arg;
    struct timespec ts;
    ssize_t n;
    ts.tv_sec = 0;
    ts.tv_nsec = 8000000L; /* 8 ms */
    (void)nanosleep(&ts, NULL);
    n = write(w->write_fd, "WAKE", 4u);
    (void)n;
    return NULL;
}

typedef struct {
    int read_fd;
    asx_io_token tok;
    char got[8];
    uint32_t len;
} wake_reader_ctx;

static asx_status wake_reader_poll(void *ud, asx_task_id self) {
    wake_reader_ctx *r = (wake_reader_ctx *)ud;
    ssize_t n;
    (void)self;
    for (;;) {
        n = read(r->read_fd, r->got + r->len, 4u - r->len);
        if (n > 0) {
            r->len += (uint32_t)n;
            r->got[r->len] = '\0';
            if (r->len >= 4u) {
                asx_io_deregister(&r->tok);
                return ASX_OK;
            }
        } else {
            return asx_io_wait(&r->tok, ASX_IO_READABLE);
        }
    }
}

static int run_tcp_workload(asx_runtime *rt, char *out_payload, size_t payload_cap, int *out_eof,
                            int *out_timeout, int *out_wakeup) {
    asx_region_id reg = ASX_INVALID_ID;
    asx_socket_addr bind_addr = asx_socket_addr_loopback(0);
    asx_socket_addr bound_addr;
    tcp_sender_ctx sender;
    tcp_reader_ctx reader;
    silent_peer_ctx silent;
    timeout_reader_ctx treader;
    asx_task_id t1 = ASX_INVALID_ID;
    asx_task_id t2 = ASX_INVALID_ID;
    asx_budget b;
    int pipefd[2];
    int fl;
    pthread_t thr;
    wake_thread_arg warg;
    wake_reader_ctx wctx;

    /* 1a. Short 3-chunk loopback transfer + EOF */
    if (asx_region_open(rt, &reg) != ASX_OK) return 0;
    memset(&sender, 0, sizeof(sender));
    memset(&reader, 0, sizeof(reader));
    if (asx_tcp_listener_bind(&sender.listener, &bind_addr) != ASX_OK) return 0;
    if (asx_tcp_listener_local_addr(sender.listener, &bound_addr) != ASX_OK) return 0;
    reader.addr = bound_addr;
    if (asx_task_spawn(reg, tcp_sender_poll, &sender, &t1) != ASX_OK) return 0;
    if (asx_task_spawn(reg, tcp_reader_poll, &reader, &t2) != ASX_OK) return 0;
    b = asx_budget_from_polls(4000u);
    IGNORE_ST(asx_scheduler_run(reg, &b));
    IGNORE_ST(asx_tcp_listener_close(sender.listener));
    IGNORE_ST(asx_region_drain(reg, &b));
    if (!sender.done || sender.failed || reader.failed) return 0;
    if (strlen(reader.received) + 1u > payload_cap) return 0;
    memcpy(out_payload, reader.received, strlen(reader.received) + 1u);
    *out_eof = reader.eof_observed;

    /* 1b. Deadline expiry against silent peer */
    if (asx_region_open(rt, &reg) != ASX_OK) return 0;
    memset(&silent, 0, sizeof(silent));
    memset(&treader, 0, sizeof(treader));
    if (asx_tcp_listener_bind(&silent.listener, &bind_addr) != ASX_OK) return 0;
    if (asx_tcp_listener_local_addr(silent.listener, &bound_addr) != ASX_OK) return 0;
    treader.addr = bound_addr;
    if (asx_task_spawn(reg, silent_peer_poll, &silent, &t1) != ASX_OK) return 0;
    if (asx_task_spawn(reg, timeout_reader_poll, &treader, &t2) != ASX_OK) return 0;
    b = asx_budget_from_polls(4000u);
    {
        asx_time now_t = 0u;
        if (asx_runtime_now_ns(rt, &now_t) == ASX_OK) b.deadline = now_t + UINT64_C(500000000);
    }
    IGNORE_ST(asx_scheduler_run(reg, &b));
    IGNORE_ST(asx_task_cancel(t1, ASX_CANCEL_USER));
    b = asx_budget_from_polls(256u);
    IGNORE_ST(asx_scheduler_run(reg, &b));
    IGNORE_ST(asx_tcp_listener_close(silent.listener));
    IGNORE_ST(asx_region_drain(reg, &b));
    *out_timeout = treader.timed_out;

    /* 1c. Cross-thread wakeup race on real reactor fd */
    if (pipe(pipefd) != 0) return 0;
    fl = fcntl(pipefd[0], F_GETFL, 0);
    if (fl < 0 || fcntl(pipefd[0], F_SETFL, fl | O_NONBLOCK) != 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return 0;
    }
    if (asx_region_open(rt, &reg) != ASX_OK) {
        close(pipefd[0]);
        close(pipefd[1]);
        return 0;
    }
    memset(&wctx, 0, sizeof(wctx));
    wctx.read_fd = pipefd[0];
    if (asx_io_register_fd(pipefd[0], &wctx.tok) != ASX_OK) {
        close(pipefd[0]);
        close(pipefd[1]);
        return 0;
    }
    if (asx_task_spawn(reg, wake_reader_poll, &wctx, &t1) != ASX_OK) {
        close(pipefd[0]);
        close(pipefd[1]);
        return 0;
    }
    warg.write_fd = pipefd[1];
    if (pthread_create(&thr, NULL, wake_writer_thread, &warg) != 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return 0;
    }
    b = asx_budget_from_polls(4000u);
    IGNORE_ST(asx_scheduler_run(reg, &b));
    (void)pthread_join(thr, NULL);
    IGNORE_ST(asx_region_drain(reg, &b));
    close(pipefd[0]);
    close(pipefd[1]);
    *out_wakeup = (strcmp(wctx.got, "WAKE") == 0) ? 1 : 0;
    return 1;
}

/* -------------------------------------------------------------------
 * Workload 2: Real File I/O (write, short reads, EOF, NOT_FOUND)
 * ------------------------------------------------------------------- */

static int run_file_workload(uint32_t *out_bytes, uint32_t *out_chunks, int *out_eof,
                             int *out_not_found) {
    char dir_tmpl[] = "/tmp/asx_parity_XXXXXX";
    char file_buf[256];
    char missing_buf[256];
    asx_fs_path dir_p;
    asx_fs_path file_p;
    asx_fs_path missing_p;
    asx_file_handle fh;
    const uint8_t data[] = "line1\nline2\n";
    uint32_t written = 0u;
    uint32_t total = 0u;
    uint32_t chunks = 0u;
    uint8_t acc[32];
    int eof = 0;
    asx_status st;

    if (mkdtemp(dir_tmpl) == NULL) return 0;
    (void)snprintf(file_buf, sizeof(file_buf), "%s/sample.txt", dir_tmpl);
    (void)snprintf(missing_buf, sizeof(missing_buf), "%s/nope.txt", dir_tmpl);
    if (asx_fs_path_from_cstr(&dir_p, dir_tmpl) != ASX_OK ||
        asx_fs_path_from_cstr(&file_p, file_buf) != ASX_OK ||
        asx_fs_path_from_cstr(&missing_p, missing_buf) != ASX_OK) {
        return 0;
    }

    st = asx_fs_file_open(&fh, &file_p, ASX_FS_OPEN_CREATE | ASX_FS_OPEN_WRITE | ASX_FS_OPEN_READ);
    if (st != ASX_OK) return 0;
    st = asx_fs_file_write(fh, data, 12u, &written);
    if (st != ASX_OK || written != 12u) {
        IGNORE_ST(asx_fs_file_close(fh));
        return 0;
    }
    if (asx_fs_file_rewind(fh) != ASX_OK) {
        IGNORE_ST(asx_fs_file_close(fh));
        return 0;
    }

    for (;;) {
        uint8_t tmp[4]; /* short 4-byte reads */
        uint32_t n = 0u;
        st = asx_fs_file_read(fh, tmp, sizeof(tmp), &n);
        if (st != ASX_OK) {
            IGNORE_ST(asx_fs_file_close(fh));
            return 0;
        }
        if (n == 0u) {
            eof = 1;
            break;
        }
        if (total + n <= sizeof(acc)) memcpy(acc + total, tmp, n);
        total += n;
        chunks++;
    }
    IGNORE_ST(asx_fs_file_close(fh));

    st = asx_fs_file_open(&fh, &missing_p, ASX_FS_OPEN_READ);
    *out_not_found = (st == ASX_E_NOT_FOUND) ? 1 : 0;

    IGNORE_ST(asx_fs_remove_file(&file_p));
    IGNORE_ST(asx_fs_remove_dir(&dir_p));

    if (total != 12u || memcmp(acc, data, 12u) != 0) return 0;
    *out_bytes = total;
    *out_chunks = chunks;
    *out_eof = eof;
    return 1;
}

/* -------------------------------------------------------------------
 * Workload 3: Real Subprocess (stdout capture, exit 42, cancel/kill)
 * ------------------------------------------------------------------- */

static int run_subprocess_workload(char *out_stdout, size_t cap, int32_t *out_exit42,
                                   int *out_cancel_killed) {
    asx_process_command cmd;
    asx_process_handle h;
    asx_process_output out;
    asx_process_exit_status es;
    asx_status st;

    /* 3a. Stdout capture */
    asx_process_command_init(&cmd, "/bin/sh");
    if (asx_process_command_arg(&cmd, "-c") != ASX_OK ||
        asx_process_command_arg(&cmd, "printf 'hello-subproc'") != ASX_OK) {
        return 0;
    }
    asx_process_command_stdout(&cmd, ASX_PROCESS_STDIO_PIPED);
    if (asx_process_command_spawn(&cmd, &h) != ASX_OK) return 0;
    if (asx_process_wait_with_output(h, &out) != ASX_OK) {
        IGNORE_ST(asx_process_release(h));
        return 0;
    }
    IGNORE_ST(asx_process_release(h));
    if (out.exit_code != 0 || out.stdout_len + 1u > cap) return 0;
    memcpy(out_stdout, out.stdout_data, out.stdout_len);
    out_stdout[out.stdout_len] = '\0';

    /* 3b. Non-zero exit code 42 */
    asx_process_command_init(&cmd, "/bin/sh");
    if (asx_process_command_arg(&cmd, "-c") != ASX_OK ||
        asx_process_command_arg(&cmd, "exit 42") != ASX_OK) {
        return 0;
    }
    if (asx_process_command_spawn(&cmd, &h) != ASX_OK) return 0;
    if (asx_process_wait_with_output(h, &out) != ASX_OK) {
        IGNORE_ST(asx_process_release(h));
        return 0;
    }
    IGNORE_ST(asx_process_release(h));
    *out_exit42 = out.exit_code;

    /* 3c. Kill / cancel long-running child */
    asx_process_command_init(&cmd, "/bin/sh");
    if (asx_process_command_arg(&cmd, "-c") != ASX_OK ||
        asx_process_command_arg(&cmd, "sleep 5") != ASX_OK) {
        return 0;
    }
    asx_process_command_kill_on_drop(&cmd, 1u);
    if (asx_process_command_spawn(&cmd, &h) != ASX_OK) return 0;
    if (asx_process_kill(h, 9) != ASX_OK) {
        IGNORE_ST(asx_process_release(h));
        return 0;
    }
    do {
        st = asx_process_poll_status(h, &es);
        if (st == ASX_E_PENDING) {
            struct timespec ts;
            ts.tv_sec = 0;
            ts.tv_nsec = 2000000L;
            (void)nanosleep(&ts, NULL);
        }
    } while (st == ASX_E_PENDING);
    IGNORE_ST(asx_process_release(h));
    *out_cancel_killed = (st == ASX_OK && es.code != 0) ? 1 : 0;
    return 1;
}

/* -------------------------------------------------------------------
 * Workload 4: Real HTTP/1.1 Loopback (split transfer 200 + slow timeout)
 * ------------------------------------------------------------------- */

typedef struct {
    asx_tcp_listener listener;
    asx_tcp_stream conn;
    int accepted;
    int got_req;
    int phase;
    uint32_t off;
    int done;
} http_srv_ctx;

static const char *g_http_hdr = "HTTP/1.1 200 OK\r\nContent-Length: 11\r\n\r\n";
static const char *g_http_body = "hello-world";

static asx_status http_srv_poll(void *ud, asx_task_id self) {
    http_srv_ctx *s = (http_srv_ctx *)ud;
    asx_status st;
    (void)self;

    if (!s->accepted) {
        st = asx_tcp_listener_poll_accept(s->listener, &s->conn, NULL);
        if (st == ASX_E_PENDING) return ASX_E_PENDING;
        if (st != ASX_OK) return st;
        s->accepted = 1;
    }
    if (!s->got_req) {
        uint8_t rbuf[128];
        uint32_t n = 0u;
        st = asx_tcp_stream_read(s->conn, rbuf, sizeof(rbuf), &n);
        if (st == ASX_E_PENDING) return ASX_E_PENDING;
        if (st != ASX_OK) return st;
        s->got_req = 1;
    }
    if (s->phase == 0) {
        uint32_t hlen = (uint32_t)strlen(g_http_hdr);
        uint32_t wrote = 0u;
        st = asx_tcp_stream_write(s->conn, (const uint8_t *)(g_http_hdr + s->off), hlen - s->off,
                                  &wrote);
        if (st == ASX_E_PENDING) return ASX_E_PENDING;
        if (st != ASX_OK) return st;
        s->off += wrote;
        if (s->off < hlen) return ASX_E_PENDING;
        s->phase = 1;
        s->off = 0u;
        return ASX_E_PENDING; /* force split header/body transfer */
    }
    {
        uint32_t blen = (uint32_t)strlen(g_http_body);
        uint32_t wrote = 0u;
        st = asx_tcp_stream_write(s->conn, (const uint8_t *)(g_http_body + s->off), blen - s->off,
                                  &wrote);
        if (st == ASX_E_PENDING) return ASX_E_PENDING;
        if (st != ASX_OK) return st;
        s->off += wrote;
        if (s->off < blen) return ASX_E_PENDING;
    }
    IGNORE_ST(asx_tcp_stream_shutdown_write(s->conn));
    IGNORE_ST(asx_tcp_stream_close(s->conn));
    s->done = 1;
    return ASX_OK;
}

typedef struct {
    asx_socket_addr addr;
    asx_tcp_stream conn;
    int connected;
    int sent_req;
    char raw[256];
    uint32_t raw_len;
    int status;
    char body[64];
} http_cli_ctx;

static asx_status http_cli_poll(void *ud, asx_task_id self) {
    http_cli_ctx *c = (http_cli_ctx *)ud;
    const char *req = "GET /ok HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    asx_status st;
    (void)self;

    if (!c->connected) {
        st = asx_tcp_connect(&c->conn, &c->addr);
        if (st != ASX_OK) return st;
        c->connected = 1;
    }
    if (!c->sent_req) {
        uint32_t wrote = 0u;
        st = asx_tcp_stream_write(c->conn, (const uint8_t *)req, (uint32_t)strlen(req), &wrote);
        if (st == ASX_E_PENDING) return ASX_E_PENDING;
        if (st != ASX_OK) return st;
        c->sent_req = 1;
    }
    for (;;) {
        uint8_t tmp[16];
        uint32_t n = 0u;
        st = asx_tcp_stream_read(c->conn, tmp, sizeof(tmp), &n);
        if (st == ASX_E_PENDING) return ASX_E_PENDING;
        if (st != ASX_OK) return st;
        if (n == 0u) {
            const char *sep;
            IGNORE_ST(asx_tcp_stream_close(c->conn));
            c->raw[c->raw_len] = '\0';
            if (strncmp(c->raw, "HTTP/1.1 200", 12u) == 0) c->status = 200;
            sep = strstr(c->raw, "\r\n\r\n");
            if (sep != NULL) {
                const char *bptr = sep + 4;
                size_t blen = strlen(bptr);
                if (blen >= sizeof(c->body)) blen = sizeof(c->body) - 1u;
                memcpy(c->body, bptr, blen);
                c->body[blen] = '\0';
            }
            return ASX_OK;
        }
        if (c->raw_len + n < sizeof(c->raw)) {
            memcpy(c->raw + c->raw_len, tmp, n);
            c->raw_len += n;
        }
    }
}

static int run_http_workload(asx_runtime *rt, int *out_status, char *out_body, size_t body_cap,
                             int *out_slow_timeout) {
    asx_region_id reg = ASX_INVALID_ID;
    asx_socket_addr bind_addr = asx_socket_addr_loopback(0);
    asx_socket_addr bound_addr;
    http_srv_ctx srv;
    http_cli_ctx cli;
    silent_peer_ctx slow;
    timeout_reader_ctx tcli;
    asx_task_id t1 = ASX_INVALID_ID;
    asx_task_id t2 = ASX_INVALID_ID;
    asx_budget b;

    if (asx_region_open(rt, &reg) != ASX_OK) return 0;
    memset(&srv, 0, sizeof(srv));
    memset(&cli, 0, sizeof(cli));
    if (asx_tcp_listener_bind(&srv.listener, &bind_addr) != ASX_OK) return 0;
    if (asx_tcp_listener_local_addr(srv.listener, &bound_addr) != ASX_OK) return 0;
    cli.addr = bound_addr;
    if (asx_task_spawn(reg, http_srv_poll, &srv, &t1) != ASX_OK) return 0;
    if (asx_task_spawn(reg, http_cli_poll, &cli, &t2) != ASX_OK) return 0;
    b = asx_budget_from_polls(4000u);
    IGNORE_ST(asx_scheduler_run(reg, &b));
    IGNORE_ST(asx_tcp_listener_close(srv.listener));
    IGNORE_ST(asx_region_drain(reg, &b));
    if (!srv.done || cli.status != 200 || strlen(cli.body) + 1u > body_cap) return 0;
    *out_status = cli.status;
    memcpy(out_body, cli.body, strlen(cli.body) + 1u);

    /* Slow HTTP peer deadline expiry */
    if (asx_region_open(rt, &reg) != ASX_OK) return 0;
    memset(&slow, 0, sizeof(slow));
    memset(&tcli, 0, sizeof(tcli));
    if (asx_tcp_listener_bind(&slow.listener, &bind_addr) != ASX_OK) return 0;
    if (asx_tcp_listener_local_addr(slow.listener, &bound_addr) != ASX_OK) return 0;
    tcli.addr = bound_addr;
    if (asx_task_spawn(reg, silent_peer_poll, &slow, &t1) != ASX_OK) return 0;
    if (asx_task_spawn(reg, timeout_reader_poll, &tcli, &t2) != ASX_OK) return 0;
    b = asx_budget_from_polls(4000u);
    IGNORE_ST(asx_scheduler_run(reg, &b));
    IGNORE_ST(asx_task_cancel(t1, ASX_CANCEL_USER));
    b = asx_budget_from_polls(256u);
    IGNORE_ST(asx_scheduler_run(reg, &b));
    IGNORE_ST(asx_tcp_listener_close(slow.listener));
    IGNORE_ST(asx_region_drain(reg, &b));
    *out_slow_timeout = tcli.timed_out;
    return 1;
}

int main(int argc, char **argv) {
    asx_io_backend requested = asx_posix_default_reactor_backend();
    asx_io_backend native_default = asx_posix_default_reactor_backend();
    asx_io_backend observed = ASX_IO_BACKEND_GHOST;
    asx_runtime rt;
    asx_runtime_config cfg;
    asx_runtime_hooks hooks;
    asx_posix_reactor_stats stats;
    int fd_before;
    int fd_after;
    int neg_control_rejected = 0;
    char tcp_payload[64] = "";
    int tcp_eof = 0;
    int tcp_timeout = 0;
    int tcp_wakeup = 0;
    uint32_t file_bytes = 0u;
    uint32_t file_chunks = 0u;
    int file_eof = 0;
    int file_not_found = 0;
    char sub_stdout[64] = "";
    int32_t sub_exit42 = 0;
    int sub_cancel_killed = 0;
    int http_status = 0;
    char http_body[64] = "";
    int http_slow_timeout = 0;
    asx_status st;
    int i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--backend") == 0 && i + 1 < argc) {
            int ok = 0;
            requested = parse_backend_arg(argv[++i], &ok);
            if (!ok) {
                fprintf(stderr, "unknown backend: %s\n", argv[i]);
                return 2;
            }
        }
    }

    fd_before = count_open_fds();

    /* Negative control: requesting native kernel backend with substituted poll hooks must fail. */
    if (native_default != ASX_IO_BACKEND_POLL) {
        if (asx_runtime_config_init(&cfg) == ASX_OK &&
            asx_runtime_config_set_io_backend(&cfg, native_default) == ASX_OK &&
            asx_posix_hooks_install_backend(&hooks, ASX_IO_BACKEND_POLL) == ASX_OK) {
            st = asx_runtime_init(&rt, &cfg, &hooks);
            neg_control_rejected = (st == ASX_E_CONFIG_MISMATCH) ? 1 : 0;
            if (st == ASX_OK) asx_runtime_shutdown(&rt);
            asx_posix_reactor_reset(hooks.reactor.ctx);
        }
    } else {
        neg_control_rejected = 1;
    }

    if (asx_runtime_config_init(&cfg) != ASX_OK) return 1;
    st = asx_runtime_config_set_io_backend(&cfg, requested);
    if (st != ASX_OK) {
        fprintf(stderr, "backend %s refused fail-closed: %s\n", asx_io_backend_str(requested),
                asx_status_str(st));
        return 3;
    }
    st = asx_posix_hooks_install_backend(&hooks, requested);
    if (st != ASX_OK) {
        fprintf(stderr, "posix hook install for %s failed: %s\n", asx_io_backend_str(requested),
                asx_status_str(st));
        return 3;
    }
    st = asx_runtime_init(&rt, &cfg, &hooks);
    if (st != ASX_OK) {
        fprintf(stderr, "runtime init failed: %s\n", asx_status_str(st));
        return 1;
    }
    if (asx_io_driver_get_backend(&observed) != ASX_OK || observed != requested) {
        fprintf(stderr, "backend mismatch: requested=%s observed=%s\n",
                asx_io_backend_str(requested), asx_io_backend_str(observed));
        asx_runtime_shutdown(&rt);
        return 1;
    }

    if (!run_tcp_workload(&rt, tcp_payload, sizeof(tcp_payload), &tcp_eof, &tcp_timeout,
                          &tcp_wakeup) ||
        !run_file_workload(&file_bytes, &file_chunks, &file_eof, &file_not_found) ||
        !run_subprocess_workload(sub_stdout, sizeof(sub_stdout), &sub_exit42, &sub_cancel_killed) ||
        !run_http_workload(&rt, &http_status, http_body, sizeof(http_body), &http_slow_timeout)) {
        fprintf(stderr, "workload execution failed\n");
        asx_runtime_shutdown(&rt);
        asx_posix_reactor_reset(hooks.reactor.ctx);
        return 1;
    }

    memset(&stats, 0, sizeof(stats));
    IGNORE_ST(asx_posix_reactor_get_stats(hooks.reactor.ctx, &stats));
    asx_runtime_shutdown(&rt);
    asx_posix_reactor_reset(hooks.reactor.ctx);
    fd_after = count_open_fds();

    printf("{\n");
    printf("  \"impl\": \"c\",\n");
    printf("  \"requested_backend\": \"%s\",\n", asx_io_backend_str(requested));
    printf("  \"actual_backend\": \"%s\",\n", asx_io_backend_str(stats.actual_backend));
    printf("  \"kernel_fd_active\": %s,\n", stats.kernel_fd >= 0 ? "true" : "false");
    printf("  \"reactor_arm_calls\": %llu,\n", (unsigned long long)stats.arm_calls);
    printf("  \"reactor_poll_calls\": %llu,\n", (unsigned long long)stats.poll_calls);
    printf("  \"negative_control_substitution_rejected\": %s,\n",
           neg_control_rejected ? "true" : "false");
    printf("  \"workloads\": {\n");
    printf("    \"tcp_loopback\": {\"payload\": \"%s\", \"eof\": %s, \"timeout\": %s, \"wakeup\": "
           "%s},\n",
           tcp_payload, tcp_eof ? "true" : "false", tcp_timeout ? "true" : "false",
           tcp_wakeup ? "true" : "false");
    printf("    \"file_io\": {\"bytes\": %u, \"short_read_chunks\": %u, \"eof\": %s, "
           "\"not_found\": %s},\n",
           (unsigned)file_bytes, (unsigned)file_chunks, file_eof ? "true" : "false",
           file_not_found ? "true" : "false");
    printf("    \"subprocess\": {\"stdout\": \"%s\", \"exit_42\": %d, \"cancel_killed\": %s},\n",
           sub_stdout, (int)sub_exit42, sub_cancel_killed ? "true" : "false");
    printf("    \"http_loopback\": {\"status\": %d, \"body\": \"%s\", \"slow_timeout\": %s}\n",
           http_status, http_body, http_slow_timeout ? "true" : "false");
    printf("  },\n");
    printf("  \"fd_delta\": %d,\n", fd_after - fd_before);
    printf("  \"unrun_combinations\": [\"linux/io_uring (unavailable: fail-closed)\", "
           "\"windows/iocp (unavailable: fail-closed)\"]\n");
    printf("}\n");

    if (!neg_control_rejected || fd_after != fd_before || stats.actual_backend != requested ||
        stats.arm_calls == 0u || stats.poll_calls == 0u) {
        return 1;
    }
    return 0;
}

#else
int main(void) {
    fprintf(stderr, "native_io_parity requires PROFILE=POSIX DETERMINISTIC=0\n");
    return 77;
}
#endif
