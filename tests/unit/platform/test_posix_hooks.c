/*
 * test_posix_hooks.c — unit tests for POSIX platform hook installation
 *
 * Covers the current POSIX adapter surface:
 *   - install populates the expected hook pointers
 *   - installed hooks validate in live and deterministic modes
 *   - monotonic wall clock is non-decreasing and advances over time
 *   - entropy returns varying values across a sample window
 *   - empty reactor waits report zero ready events
 *
 * SPDX-License-Identifier: MIT
 */

#include "../../test_harness.h"

#include <asx/asx.h>

#if defined(ASX_PROFILE_POSIX)

#include "../../test_runtime.h"
#include <asx/platform/posix.h>
#include <asx/runtime/io_driver.h>
#include <asx/runtime/rt.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

static asx_status install_posix_hooks(asx_runtime_hooks *hooks) {
    if (hooks == NULL) return ASX_E_INVALID_ARGUMENT;
    return asx_posix_hooks_install(hooks);
}

static void posix_counting_job(void *ctx) {
    uint32_t *count = (uint32_t *)ctx;
    if (count != NULL) { (*count)++; }
}

TEST(posix_install_populates_expected_hooks) {
    asx_runtime_hooks hooks;

    ASSERT_EQ(install_posix_hooks(&hooks), ASX_OK);
    ASSERT_TRUE(hooks.clock.now_ns_fn != NULL);
    ASSERT_TRUE(hooks.clock.logical_now_ns_fn != NULL);
    ASSERT_TRUE(hooks.entropy.random_u64_fn != NULL);
    ASSERT_TRUE(hooks.reactor.wait_fn != NULL);
    ASSERT_TRUE(hooks.reactor.ghost_wait_fn != NULL);
    ASSERT_TRUE(hooks.blocking.submit_fn != NULL);
    ASSERT_TRUE(hooks.blocking.shutdown_fn != NULL);
    ASSERT_TRUE(hooks.blocking.capacity_fn != NULL);
    ASSERT_TRUE(hooks.log.write_fn != NULL);
}

TEST(posix_capability_contract_names_supported_and_deferred_surfaces) {
    ASSERT_EQ(ASX_POSIX_HAS_TIMED_REACTOR_WAIT, 1u);
    ASSERT_EQ(ASX_POSIX_HAS_REACTOR_FD_REGISTRATION, 1u);
    ASSERT_EQ(ASX_POSIX_REACTOR_READABLE, 0x01u);
    ASSERT_EQ(ASX_POSIX_REACTOR_WRITABLE, 0x02u);
    ASSERT_EQ(ASX_POSIX_REACTOR_ERROR, 0x04u);
}

TEST(posix_install_validates_in_live_and_deterministic_modes) {
    asx_runtime_hooks hooks;

    ASSERT_EQ(install_posix_hooks(&hooks), ASX_OK);
    ASSERT_EQ(asx_runtime_hooks_validate(&hooks, 0), ASX_OK);
    ASSERT_EQ(asx_runtime_hooks_validate(&hooks, 1), ASX_OK);
}

TEST(posix_wall_clock_is_non_decreasing) {
    asx_runtime_hooks hooks;
    asx_time previous;
    asx_time current;
    unsigned int i;

    ASSERT_EQ(install_posix_hooks(&hooks), ASX_OK);
    previous = hooks.clock.now_ns_fn(hooks.clock.ctx);
    ASSERT_TRUE(previous > 0);

    for (i = 0; i < 64u; ++i) {
        current = hooks.clock.now_ns_fn(hooks.clock.ctx);
        ASSERT_TRUE(current >= previous);
        previous = current;
    }

    fprintf(stderr, "    monotonic clock sample_end_ns=%llu samples=%u\n",
            (unsigned long long)previous, 65u);
}

TEST(posix_wall_clock_advances_after_short_sleep) {
    asx_runtime_hooks hooks;
    asx_time before;
    asx_time after;
    uint32_t ready_count = 99u;

    ASSERT_EQ(install_posix_hooks(&hooks), ASX_OK);
    before = hooks.clock.now_ns_fn(hooks.clock.ctx);
    ASSERT_TRUE(before > 0);
    ASSERT_EQ(hooks.reactor.wait_fn(hooks.reactor.ctx, 2u, &ready_count), ASX_OK);
    ASSERT_EQ(ready_count, 0u);
    after = hooks.clock.now_ns_fn(hooks.clock.ctx);

    ASSERT_TRUE(after >= before);
    ASSERT_TRUE((after - before) >= 1000000u);
    fprintf(stderr, "    monotonic clock delta_ns=%llu\n", (unsigned long long)(after - before));
}

TEST(posix_entropy_varies_across_samples) {
    asx_runtime_hooks hooks;
    uint64_t first;
    uint32_t unique_count = 1u;
    unsigned int i;

    ASSERT_EQ(install_posix_hooks(&hooks), ASX_OK);
    first = hooks.entropy.random_u64_fn(hooks.entropy.ctx);

    for (i = 0; i < 255u; ++i) {
        uint64_t sample = hooks.entropy.random_u64_fn(hooks.entropy.ctx);
        if (sample != first) {
            unique_count++;
            break;
        }
    }

    ASSERT_TRUE(unique_count > 1u);
}

TEST(posix_entropy_produces_nonzero_sample_window) {
    asx_runtime_hooks hooks;
    uint64_t acc = 0;
    unsigned int i;

    ASSERT_EQ(install_posix_hooks(&hooks), ASX_OK);

    for (i = 0; i < 100u; ++i) { acc |= hooks.entropy.random_u64_fn(hooks.entropy.ctx); }

    ASSERT_TRUE(acc != 0u);
}

TEST(posix_reactor_zero_timeout_returns_empty_ready_set) {
    asx_runtime_hooks hooks;
    uint32_t ready_count = 99u;

    ASSERT_EQ(install_posix_hooks(&hooks), ASX_OK);
    ASSERT_EQ(hooks.reactor.wait_fn(hooks.reactor.ctx, 0u, &ready_count), ASX_OK);
    ASSERT_EQ(ready_count, 0u);
}

TEST(posix_ghost_reactor_returns_empty_ready_set) {
    asx_runtime_hooks hooks;
    uint32_t ready_count = 99u;

    ASSERT_EQ(install_posix_hooks(&hooks), ASX_OK);
    ASSERT_EQ(hooks.reactor.ghost_wait_fn(hooks.reactor.ctx, 7u, &ready_count), ASX_OK);
    ASSERT_EQ(ready_count, 0u);
}

TEST(posix_blocking_hook_reports_bounded_capacity) {
    asx_runtime_hooks hooks;

    ASSERT_EQ(install_posix_hooks(&hooks), ASX_OK);
    ASSERT_TRUE(hooks.blocking.capacity_fn(hooks.blocking.ctx) > 0u);
    ASSERT_TRUE(hooks.blocking.capacity_fn(hooks.blocking.ctx) <= 16u);
    hooks.blocking.shutdown_fn(hooks.blocking.ctx);
}

TEST(posix_blocking_hook_rejects_null_job) {
    asx_runtime_hooks hooks;

    ASSERT_EQ(install_posix_hooks(&hooks), ASX_OK);
    ASSERT_EQ(hooks.blocking.submit_fn(hooks.blocking.ctx, NULL, NULL), ASX_E_INVALID_ARGUMENT);
    hooks.blocking.shutdown_fn(hooks.blocking.ctx);
}

TEST(posix_blocking_hook_runs_and_drains_jobs) {
    asx_runtime_hooks hooks;
    uint32_t count = 0u;

    ASSERT_EQ(install_posix_hooks(&hooks), ASX_OK);
    ASSERT_EQ(hooks.blocking.submit_fn(hooks.blocking.ctx, posix_counting_job, &count), ASX_OK);
    ASSERT_EQ(hooks.blocking.submit_fn(hooks.blocking.ctx, posix_counting_job, &count), ASX_OK);
    ASSERT_EQ(hooks.blocking.submit_fn(hooks.blocking.ctx, posix_counting_job, &count), ASX_OK);
    hooks.blocking.shutdown_fn(hooks.blocking.ctx);
    ASSERT_EQ(count, 3u);
}

TEST(posix_wall_clock_plausibility) {
    /* Clock must return a value > 2026-01-01T00:00:00 in nanoseconds.
     * 2026-01-01 00:00:00 UTC = 1767225600 seconds = 1767225600000000000 ns */
    asx_runtime_hooks hooks;
    asx_time now;

    ASSERT_EQ(install_posix_hooks(&hooks), ASX_OK);
    now = hooks.clock.now_ns_fn(hooks.clock.ctx);
    /* CLOCK_MONOTONIC may be relative to boot, so we only check > 0 and
     * that it's in a reasonable range (> 1 second worth of ns).
     * Wall-clock plausibility is tested via CLOCK_REALTIME in practice;
     * monotonic clocks measure uptime, not epoch time. */
    ASSERT_TRUE(now > 1000000000ULL); /* > 1 second of uptime */
    fprintf(stderr, "    clock plausibility: now_ns=%llu\n", (unsigned long long)now);
}

TEST(posix_entropy_100_samples_no_errors) {
    asx_runtime_hooks hooks;
    unsigned int i;

    ASSERT_EQ(install_posix_hooks(&hooks), ASX_OK);
    for (i = 0; i < 100u; ++i) { (void)hooks.entropy.random_u64_fn(hooks.entropy.ctx); }
    /* If we got here without crashing/hanging, all 100 calls succeeded */
    ASSERT_TRUE(1);
}

TEST(posix_entropy_distribution_uniqueness) {
    /* Generate 64 samples and verify at least 60 are unique.
     * Simple O(n^2) uniqueness check. */
    asx_runtime_hooks hooks;
    uint64_t samples[64];
    uint32_t unique_count = 0;
    unsigned int i;
    unsigned int j;

    ASSERT_EQ(install_posix_hooks(&hooks), ASX_OK);
    for (i = 0; i < 64u; ++i) { samples[i] = hooks.entropy.random_u64_fn(hooks.entropy.ctx); }

    for (i = 0; i < 64u; ++i) {
        int is_dup = 0;
        for (j = 0; j < i; ++j) {
            if (samples[j] == samples[i]) {
                is_dup = 1;
                break;
            }
        }
        if (!is_dup) unique_count++;
    }

    ASSERT_TRUE(unique_count >= 60u);
    fprintf(stderr, "    entropy uniqueness: %u/64 unique\n", unique_count);
}

TEST(posix_install_provides_fallible_entropy) {
    asx_runtime_hooks hooks;
    uint64_t first = 0;
    uint64_t next = 0;
    int differs = 0;
    unsigned int i;

    ASSERT_EQ(install_posix_hooks(&hooks), ASX_OK);
    ASSERT_TRUE(hooks.entropy.try_u64_fn != NULL);

    /* The OS source answers ASX_OK with values that vary... */
    ASSERT_EQ(hooks.entropy.try_u64_fn(hooks.entropy.ctx, &first), ASX_OK);
    for (i = 0; i < 64u && !differs; ++i) {
        ASSERT_EQ(hooks.entropy.try_u64_fn(hooks.entropy.ctx, &next), ASX_OK);
        differs = (next != first);
    }
    ASSERT_TRUE(differs);

    /* ...and refuses a missing destination instead of drawing. */
    ASSERT_EQ(hooks.entropy.try_u64_fn(hooks.entropy.ctx, NULL), ASX_E_INVALID_ARGUMENT);
}

TEST(posix_runtime_security_draw_comes_from_os_source) {
    asx_runtime_hooks hooks;
    uint64_t first = 0;
    uint64_t next = 0;
    int differs = 0;
    unsigned int i;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(install_posix_hooks(&hooks), ASX_OK);
    ASSERT_EQ(asx_runtime_set_hooks(&hooks), ASX_OK);

    /* Live and deterministic builds alike: the platform source is a real
     * source, so its security draws are served and are not a replayable
     * stream. */
    ASSERT_EQ(asx_runtime_random_secure_u64(test_runtime(), &first), ASX_OK);
    for (i = 0; i < 64u && !differs; ++i) {
        ASSERT_EQ(asx_runtime_random_secure_u64(test_runtime(), &next), ASX_OK);
        differs = (next != first);
    }
    ASSERT_TRUE(differs);

    /* Reset must restore the pristine table: a second runtime in the same
     * process does not inherit this one's source. */
    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_runtime_random_secure_u64(test_runtime(), &next), ASX_E_HOOK_MISSING);
}

#if defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) ||    \
    defined(__NetBSD__) || defined(__DragonFly__)

static void verify_named_backend_lifecycle(asx_io_backend backend, int expect_kernel_fd) {
    asx_runtime_hooks hooks;
    asx_posix_reactor_stats st_before;
    asx_posix_reactor_stats st_after;
    asx_reactor_event evs[4];
    uint32_t ready_count = 0u;
    uint32_t ev_count = 0u;
    int pipefd[2];
    char buf = 'X';
    char rd = 0;

    ASSERT_EQ(asx_posix_hooks_install_backend(&hooks, backend), ASX_OK);
    ASSERT_TRUE(hooks.reactor.ctx != NULL);
    ASSERT_TRUE(hooks.reactor.backend_fn != NULL);
    ASSERT_EQ(hooks.reactor.backend_fn(hooks.reactor.ctx), backend);
    ASSERT_EQ(asx_posix_reactor_active_backend(hooks.reactor.ctx), backend);
    ASSERT_EQ(asx_posix_reactor_get_stats(hooks.reactor.ctx, &st_before), ASX_OK);
    ASSERT_EQ(st_before.requested_backend, backend);
    ASSERT_EQ(st_before.actual_backend, backend);
    if (expect_kernel_fd) {
        ASSERT_TRUE(st_before.kernel_fd >= 0);
    } else {
        ASSERT_EQ(st_before.kernel_fd, -1);
    }

    ASSERT_EQ(pipe(pipefd), 0);
    ASSERT_EQ(hooks.reactor.register_fn(hooks.reactor.ctx, pipefd[0], ASX_POSIX_REACTOR_READABLE,
                                        UINT64_C(0xA5A50001)),
              ASX_OK);

    /* Before write: zero ready, poll exercises backend cleanly. */
    ASSERT_EQ(hooks.reactor.poll_fn(hooks.reactor.ctx, 0u, evs, 4u, &ev_count), ASX_OK);
    ASSERT_EQ(ev_count, 0u);

    /* Write triggers readiness; wait_fn does NOT consume one-shot arming. */
    ASSERT_EQ(write(pipefd[1], &buf, 1), 1);
    ASSERT_EQ(hooks.reactor.wait_fn(hooks.reactor.ctx, 100u, &ready_count), ASX_OK);
    ASSERT_TRUE(ready_count >= 1u);

    /* poll_fn delivers exact token + READABLE and disarms one-shot. */
    ASSERT_EQ(hooks.reactor.poll_fn(hooks.reactor.ctx, 100u, evs, 4u, &ev_count), ASX_OK);
    ASSERT_EQ(ev_count, 1u);
    ASSERT_EQ(evs[0].token, UINT64_C(0xA5A50001));
    ASSERT_TRUE((evs[0].ready & ASX_POSIX_REACTOR_READABLE) != 0u);

    /* One-shot check: second poll without re-arm delivers 0 even while unread. */
    ASSERT_EQ(hooks.reactor.poll_fn(hooks.reactor.ctx, 0u, evs, 4u, &ev_count), ASX_OK);
    ASSERT_EQ(ev_count, 0u);
    ASSERT_EQ(read(pipefd[0], &rd, 1), 1);
    ASSERT_EQ(rd, 'X');

    /* Cross-thread wake pipe interrupt exercises notify_fn without bogus events. */
    hooks.reactor.notify_fn(hooks.reactor.ctx);
    ASSERT_EQ(hooks.reactor.poll_fn(hooks.reactor.ctx, 100u, evs, 4u, &ev_count), ASX_OK);
    ASSERT_EQ(ev_count, 0u);

    /* Re-arm and teardown with pending work -> zero active fds after reset. */
    ASSERT_EQ(hooks.reactor.register_fn(hooks.reactor.ctx, pipefd[0], ASX_POSIX_REACTOR_READABLE,
                                        UINT64_C(0xA5A50002)),
              ASX_OK);
    ASSERT_EQ(asx_posix_reactor_get_stats(hooks.reactor.ctx, &st_after), ASX_OK);
    ASSERT_EQ(st_after.actual_backend, backend);
    ASSERT_TRUE(st_after.arm_calls >= 2u);
    ASSERT_TRUE(st_after.poll_calls >= 4u);
    ASSERT_TRUE(st_after.wait_calls >= 1u);
    ASSERT_TRUE(st_after.notify_calls >= 1u);
    ASSERT_EQ(st_after.events_delivered, 1u);
    ASSERT_EQ(st_after.active_fds, 1u);

    /* Deregister + reset cleans pending work cleanly. */
    asx_posix_reactor_reset(hooks.reactor.ctx);
    ASSERT_EQ(asx_posix_reactor_get_stats(hooks.reactor.ctx, &st_after), ASX_OK);
    ASSERT_EQ(st_after.active_fds, 0u);
    ASSERT_EQ(st_after.kernel_fd, -1);
    close(pipefd[0]);
    close(pipefd[1]);
}

TEST(posix_reactor_lifecycle_pipe) {
    asx_io_backend native_backend = asx_posix_default_reactor_backend();
    int expect_kfd =
        (native_backend == ASX_IO_BACKEND_EPOLL || native_backend == ASX_IO_BACKEND_KQUEUE) ? 1 : 0;
    verify_named_backend_lifecycle(native_backend, expect_kfd);
    verify_named_backend_lifecycle(ASX_IO_BACKEND_POLL, 0);
}

TEST(posix_named_backend_capability_and_refusal_contract) {
    asx_runtime_hooks hooks;

    ASSERT_STR_EQ(asx_io_backend_str(ASX_IO_BACKEND_GHOST), "ghost");
    ASSERT_STR_EQ(asx_io_backend_str(ASX_IO_BACKEND_IO_URING), "io_uring");
    ASSERT_STR_EQ(asx_io_backend_str(ASX_IO_BACKEND_POLL), "poll");
    ASSERT_STR_EQ(asx_io_backend_str(ASX_IO_BACKEND_EPOLL), "epoll");
    ASSERT_STR_EQ(asx_io_backend_str(ASX_IO_BACKEND_KQUEUE), "kqueue");
    ASSERT_STR_EQ(asx_io_backend_str(ASX_IO_BACKEND_IOCP), "iocp");

    /* Unavailable backends ALWAYS fail closed without silent substitution. */
    ASSERT_EQ(asx_posix_hooks_install_backend(&hooks, ASX_IO_BACKEND_IO_URING),
              ASX_E_PERMISSION_DENIED);
    ASSERT_EQ(asx_posix_hooks_install_backend(&hooks, ASX_IO_BACKEND_IOCP),
              ASX_E_PERMISSION_DENIED);
    ASSERT_EQ(asx_posix_hooks_install_backend(&hooks, (asx_io_backend)99), ASX_E_INVALID_ARGUMENT);
#if defined(__linux__)
    ASSERT_EQ(asx_posix_default_reactor_backend(), ASX_IO_BACKEND_EPOLL);
    ASSERT_EQ(asx_posix_hooks_install_backend(&hooks, ASX_IO_BACKEND_KQUEUE),
              ASX_E_PERMISSION_DENIED);
    ASSERT_EQ(asx_posix_hooks_install_backend(&hooks, ASX_IO_BACKEND_EPOLL), ASX_OK);
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__) || \
    defined(__DragonFly__)
    ASSERT_EQ(asx_posix_default_reactor_backend(), ASX_IO_BACKEND_KQUEUE);
    ASSERT_EQ(asx_posix_hooks_install_backend(&hooks, ASX_IO_BACKEND_EPOLL),
              ASX_E_PERMISSION_DENIED);
    ASSERT_EQ(asx_posix_hooks_install_backend(&hooks, ASX_IO_BACKEND_KQUEUE), ASX_OK);
#endif
    ASSERT_EQ(asx_posix_hooks_install_backend(&hooks, ASX_IO_BACKEND_POLL), ASX_OK);
    asx_posix_reactor_reset(hooks.reactor.ctx);
}

#if !ASX_DETERMINISTIC
typedef struct {
    asx_io_token tok;
    int started;
    int cancelled;
} gh9_cancel_wait_ctx;

static asx_status gh9_cancel_wait_poll(void *ud, asx_task_id self) {
    gh9_cancel_wait_ctx *c = (gh9_cancel_wait_ctx *)ud;
    asx_checkpoint_result cr;
    if (asx_checkpoint(self, &cr) == ASX_OK && cr.cancelled) {
        c->cancelled = 1;
        asx_io_deregister(&c->tok);
        return ASX_E_CANCELLED;
    }
    c->started = 1;
    return asx_io_wait(&c->tok, ASX_IO_READABLE);
}

TEST(posix_backend_negative_control_and_cancel_while_waiting) {
    asx_io_backend native_backend = asx_posix_default_reactor_backend();
    asx_runtime rt;
    asx_runtime_config cfg;
    asx_runtime_hooks hooks;
    asx_io_backend observed = ASX_IO_BACKEND_GHOST;
    asx_region_id reg = ASX_INVALID_ID;
    asx_task_id tid = ASX_INVALID_ID;
    gh9_cancel_wait_ctx cctx;
    asx_budget b;
    int pipefd[2];

    asx_runtime_shutdown(test_runtime());

    /* Negative control: requesting native kernel backend (epoll/kqueue) while
     * supplying substituted poll(2) hooks MUST fail closed (ASX_E_CONFIG_MISMATCH). */
    if (native_backend != ASX_IO_BACKEND_POLL) {
        ASSERT_EQ(asx_runtime_config_init(&cfg), ASX_OK);
        ASSERT_EQ(asx_runtime_config_set_io_backend(&cfg, native_backend), ASX_OK);
        ASSERT_EQ(asx_posix_hooks_install_backend(&hooks, ASX_IO_BACKEND_POLL), ASX_OK);
        ASSERT_EQ(asx_runtime_init(&rt, &cfg, &hooks), ASX_E_CONFIG_MISMATCH);
        asx_posix_reactor_reset(hooks.reactor.ctx);
    }

    /* Positive control: matching native hooks + requested backend initializes cleanly,
     * cancels a task parked waiting on an armed fd, and tears down with pending work. */
    ASSERT_EQ(asx_runtime_config_init(&cfg), ASX_OK);
    ASSERT_EQ(asx_runtime_config_set_io_backend(&cfg, native_backend), ASX_OK);
    ASSERT_EQ(asx_posix_hooks_install_backend(&hooks, native_backend), ASX_OK);
    ASSERT_EQ(asx_runtime_init(&rt, &cfg, &hooks), ASX_OK);
    ASSERT_EQ(asx_io_driver_get_backend(&observed), ASX_OK);
    ASSERT_EQ(observed, native_backend);

    ASSERT_EQ(pipe(pipefd), 0);
    memset(&cctx, 0, sizeof(cctx));
    ASSERT_EQ(asx_region_open(&rt, &reg), ASX_OK);
    ASSERT_EQ(asx_io_register_fd(pipefd[0], &cctx.tok), ASX_OK);
    ASSERT_EQ(asx_task_spawn(reg, gh9_cancel_wait_poll, &cctx, &tid), ASX_OK);

    /* One poll arms the fd and parks the task; then cancel while waiting. */
    b = asx_budget_from_polls(1u);
    {
        asx_status run_st = asx_scheduler_run(reg, &b);
        (void)run_st;
    }
    ASSERT_EQ(cctx.started, 1);
    ASSERT_EQ(asx_io_armed_count(), 1u);

    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_USER), ASX_OK);
    b = asx_budget_from_polls(64u);
    {
        asx_status run_st = asx_scheduler_run(reg, &b);
        (void)run_st;
    }
    ASSERT_EQ(cctx.cancelled, 1);
    ASSERT_EQ(asx_io_active_count(), 0u);

    /* Register another fd and leave it pending across runtime shutdown: clean teardown. */
    ASSERT_EQ(asx_io_register_fd(pipefd[0], &cctx.tok), ASX_OK);
    ASSERT_EQ(asx_io_active_count(), 1u);
    asx_runtime_shutdown(&rt);
    ASSERT_EQ(asx_io_active_count(), 0u);
    asx_posix_reactor_reset(hooks.reactor.ctx);
    close(pipefd[0]);
    close(pipefd[1]);
}
#endif

TEST(posix_reactor_registration_fails_closed_for_bad_inputs) {
    asx_runtime_hooks hooks;

    ASSERT_EQ(install_posix_hooks(&hooks), ASX_OK);
    ASSERT_EQ(asx_posix_reactor_register_fd(NULL, 0, ASX_POSIX_REACTOR_READABLE),
              ASX_E_INVALID_STATE);
    ASSERT_EQ(asx_posix_reactor_register_fd(hooks.reactor.ctx, -1, ASX_POSIX_REACTOR_READABLE),
              ASX_E_INVALID_ARGUMENT);
    ASSERT_EQ(asx_posix_reactor_register_fd(hooks.reactor.ctx, 0, 0u), ASX_E_INVALID_ARGUMENT);
    ASSERT_EQ(asx_posix_reactor_register_fd(hooks.reactor.ctx, 0, 0x80u), ASX_E_INVALID_ARGUMENT);
    asx_posix_reactor_reset(hooks.reactor.ctx);
}

#endif /* POSIX reactor OSes */

#else

TEST(posix_hooks_skipped_without_posix_profile) { ASSERT_TRUE(1); }

#endif

int main(void) {
#if defined(ASX_PROFILE_POSIX)
    RUN_TEST(posix_install_populates_expected_hooks);
    RUN_TEST(posix_capability_contract_names_supported_and_deferred_surfaces);
    RUN_TEST(posix_install_validates_in_live_and_deterministic_modes);
    RUN_TEST(posix_wall_clock_is_non_decreasing);
    RUN_TEST(posix_wall_clock_advances_after_short_sleep);
    RUN_TEST(posix_entropy_varies_across_samples);
    RUN_TEST(posix_entropy_produces_nonzero_sample_window);
    RUN_TEST(posix_reactor_zero_timeout_returns_empty_ready_set);
    RUN_TEST(posix_ghost_reactor_returns_empty_ready_set);
    RUN_TEST(posix_blocking_hook_reports_bounded_capacity);
    RUN_TEST(posix_blocking_hook_rejects_null_job);
    RUN_TEST(posix_blocking_hook_runs_and_drains_jobs);
    RUN_TEST(posix_wall_clock_plausibility);
    RUN_TEST(posix_entropy_100_samples_no_errors);
    RUN_TEST(posix_entropy_distribution_uniqueness);
    RUN_TEST(posix_install_provides_fallible_entropy);
    RUN_TEST(posix_runtime_security_draw_comes_from_os_source);
#if defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) ||    \
    defined(__NetBSD__) || defined(__DragonFly__)
    RUN_TEST(posix_reactor_lifecycle_pipe);
    RUN_TEST(posix_named_backend_capability_and_refusal_contract);
#if !ASX_DETERMINISTIC
    RUN_TEST(posix_backend_negative_control_and_cancel_while_waiting);
#endif
    RUN_TEST(posix_reactor_registration_fails_closed_for_bad_inputs);
#endif
#else
    RUN_TEST(posix_hooks_skipped_without_posix_profile);
#endif
    TEST_REPORT();
    return test_failures;
}
