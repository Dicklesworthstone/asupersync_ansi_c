/*
 * test_actor.c — unit tests for the GenServer port (Rust gen_server.rs):
 * a server task on an mpsc mailbox, casts and calls from client tasks,
 * stop and join, cancellation and drain, failing callbacks.
 *
 * Rust parity of the traces, obligations and schedules is covered by the
 * conformance fixtures fixtures/rust_reference_v2/actor-*.json; these tests
 * cover the C API's own contract.
 *
 * SPDX-License-Identifier: MIT
 */

#include "../../test_runtime.h"
#include <asx/actor/actor.h>
#include <asx/core/budget.h>
#include <asx/core/cancel.h>
#include <asx/link/link.h>
#include <asx/monitor/monitor.h>
#include <asx/runtime/lab.h>
#include <asx/runtime/runtime.h>
#include <asx/runtime/trace.h>
#include <asx/time/sleep.h>
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Test harness                                                        */
/* ------------------------------------------------------------------ */

static int g_pass, g_fail;
static asx_status st_sink_;
#define MUST_OK(expr)                                                                              \
    do {                                                                                           \
        st_sink_ = (expr);                                                                         \
        (void)st_sink_;                                                                            \
    } while (0)

#define ASSERT(cond, msg)                                                                          \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("  FAIL: %s (line %d)\n", msg, __LINE__);                                       \
            g_fail++;                                                                              \
            return;                                                                                \
        }                                                                                          \
    } while (0)

#define RUN(fn)                                                                                    \
    do {                                                                                           \
        int before_ = g_fail;                                                                      \
        printf("  " #fn "...\n");                                                                  \
        fn();                                                                                      \
        if (g_fail == before_) g_pass++;                                                           \
    } while (0)

/* ------------------------------------------------------------------ */
/* Regions and scheduling                                              */
/* ------------------------------------------------------------------ */

static asx_region_id g_root;

/* A fresh runtime with one root region. */
static void setup(void) {
    asx_runtime_reset(test_runtime());
    MUST_OK(asx_region_open(test_runtime(), &g_root));
}

static asx_region_id child_region(void) {
    asx_region_id r = ASX_INVALID_ID;
    MUST_OK(asx_region_open_child(g_root, &r));
    return r;
}

/* Run a region's subtree until nothing is runnable. */
static void run(asx_region_id region) {
    asx_budget b = asx_budget_from_polls(1000);
    st_sink_ = asx_scheduler_run(region, &b);
    (void)st_sink_;
}

/* Exactly one poll in a region's subtree. */
static void run_one_poll(asx_region_id region) {
    asx_budget b = asx_budget_from_polls(1);
    st_sink_ = asx_scheduler_run(region, &b);
    (void)st_sink_;
}

static asx_outcome_severity task_outcome(asx_actor_handle h) {
    asx_task_id tid = ASX_INVALID_ID;
    asx_outcome o;
    MUST_OK(asx_actor_task_id(h, &tid));
    o.severity = ASX_OUTCOME_OK;
    MUST_OK(asx_task_get_outcome(tid, &o));
    return o.severity;
}

/* ------------------------------------------------------------------ */
/* Behaviors                                                           */
/* ------------------------------------------------------------------ */

/* Records what it was given: casts in order, the call count, init and
 * terminate. A call replies with the sum of the casts plus the request. */
typedef struct {
    uint64_t log[80];
    uint32_t casts;
    uint32_t calls;
    uint64_t sum;
    int init_called;
    int term_called;
    asx_status term_reason;
    uint32_t fail_cast_at; /* 1-based cast that fails, 0 for none */
    int fail_init;
} rec_state;

static asx_status rec_init(void *state, asx_actor_handle self) {
    rec_state *s = (rec_state *)state;
    (void)self;
    s->init_called++;
    return s->fail_init ? ASX_E_INVALID_STATE : ASX_OK;
}

static asx_status rec_cast(void *state, uint64_t msg, asx_actor_handle self) {
    rec_state *s = (rec_state *)state;
    (void)self;
    if (s->casts < 80u) s->log[s->casts] = msg;
    s->casts++;
    s->sum += msg;
    if (s->fail_cast_at != 0u && s->casts == s->fail_cast_at) return ASX_E_INVALID_STATE;
    return ASX_OK;
}

static asx_status rec_call(void *state, uint64_t request, uint64_t *reply, asx_actor_handle self) {
    rec_state *s = (rec_state *)state;
    (void)self;
    s->calls++;
    *reply = s->sum + request;
    return ASX_OK;
}

static void rec_terminate(void *state, asx_status reason, asx_actor_handle self) {
    rec_state *s = (rec_state *)state;
    (void)self;
    s->term_called++;
    s->term_reason = reason;
}

static const asx_actor_behavior g_rec = {
    rec_init, rec_cast, rec_call, rec_terminate, NULL, NULL, ASX_ACTOR_OVERFLOW_REJECT, NULL};

static asx_actor_handle spawn_rec(asx_region_id region, rec_state *state, uint32_t capacity) {
    asx_actor_handle h;
    memset(state, 0, sizeof(*state));
    h.slot = UINT32_MAX;
    h.generation = 0;
    MUST_OK(asx_actor_spawn(&h, region, &g_rec, state, capacity));
    return h;
}

/* ------------------------------------------------------------------ */
/* A client task running a short script of server operations          */
/* ------------------------------------------------------------------ */

typedef enum { CL_CAST, CL_CALL, CL_STOP_JOIN, CL_INFO } cl_kind;

typedef struct {
    cl_kind kind;
    uint64_t arg;
    asx_status status; /* ASX_E_PENDING until the step returned */
    uint64_t reply;
} cl_step;

typedef struct {
    asx_actor_handle server;
    asx_cx cx;
    cl_step steps[8];
    uint32_t n;
    uint32_t pc;
    asx_actor_op op;
    int stop_sent;
} client;

static asx_status client_poll(void *user_data, asx_task_id self) {
    client *c = (client *)user_data;
    (void)self;
    while (c->pc < c->n) {
        cl_step *s = &c->steps[c->pc];
        asx_status st = ASX_E_INVALID_STATE;
        switch (s->kind) {
        case CL_CAST: st = asx_actor_cast(c->server, &c->cx, s->arg, &c->op); break;
        case CL_INFO: st = asx_actor_send_info(c->server, &c->cx, s->arg, &c->op); break;
        case CL_CALL: st = asx_actor_call(c->server, &c->cx, s->arg, &c->op, &s->reply); break;
        case CL_STOP_JOIN:
            if (!c->stop_sent) {
                MUST_OK(asx_actor_stop(c->server));
                c->stop_sent = 1;
            }
            st = asx_actor_join(c->server, &c->cx);
            break;
        }
        if (st == ASX_E_PENDING) return ASX_E_PENDING;
        s->status = st;
        c->pc++;
        memset(&c->op, 0, sizeof(c->op));
        c->stop_sent = 0;
    }
    return ASX_OK;
}

static void client_add(client *c, cl_kind kind, uint64_t arg) {
    c->steps[c->n].kind = kind;
    c->steps[c->n].arg = arg;
    c->steps[c->n].status = ASX_E_PENDING;
    c->steps[c->n].reply = 0;
    c->n++;
}

static void client_start(client *c, asx_actor_handle server, asx_region_id region) {
    asx_task_id id = ASX_INVALID_ID;
    c->server = server;
    c->pc = 0;
    memset(&c->op, 0, sizeof(c->op));
    c->stop_sent = 0;
    MUST_OK(asx_task_spawn(region, client_poll, c, &id));
    MUST_OK(asx_cx_init(&c->cx, region, id, ASX_CAP_NONE));
}

/* ------------------------------------------------------------------ */
/* Spawn                                                               */
/* ------------------------------------------------------------------ */

static void test_spawn_basic(void) {
    rec_state s;
    asx_actor_handle h;
    asx_task_id tid = ASX_INVALID_ID;
    setup();
    h = spawn_rec(g_root, &s, 4);
    ASSERT(asx_actor_is_alive(h), "a spawned server is alive");
    ASSERT(asx_actor_get_state(h) == ASX_ACTOR_CREATED, "Created until first polled");
    ASSERT(asx_actor_task_id(h, &tid) == ASX_OK && tid != ASX_INVALID_ID, "it has a task");
    ASSERT(asx_actor_mailbox_count(h) == 0u, "empty mailbox");
    ASSERT(asx_actor_exit_reason(h) == ASX_OK, "no exit reason while alive");
    ASSERT(s.init_called == 0, "init waits for the first poll");
}

static void test_spawn_rejects_bad_arguments(void) {
    rec_state s;
    asx_actor_handle h;
    setup();
    ASSERT(asx_actor_spawn(NULL, g_root, &g_rec, &s, 4) == ASX_E_INVALID_ARGUMENT, "NULL out");
    ASSERT(asx_actor_spawn(&h, g_root, NULL, &s, 4) == ASX_E_INVALID_ARGUMENT, "NULL behavior");
    ASSERT(asx_actor_spawn(&h, g_root, &g_rec, &s, 0) == ASX_E_INVALID_ARGUMENT, "capacity 0");
    ASSERT(asx_actor_spawn(&h, g_root, &g_rec, &s, ASX_ACTOR_MAILBOX_CAPACITY + 1u) ==
               ASX_E_INVALID_ARGUMENT,
           "capacity above the maximum");
}

static void test_spawn_arena_exhaustion(void) {
    rec_state s;
    asx_actor_handle h;
    asx_status st = ASX_OK;
    uint32_t n = 0;
    setup();
    while (n <= ASX_MAX_ACTORS) {
        st = asx_actor_spawn(&h, g_root, &g_rec, &s, 1);
        if (st != ASX_OK) break;
        n++;
    }
    ASSERT(n >= 1u && n <= ASX_MAX_ACTORS, "at most ASX_MAX_ACTORS live servers");
    ASSERT(st == ASX_E_RESOURCE_EXHAUSTED, "a full arena refuses with RESOURCE_EXHAUSTED");
}

static void test_spawn_refused_by_region_limit(void) {
    rec_state s;
    asx_actor_handle h;
    asx_region_limits limits;
    setup();
    MUST_OK(asx_region_get_limits(g_root, &limits));
    limits.max_tasks = 0;
    MUST_OK(asx_region_set_limits(g_root, &limits));
    ASSERT(asx_actor_spawn(&h, g_root, &g_rec, &s, 2) == ASX_E_ADMISSION_LIMIT,
           "the region's task limit refuses the server");
    limits.max_tasks = ASX_REGION_UNLIMITED;
    MUST_OK(asx_region_set_limits(g_root, &limits));
    ASSERT(asx_actor_spawn(&h, g_root, &g_rec, &s, 2) == ASX_OK,
           "the refused spawn kept no actor slot or mailbox");
}

typedef struct {
    asx_cx cx;
    asx_actor_handle server;
    rec_state state;
    asx_actor_op op;
    asx_sleep_state sleep;
    uint32_t phase;
    uint32_t polls;
    asx_status spawn_status;
    asx_status call_status;
} refused_call_client;

static asx_lab g_refused_lab;

static asx_status refused_call_poll(void *user_data, asx_task_id self) {
    refused_call_client *c = (refused_call_client *)user_data;
    asx_status st;
    uint64_t reply = 0;

    c->polls++;
    if (c->phase == 0u) {
        st = asx_sleep_poll(&c->sleep, self);
        if (st != ASX_OK) return st;
        c->phase = 1u;
    }
    if (c->phase == 1u) {
        c->spawn_status = asx_actor_spawn(&c->server, c->cx.region_id, &g_rec, &c->state, 1u);
        if (c->spawn_status != ASX_OK) return c->spawn_status;
        c->phase = 2u;
    }
    if (c->phase == 2u) {
        st = asx_actor_call(c->server, &c->cx, 49u, &c->op, &reply);
        if (st == ASX_E_PENDING) return st;
        c->call_status = st;
        st = asx_sleep_init(&c->sleep, 150u);
        if (st != ASX_OK) return st;
        c->phase = 3u;
    }
    return asx_sleep_poll(&c->sleep, self);
}

/* Real minimized Rust witness gen-1238-119-min: a normal body return
 * closes admission without cancelling its caller. Dropping the refused
 * server must wake the reply before that caller resumes, so the reply
 * cannot leave an in-poll wake queued behind its following sleep. */
static void test_refused_server_reply_does_not_repoll_following_sleep(void) {
    refused_call_client c;
    asx_region_id region;
    asx_task_id task = ASX_INVALID_ID;
    asx_dispatch_record dispatches[8];
    asx_budget budget;
    asx_outcome body = asx_outcome_make(ASX_OUTCOME_OK);
    asx_outcome outcome;
    asx_lab_config config;
    uint32_t i;

    setup();
    asx_lab_config_init(&config);
    config.seed = 502117u;
    ASSERT(asx_lab_init(&g_refused_lab, &config) == ASX_OK, "real virtual-clock runtime");
    ASSERT(asx_region_open(&g_refused_lab.rt, &g_root) == ASX_OK, "root in the initialized lab");
    region = child_region();
    /* asx_lab_init seeded the dispatch with config.seed, the real witness
     * dispatch seed (bd-9kll.9.5); this test used to switch it on here. */
    memset(&c, 0, sizeof(c));
    c.spawn_status = ASX_E_PENDING;
    c.call_status = ASX_E_PENDING;
    ASSERT(asx_sleep_init(&c.sleep, 150u) == ASX_OK, "first genuine sleep");
    ASSERT(asx_task_spawn(region, refused_call_poll, &c, &task) == ASX_OK, "live caller");
    ASSERT(asx_cx_init(&c.cx, region, task, ASX_CAP_NONE) == ASX_OK, "caller's context");
    memset(dispatches, 0, sizeof(dispatches));
    asx_scheduler_record_dispatches(dispatches, 8u);
    budget = asx_budget_from_polls(100u);
    ASSERT(asx_scheduler_run_until_idle(g_root, &budget) == ASX_E_PENDING,
           "caller sleeps at time zero");
    ASSERT(c.polls == 1u, "exactly the initial sleep poll");
    asx_runtime_virtual_advance(&g_refused_lab.rt, 250u);
    ASSERT(asx_lab_advance_to_next_timer(&g_refused_lab, NULL) == ASX_OK,
           "the actual first timer wakes the caller at the driver time");
    ASSERT(asx_region_close_with_outcome(region, &body, NULL) == ASX_OK,
           "normal body return closes without cancellation");
    budget = asx_budget_from_polls(100u);
    ASSERT(asx_scheduler_run_until_idle(g_root, &budget) == ASX_E_PENDING,
           "caller waits for its following sleep");
    ASSERT(c.spawn_status == ASX_OK && c.call_status == ASX_E_INVALID_STATE,
           "refused server's queued reply was genuinely aborted");
    ASSERT(c.polls == 3u && asx_scheduler_dispatches_recorded() == 3u,
           "reply cleanup leaves no extra caller poll at time 250");
    ASSERT(asx_actor_get_state(c.server) == ASX_ACTOR_STOPPED &&
               asx_actor_mailbox_count(c.server) == 0u,
           "refusal dropped the real server cell and its queued envelope");
    ASSERT(c.state.init_called == 0 && c.state.calls == 0u && c.state.term_called == 0,
           "a refused server never runs user callbacks");
    ASSERT(asx_actor_join(c.server, &c.cx) == ASX_E_CANCELLED &&
               asx_actor_join(c.server, &c.cx) == ASX_E_CANCELLED,
           "repeated lookup and join preserve the refused outcome");
    budget = asx_budget_from_polls(100u);
    ASSERT(asx_scheduler_run(g_root, &budget) == ASX_OK, "the actual timer completes the caller");
    ASSERT(c.polls == 4u && asx_scheduler_dispatches_recorded() == 4u,
           "only four dispatches, as captured from Rust");
    ASSERT(dispatches[0].at == 0u && dispatches[1].at == 250u && dispatches[2].at == 250u &&
               dispatches[3].at == 400u,
           "captured dispatch times 0,250,250,400");
    for (i = 0; i < 4u; i++) {
        ASSERT(asx_handle_type_tag(dispatches[i].task) == ASX_TYPE_TASK &&
                   asx_handle_index(dispatches[i].task) == asx_handle_index(task) &&
                   dispatches[i].lane == ASX_DISPATCH_LANE_READY &&
                   dispatches[i].step == (uint64_t)(i + 1u),
               "every numbered ready dispatch belongs to the caller's live generation");
    }
    ASSERT(asx_task_get_outcome(task, &outcome) == ASX_OK && outcome.severity == ASX_OUTCOME_OK,
           "body close did not cancel the caller");
    budget = asx_budget_from_polls(100u);
    ASSERT(asx_region_wait_closed(region, &budget) == ASX_OK &&
               asx_obligation_leak_count(&g_refused_lab.rt) == 0u,
           "real reply settlement permits a leak-free close");
    asx_lab_shutdown(&g_refused_lab);
}

typedef struct {
    asx_region_id region;
    asx_actor_handle server;
    rec_state state;
    uint32_t polls;
    asx_status spawn_status;
} refused_spawn_client;

static asx_status refused_spawn_poll(void *user_data, asx_task_id self) {
    refused_spawn_client *c = (refused_spawn_client *)user_data;
    (void)self;
    c->polls++;
    if (c->polls == 1u) return ASX_E_PENDING;
    c->spawn_status = asx_actor_spawn(&c->server, c->region, &g_rec, &c->state, 1u);
    return c->spawn_status;
}

/* A completed caller leaves a real refused admission for the next lab
 * step. There is no live task after the host consumes its outcome, but
 * that step still owns the server's captured cell and its cleanup. */
static void test_reseed_refuses_pending_actor_admission_then_cleanup_completes(void) {
    refused_spawn_client c;
    asx_task_id task = ASX_INVALID_ID;
    asx_budget budget;
    asx_outcome body = asx_outcome_make(ASX_OUTCOME_OK);
    asx_outcome outcome;
    asx_lab_config config;

    setup();
    asx_lab_config_init(&config);
    config.seed = 42u;
    ASSERT(asx_lab_init(&g_refused_lab, &config) == ASX_OK, "real lab runtime");
    ASSERT(asx_region_open(&g_refused_lab.rt, &g_root) == ASX_OK, "root after lab initialization");
    /* asx_lab_init already admitted the dispatch seed (bd-9kll.9.5); the
     * refused reseed below still has to find a captured cell pending. */
    memset(&c, 0, sizeof(c));
    c.region = child_region();
    c.spawn_status = ASX_E_PENDING;
    ASSERT(asx_task_spawn(c.region, refused_spawn_poll, &c, &task) == ASX_OK, "real caller");
    budget = asx_budget_from_polls(1u);
    ASSERT(asx_scheduler_run_until_idle(g_root, &budget) == ASX_E_POLL_BUDGET_EXHAUSTED &&
               c.polls == 1u,
           "one actual caller poll before body close");
    ASSERT(asx_region_close_with_outcome(c.region, &body, NULL) == ASX_OK,
           "normal body closes admission without cancelling caller");
    budget = asx_budget_from_polls(1u);
    ASSERT(asx_scheduler_run_until_idle(g_root, &budget) == ASX_E_POLL_BUDGET_EXHAUSTED &&
               c.polls == 2u && c.spawn_status == ASX_OK,
           "completed caller genuinely creates a refused server");
    ASSERT(asx_task_join(task, &outcome) == ASX_OK && outcome.severity == ASX_OUTCOME_OK,
           "host consumes the last live task");
    ASSERT(asx_actor_get_state(c.server) == ASX_ACTOR_CREATED &&
               asx_actor_join(c.server, NULL) == ASX_E_PENDING,
           "server cleanup still awaits real admission delivery");
    ASSERT(asx_scheduler_use_lab_dispatch(43u) == ASX_E_INVALID_STATE,
           "reseed cannot erase a pending captured actor cell");
    ASSERT(asx_actor_get_state(c.server) == ASX_ACTOR_CREATED &&
               asx_actor_join(c.server, NULL) == ASX_E_PENDING,
           "refused reseed preserves the queued lifecycle");
    budget = asx_budget_from_polls(100u);
    ASSERT(asx_scheduler_run_until_idle(g_root, &budget) == ASX_OK,
           "ordinary next lab step delivers the refusal");
    ASSERT(asx_actor_get_state(c.server) == ASX_ACTOR_STOPPED &&
               asx_actor_join(c.server, NULL) == ASX_E_CANCELLED,
           "actual admission cleanup resolves the join");
    ASSERT(c.state.init_called == 0 && c.state.calls == 0u && c.state.term_called == 0,
           "refused server runs no user callbacks");
    ASSERT(asx_scheduler_use_lab_dispatch(43u) == ASX_OK,
           "reseed succeeds after all pending admissions settle");
    asx_lab_shutdown(&g_refused_lab);
}

/* ------------------------------------------------------------------ */
/* Init and the message loop                                           */
/* ------------------------------------------------------------------ */

static void test_init_runs_once_on_first_poll(void) {
    rec_state s;
    asx_actor_handle h;
    setup();
    h = spawn_rec(g_root, &s, 4);
    run(g_root);
    ASSERT(s.init_called == 1, "init ran on the first poll");
    ASSERT(asx_actor_get_state(h) == ASX_ACTOR_RUNNING, "Running while it waits");
    MUST_OK(asx_actor_try_cast(h, 1));
    run(g_root);
    ASSERT(s.init_called == 1, "init runs once");
    ASSERT(s.casts == 1u, "the cast woke the waiting server");
}

static void test_try_cast_delivers_in_order(void) {
    rec_state s;
    asx_actor_handle h;
    setup();
    h = spawn_rec(g_root, &s, 4);
    MUST_OK(asx_actor_try_cast(h, 10));
    MUST_OK(asx_actor_try_cast(h, 20));
    MUST_OK(asx_actor_try_cast(h, 30));
    ASSERT(asx_actor_mailbox_count(h) == 3u, "three queued");
    run(g_root);
    ASSERT(s.casts == 3u, "all three handled");
    ASSERT(s.log[0] == 10u && s.log[1] == 20u && s.log[2] == 30u, "in arrival order");
    ASSERT(asx_actor_mailbox_count(h) == 0u, "mailbox empty again");
}

static void test_try_cast_reports_a_full_mailbox(void) {
    rec_state s;
    asx_actor_handle h;
    setup();
    h = spawn_rec(g_root, &s, 2);
    MUST_OK(asx_actor_try_cast(h, 1));
    MUST_OK(asx_actor_try_cast(h, 2));
    ASSERT(asx_actor_try_cast(h, 3) == ASX_E_CHANNEL_FULL, "capacity 2 holds two");
    run(g_root);
    ASSERT(s.casts == 2u, "the queued two were handled");
    ASSERT(asx_actor_try_cast(h, 4) == ASX_OK, "room again");
}

static void test_ready_batch_yields_after_eight(void) {
    rec_state s;
    asx_actor_handle h;
    uint32_t i;
    setup();
    h = spawn_rec(g_root, &s, 16);
    for (i = 1; i <= 10u; i++) MUST_OK(asx_actor_try_cast(h, i));
    run_one_poll(g_root);
    ASSERT(s.casts == 8u, "one poll serves a batch of eight, then yields");
    ASSERT(asx_actor_mailbox_count(h) == 2u, "two left for the next poll");
    run(g_root);
    ASSERT(s.casts == 10u && s.sum == 55u, "the rest after the yield");
}

/* ------------------------------------------------------------------ */
/* Calls and casts from tasks                                          */
/* ------------------------------------------------------------------ */

static void test_call_from_task_gets_reply(void) {
    rec_state s;
    asx_actor_handle h;
    client c;
    asx_region_id cr;
    setup();
    cr = child_region();
    h = spawn_rec(g_root, &s, 4);
    MUST_OK(asx_actor_try_cast(h, 5));
    memset(&c, 0, sizeof(c));
    client_add(&c, CL_CALL, 37);
    client_start(&c, h, cr);
    run(g_root);
    ASSERT(c.steps[0].status == ASX_OK, "the call returned");
    ASSERT(c.steps[0].reply == 42u, "reply = casts so far (5) + request (37)");
    ASSERT(s.calls == 1u, "handled once");
}

static void test_call_from_root_region_is_rejected(void) {
    rec_state s;
    asx_actor_handle h;
    client c;
    setup();
    h = spawn_rec(g_root, &s, 4);
    memset(&c, 0, sizeof(c));
    client_add(&c, CL_CALL, 1);
    client_start(&c, h, g_root);
    run(g_root);
    ASSERT(c.steps[0].status == ASX_E_CANCELLED, "Rust's [ASUP-E103] rejection");
    ASSERT(s.calls == 0u, "nothing reached the server");
}

static void test_cast_from_task_waits_for_capacity(void) {
    rec_state s;
    asx_actor_handle h;
    client c;
    asx_region_id cr;
    setup();
    cr = child_region();
    h = spawn_rec(g_root, &s, 1);
    memset(&c, 0, sizeof(c));
    client_add(&c, CL_CAST, 1);
    client_add(&c, CL_CAST, 2);
    client_add(&c, CL_CAST, 4);
    client_add(&c, CL_CALL, 0);
    client_start(&c, h, cr);
    run(g_root);
    ASSERT(c.steps[0].status == ASX_OK && c.steps[1].status == ASX_OK &&
               c.steps[2].status == ASX_OK,
           "each cast waited for room and was sent");
    ASSERT(s.log[0] == 1u && s.log[1] == 2u && s.log[2] == 4u, "in order");
    ASSERT(c.steps[3].status == ASX_OK && c.steps[3].reply == 7u, "the call sees all three");
}

/* A mailbox at the build's largest capacity (64 by default, 16 in R1): the
 * log holds 80 messages. */
static void test_full_mailbox_at_the_largest_capacity_parks_the_next_cast(void) {
    enum { CAP = ASX_ACTOR_MAILBOX_CAPACITY };
    rec_state s;
    asx_actor_handle h;
    client c;
    asx_region_id cr;
    uint32_t i;
    int in_order = 1;
    setup();
    cr = child_region();
    h = spawn_rec(g_root, &s, CAP);
    for (i = 0; i < (uint32_t)CAP; i++) MUST_OK(asx_actor_try_cast(h, i));
    ASSERT(asx_actor_try_cast(h, 999) == ASX_E_CHANNEL_FULL,
           "the try_cast past the capacity is refused");
    memset(&c, 0, sizeof(c));
    client_add(&c, CL_CAST, CAP);
    client_start(&c, h, cr);
    run(cr); /* the client's cast waits: the server has not run */
    ASSERT(c.steps[0].status == ASX_E_PENDING, "the cast past the capacity parks");
    run(g_root);
    ASSERT(c.steps[0].status == ASX_OK, "a receive woke it and it was sent");
    ASSERT(s.casts == (uint32_t)CAP + 1u, "all handled");
    for (i = 0; i < (uint32_t)CAP + 1u; i++) in_order = in_order && s.log[i] == i;
    ASSERT(in_order, "in FIFO order, the parked cast last");
}

/* ------------------------------------------------------------------ */
/* Stop and join                                                       */
/* ------------------------------------------------------------------ */

static void test_stop_runs_terminate(void) {
    rec_state s;
    asx_actor_handle h;
    setup();
    h = spawn_rec(g_root, &s, 4);
    run(g_root);
    MUST_OK(asx_actor_stop(h));
    ASSERT(asx_actor_get_state(h) == ASX_ACTOR_STOPPING, "Stopping once asked");
    run(g_root);
    ASSERT(s.term_called == 1 && s.term_reason == ASX_OK, "terminate ran with ASX_OK");
    ASSERT(!asx_actor_is_alive(h) && asx_actor_get_state(h) == ASX_ACTOR_STOPPED, "Stopped");
    ASSERT(asx_actor_exit_reason(h) == ASX_OK, "a stop is a normal exit");
    ASSERT(task_outcome(h) == ASX_OUTCOME_OK, "its task completed OK");
    MUST_OK(asx_actor_stop(h));
    ASSERT(asx_actor_get_state(h) == ASX_ACTOR_STOPPED, "a later stop does not revive it");
}

static void test_stop_before_first_poll_skips_init(void) {
    rec_state s;
    asx_actor_handle h;
    setup();
    h = spawn_rec(g_root, &s, 4);
    MUST_OK(asx_actor_try_cast(h, 2));
    MUST_OK(asx_actor_try_cast(h, 3));
    MUST_OK(asx_actor_stop(h));
    run(g_root);
    ASSERT(s.init_called == 0, "a stop before start skips init");
    ASSERT(s.casts == 2u && s.sum == 5u, "the queued casts are still served");
    ASSERT(s.term_called == 1 && s.term_reason == ASX_OK, "then it terminates");
}

static void test_stop_succeeds_on_a_full_mailbox(void) {
    rec_state s;
    asx_actor_handle h;
    setup();
    h = spawn_rec(g_root, &s, 2);
    run(g_root);
    MUST_OK(asx_actor_try_cast(h, 1));
    MUST_OK(asx_actor_try_cast(h, 2));
    ASSERT(asx_actor_try_cast(h, 3) == ASX_E_CHANNEL_FULL, "full");
    ASSERT(asx_actor_stop(h) == ASX_OK, "a stop is a state change, never a queued message");
    ASSERT(asx_actor_try_cast(h, 4) == ASX_E_DISCONNECTED, "sends after the stop fail");
    run(g_root);
    ASSERT(s.casts == 2u && s.sum == 3u, "the queued messages are still served");
    ASSERT(s.term_called == 1 && !asx_actor_is_alive(h), "then it stops");
}

static void test_messages_after_stop_are_refused(void) {
    rec_state s;
    asx_actor_handle h;
    client c;
    asx_region_id cr;
    setup();
    cr = child_region();
    h = spawn_rec(g_root, &s, 4);
    MUST_OK(asx_actor_stop(h));
    ASSERT(asx_actor_try_cast(h, 1) == ASX_E_DISCONNECTED, "try_cast to a stopping server");
    memset(&c, 0, sizeof(c));
    client_add(&c, CL_CAST, 1);
    client_add(&c, CL_CALL, 1);
    client_start(&c, h, cr);
    run(g_root);
    ASSERT(c.steps[0].status == ASX_E_DISCONNECTED, "cast_rejected_stopped");
    ASSERT(c.steps[1].status == ASX_E_DISCONNECTED, "call_rejected_stopped");
    ASSERT(s.casts == 0u && s.calls == 0u, "nothing reached the server");
}

static void test_join_waits_for_the_server(void) {
    rec_state s;
    asx_actor_handle h;
    client c;
    asx_region_id cr;
    setup();
    cr = child_region();
    h = spawn_rec(g_root, &s, 4);
    memset(&c, 0, sizeof(c));
    client_add(&c, CL_CAST, 5);
    client_add(&c, CL_STOP_JOIN, 0);
    client_start(&c, h, cr);
    run(g_root);
    ASSERT(c.steps[1].status == ASX_OK, "the join returned once the server finished");
    ASSERT(s.casts == 1u && s.term_called == 1, "it served the cast and terminated first");
    ASSERT(!asx_actor_is_alive(h), "finished");
}

/* ------------------------------------------------------------------ */
/* Cancellation                                                        */
/* ------------------------------------------------------------------ */

static void cancel(asx_region_id region) {
    asx_cancel_reason r = asx_cancel_reason_default(test_runtime(), ASX_CANCEL_USER, NULL);
    MUST_OK(asx_region_cancel(region, &r, NULL));
}

static void test_region_cancel_skips_queued_casts(void) {
    rec_state s;
    asx_actor_handle h;
    asx_region_id sr;
    setup();
    sr = child_region();
    h = spawn_rec(sr, &s, 4);
    MUST_OK(asx_actor_try_cast(h, 1));
    MUST_OK(asx_actor_try_cast(h, 2));
    cancel(sr);
    run(g_root);
    ASSERT(s.init_called == 0, "cancelled before its first poll: init skipped");
    ASSERT(s.casts == 0u, "a cancelled server drains its casts without handling them");
    ASSERT(s.term_called == 1 && s.term_reason == ASX_E_CANCELLED, "terminate still runs");
    ASSERT(asx_actor_exit_reason(h) == ASX_E_CANCELLED, "exit reason CANCELLED");
}

static void test_cancelled_server_drops_queued_call(void) {
    rec_state s;
    asx_actor_handle h;
    client c;
    asx_region_id sr;
    asx_region_id cr;
    setup();
    sr = child_region();
    cr = child_region();
    h = spawn_rec(sr, &s, 4);
    memset(&c, 0, sizeof(c));
    client_add(&c, CL_CALL, 1);
    client_start(&c, h, cr);
    run(cr); /* the call is enqueued; the server has not run */
    ASSERT(c.steps[0].status == ASX_E_PENDING, "waiting for the reply");
    cancel(sr);
    run(g_root);
    ASSERT(s.calls == 0u, "the call was drained, not handled");
    ASSERT(c.steps[0].status == ASX_E_INVALID_STATE, "the caller sees no reply (NoReply)");
    ASSERT(s.term_called == 1 && s.term_reason == ASX_E_CANCELLED, "terminated");
}

static void test_cancel_reaches_a_waiting_server(void) {
    rec_state s;
    asx_actor_handle h;
    asx_region_id sr;
    setup();
    sr = child_region();
    h = spawn_rec(sr, &s, 4);
    run(g_root);
    ASSERT(s.init_called == 1 && asx_actor_is_alive(h), "running, waiting for messages");
    cancel(sr);
    run(g_root);
    ASSERT(s.term_called == 1 && s.term_reason == ASX_E_CANCELLED,
           "the receive saw the cancel and the server terminated");
    ASSERT(task_outcome(h) == ASX_OUTCOME_CANCELLED,
           "a task spawned outside a poll is cancellation-dominant");
}

/* ------------------------------------------------------------------ */
/* Failing callbacks (Rust panics)                                     */
/* ------------------------------------------------------------------ */

static void test_failing_cast_panics_the_server(void) {
    rec_state s;
    asx_actor_handle h;
    client c;
    asx_region_id sr;
    asx_region_id cr;
    setup();
    sr = child_region();
    cr = child_region();
    h = spawn_rec(sr, &s, 4);
    s.fail_cast_at = 1;
    MUST_OK(asx_actor_try_cast(h, 1));
    memset(&c, 0, sizeof(c));
    client_add(&c, CL_CALL, 1);
    client_start(&c, h, cr);
    run(cr); /* the call queues behind the failing cast */
    run(g_root);
    ASSERT(task_outcome(h) == ASX_OUTCOME_PANICKED, "its task completed PANICKED");
    ASSERT(s.term_called == 0, "no terminate after a panic");
    ASSERT(asx_actor_exit_reason(h) == ASX_E_INVALID_STATE, "exit reason: the callback's");
    ASSERT(!asx_actor_is_alive(h), "stopped");
    ASSERT(s.calls == 0u && c.steps[0].status == ASX_E_INVALID_STATE,
           "the queued call's reply was aborted: no reply");
}

static void test_call_without_handler_panics_the_server(void) {
    rec_state s;
    asx_actor_handle h;
    asx_actor_behavior no_call = g_rec;
    client c;
    asx_region_id cr;
    setup();
    cr = child_region();
    no_call.handle_call = NULL;
    memset(&s, 0, sizeof(s));
    MUST_OK(asx_actor_spawn(&h, g_root, &no_call, &s, 4));
    memset(&c, 0, sizeof(c));
    client_add(&c, CL_CALL, 1);
    client_start(&c, h, cr);
    run(g_root);
    ASSERT(c.steps[0].status == ASX_E_INVALID_STATE, "the dropped reply: no reply");
    ASSERT(task_outcome(h) == ASX_OUTCOME_PANICKED, "Rust's reply drop bomb panics it");
}

static void test_failing_init_panics_the_server(void) {
    rec_state s;
    asx_actor_handle h;
    setup();
    h = spawn_rec(g_root, &s, 4);
    s.fail_init = 1;
    run(g_root);
    ASSERT(s.init_called == 1, "init ran");
    ASSERT(task_outcome(h) == ASX_OUTCOME_PANICKED, "PANICKED");
    ASSERT(s.term_called == 0, "no terminate");
}

/* ------------------------------------------------------------------ */
/* Handles                                                             */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* Names (cx/registry.rs, gen_server.rs spawn_named_gen_server)        */
/* ------------------------------------------------------------------ */

/* A task id that no server or client uses: registry tests need only a
 * holder identity, as Rust's tests use TaskId::new_for_test. */
static asx_task_id fake_task(uint32_t n) { return (asx_task_id)(0x7000u + n); }

static void test_register_and_whereis(void) {
    asx_name_registry reg;
    asx_name_lease lease;
    asx_region_id r;
    asx_task_id holder = ASX_INVALID_ID;
    setup();
    r = child_region();
    ASSERT(asx_name_registry_init(&reg) == ASX_OK, "init");
    ASSERT(asx_name_whereis(&reg, "svc", &holder) == ASX_E_NOT_FOUND, "nothing registered");
    ASSERT(asx_name_register(&reg, "svc", fake_task(1), r, 5u, &lease, NULL) == ASX_OK,
           "a free name registers");
    ASSERT(asx_name_lease_is_active(&lease), "its lease is active");
    ASSERT(strcmp(lease.name, "svc") == 0 && lease.holder == fake_task(1) && lease.region == r &&
               lease.acquired_at == 5u,
           "and records the holder, region and time");
    ASSERT(asx_name_whereis(&reg, "svc", &holder) == ASX_OK && holder == fake_task(1),
           "whereis finds the holder");
    ASSERT(asx_name_registry_count(&reg) == 1u, "one entry");
}

static void test_taken_name_is_refused_and_changes_nothing(void) {
    asx_name_registry reg;
    asx_name_lease first;
    asx_name_lease second;
    unsigned char before[sizeof(second)];
    asx_region_id r;
    asx_task_id current = ASX_INVALID_ID;
    asx_task_id holder = ASX_INVALID_ID;
    setup();
    r = child_region();
    MUST_OK(asx_name_registry_init(&reg));
    ASSERT(asx_name_register(&reg, "svc", fake_task(1), r, 0u, &first, NULL) == ASX_OK, "first");
    /* A refused registration writes no lease: the output keeps what the
     * caller had in it, here a known pattern. (Reading an uninitialised
     * lease for its `active` flag is what an earlier version did.) */
    memset(&second, 0xA5, sizeof(second));
    memcpy(before, &second, sizeof(second));
    ASSERT(asx_name_register(&reg, "svc", fake_task(2), r, 9u, &second, &current) ==
               ASX_E_NAME_CONFLICT,
           "a second registration of the name is refused (NameTaken)");
    ASSERT(current == fake_task(1), "with the current holder");
    ASSERT(memcmp(&second, before, sizeof(second)) == 0, "no lease was minted: output intact");
    ASSERT(asx_name_whereis(&reg, "svc", &holder) == ASX_OK && holder == fake_task(1),
           "the entry is the first holder's");
    ASSERT(asx_name_registry_count(&reg) == 1u, "and there is still one");
}

static void test_unregister_checks_the_caller_and_the_lease_identity(void) {
    asx_name_registry reg;
    asx_name_lease lease;
    asx_name_lease forged;
    asx_region_id r;
    asx_task_id holder = ASX_INVALID_ID;
    setup();
    r = child_region();
    MUST_OK(asx_name_registry_init(&reg));
    MUST_OK(asx_name_register(&reg, "svc", fake_task(1), r, 3u, &lease, NULL));

    ASSERT(asx_name_unregister(&reg, "nope", fake_task(1)) == ASX_E_NOT_FOUND, "unknown name");
    ASSERT(asx_name_unregister(&reg, "svc", fake_task(2)) == ASX_E_PERMISSION_DENIED,
           "only the holder unregisters");
    forged = lease;
    forged.acquired_at = 4u;
    ASSERT(asx_name_unregister_owned(&reg, &forged, 0u) == ASX_E_PERMISSION_DENIED,
           "a lease with another identity frees nothing");
    ASSERT(asx_name_whereis(&reg, "svc", &holder) == ASX_OK, "the entry survived both");

    ASSERT(asx_name_unregister_owned(&reg, &lease, 0u) == ASX_OK, "the lease's owner frees it");
    ASSERT(asx_name_whereis(&reg, "svc", &holder) == ASX_E_NOT_FOUND, "the name is free");
    ASSERT(asx_name_unregister_owned(&reg, &lease, 0u) == ASX_E_NOT_FOUND, "once");
    ASSERT(asx_name_unregister(&reg, "svc", fake_task(1)) == ASX_E_NOT_FOUND, "and by name too");
}

static void test_a_lease_resolves_once_and_leaves_the_registry_alone(void) {
    asx_name_registry reg;
    asx_name_lease lease;
    asx_region_id r;
    asx_task_id holder = ASX_INVALID_ID;
    setup();
    r = child_region();
    MUST_OK(asx_name_registry_init(&reg));
    MUST_OK(asx_name_register(&reg, "svc", fake_task(1), r, 0u, &lease, NULL));
    ASSERT(asx_name_lease_release(&lease) == ASX_OK, "release commits");
    ASSERT(!asx_name_lease_is_active(&lease), "and resolves");
    ASSERT(asx_name_lease_release(&lease) == ASX_E_OBLIGATION_ALREADY_RESOLVED, "once");
    ASSERT(asx_name_lease_abort(&lease) == ASX_E_OBLIGATION_ALREADY_RESOLVED, "abort too");
    ASSERT(asx_name_whereis(&reg, "svc", &holder) == ASX_OK,
           "resolving the lease does not free the name (registry.rs:192)");
}

static void test_root_region_holder_and_full_registry_are_refused(void) {
    asx_name_registry reg;
    asx_name_lease lease;
    asx_region_id r;
    char name[8];
    uint32_t i;
    setup();
    r = child_region();
    MUST_OK(asx_name_registry_init(&reg));
    ASSERT(asx_name_register(&reg, "svc", fake_task(1), g_root, 0u, &lease, NULL) ==
               ASX_E_INVALID_ARGUMENT,
           "a root-region holder cannot mint a lease ([ASUP-E103])");
    ASSERT(asx_name_registry_count(&reg) == 0u, "and the registry is unchanged");

    for (i = 0; i < ASX_NAME_REGISTRY_CAPACITY; i++) {
        (void)snprintf(name, sizeof(name), "n%u", (unsigned)i);
        ASSERT(asx_name_register(&reg, name, fake_task(i), r, 0u, &lease, NULL) == ASX_OK,
               "names up to the capacity register");
    }
    ASSERT(asx_name_register(&reg, "extra", fake_task(99), r, 0u, &lease, NULL) ==
               ASX_E_RESOURCE_EXHAUSTED,
           "the next is refused for want of room");
    ASSERT(asx_name_unregister(&reg, "n0", fake_task(0)) == ASX_OK, "freeing one");
    ASSERT(asx_name_register(&reg, "extra", fake_task(99), r, 0u, &lease, NULL) == ASX_OK,
           "makes room");
}

static void test_name_arguments_are_checked(void) {
    asx_name_registry reg;
    asx_name_lease lease;
    asx_region_id r;
    char long_name[ASX_NAME_MAX_LEN + 2u];
    setup();
    r = child_region();
    MUST_OK(asx_name_registry_init(&reg));
    memset(long_name, 'x', sizeof(long_name));
    long_name[sizeof(long_name) - 1u] = '\0';
    ASSERT(asx_name_register(&reg, long_name, fake_task(1), r, 0u, &lease, NULL) ==
               ASX_E_INVALID_ARGUMENT,
           "a name over the maximum length");
    long_name[ASX_NAME_MAX_LEN] = '\0';
    ASSERT(asx_name_register(&reg, long_name, fake_task(1), r, 0u, &lease, NULL) == ASX_OK,
           "a name of exactly the maximum length");
    ASSERT(asx_name_register(NULL, "a", fake_task(1), r, 0u, &lease, NULL) ==
               ASX_E_INVALID_ARGUMENT,
           "NULL registry");
    ASSERT(asx_name_register(&reg, NULL, fake_task(1), r, 0u, &lease, NULL) ==
               ASX_E_INVALID_ARGUMENT,
           "NULL name");
    ASSERT(asx_name_registry_init(NULL) == ASX_E_INVALID_ARGUMENT, "NULL init");
}

static void test_cleanup_drops_a_regions_and_a_tasks_names(void) {
    asx_name_registry reg;
    asx_name_lease lease;
    asx_region_id a;
    asx_region_id b;
    asx_task_id holder = ASX_INVALID_ID;
    setup();
    a = child_region();
    b = child_region();
    MUST_OK(asx_name_registry_init(&reg));
    MUST_OK(asx_name_register(&reg, "a1", fake_task(1), a, 0u, &lease, NULL));
    MUST_OK(asx_name_register(&reg, "a2", fake_task(2), a, 0u, &lease, NULL));
    MUST_OK(asx_name_register(&reg, "b1", fake_task(3), b, 0u, &lease, NULL));
    MUST_OK(asx_name_register(&reg, "b2", fake_task(3), b, 0u, &lease, NULL));
    ASSERT(asx_name_cleanup_region(&reg, a) == 2u, "region a held two names");
    ASSERT(asx_name_whereis(&reg, "a1", &holder) == ASX_E_NOT_FOUND, "gone");
    ASSERT(asx_name_whereis(&reg, "b1", &holder) == ASX_OK, "region b's stay");
    ASSERT(asx_name_cleanup_task(&reg, fake_task(3)) == 2u, "task 3 held two names");
    ASSERT(asx_name_registry_count(&reg) == 0u, "the registry is empty");
    ASSERT(asx_name_cleanup_task(&reg, fake_task(3)) == 0u, "nothing left to drop");
}

/* register_with_policy (registry.rs:1047): Replace displaces the holder and
 * reports it; the displaced lease no longer names the entry. */
static void test_replace_displaces_the_holder(void) {
    asx_name_registry reg;
    asx_name_lease old_lease;
    asx_name_lease new_lease;
    asx_name_registration got;
    asx_region_id r;
    asx_region_id other;
    asx_task_id holder = ASX_INVALID_ID;
    setup();
    r = child_region();
    other = child_region();
    MUST_OK(asx_name_registry_init(&reg));
    MUST_OK(asx_name_register(&reg, "svc", fake_task(1), r, 3u, &old_lease, NULL));
    ASSERT(asx_name_register_with_policy(&reg, "svc", fake_task(2), other, 8u,
                                         ASX_NAME_COLLISION_REPLACE, 0u, &new_lease, &got,
                                         NULL) == ASX_OK,
           "Replace takes a taken name");
    ASSERT(got.outcome == ASX_NAME_REPLACED && got.displaced_holder == fake_task(1) &&
               got.displaced_region == r,
           "and reports the displaced holder and its region");
    ASSERT(asx_name_lease_is_active(&new_lease) && new_lease.holder == fake_task(2) &&
               new_lease.region == other && new_lease.acquired_at == 8u,
           "the new lease is the replacer's");
    ASSERT(asx_name_whereis(&reg, "svc", &holder) == ASX_OK && holder == fake_task(2),
           "whereis names the replacer");
    ASSERT(asx_name_registry_count(&reg) == 1u, "still one entry");
    ASSERT(asx_name_unregister_owned(&reg, &old_lease, 9u) == ASX_E_PERMISSION_DENIED,
           "the displaced lease frees nothing");
    ASSERT(asx_name_owns_lease(&reg, &new_lease) && !asx_name_owns_lease(&reg, &old_lease),
           "owns_lease tells them apart");
    ASSERT(asx_name_unregister_owned(&reg, &new_lease, 9u) == ASX_OK, "the new one frees it");

    /* A free name is Registered under every policy. */
    ASSERT(asx_name_register_with_policy(&reg, "free", fake_task(3), r, 1u,
                                         ASX_NAME_COLLISION_REPLACE, 0u, &new_lease, &got,
                                         NULL) == ASX_OK &&
               got.outcome == ASX_NAME_REGISTERED,
           "Replace on a free name registers");
    ASSERT(asx_name_register_with_policy(&reg, "svc", fake_task(3), g_root, 1u,
                                         ASX_NAME_COLLISION_REPLACE, 0u, &new_lease, &got,
                                         NULL) == ASX_E_INVALID_ARGUMENT,
           "a root-region replacer cannot mint a lease");
    ASSERT(asx_name_register_with_policy(&reg, "free", fake_task(4), r, 1u,
                                         ASX_NAME_COLLISION_REPLACE, 0u, &new_lease, &got,
                                         NULL) == ASX_OK,
           "replacing again works");
    ASSERT(asx_name_register_with_policy(&reg, "free", fake_task(5), r, 1u, ASX_NAME_COLLISION_FAIL,
                                         0u, &new_lease, &got, &holder) == ASX_E_NAME_CONFLICT &&
               holder == fake_task(4),
           "Fail refuses with the holder");
}

/* Wait (registry.rs:1118, :1351, :1406): waiters are FIFO per name, and the
 * name goes to the first whose deadline is not before the freeing time, as a
 * lease acquired then, which its holder takes with take_granted_for. */
static void test_wait_grants_the_name_to_the_first_waiter(void) {
    asx_name_registry reg;
    asx_name_lease first;
    asx_name_lease granted;
    asx_name_registration got;
    asx_region_id r;
    asx_task_id holder = ASX_INVALID_ID;
    setup();
    r = child_region();
    memset(&granted, 0, sizeof(granted)); /* an enqueue writes no lease */
    MUST_OK(asx_name_registry_init(&reg));
    MUST_OK(asx_name_register(&reg, "svc", fake_task(1), r, 0u, &first, NULL));
    ASSERT(asx_name_register_with_policy(&reg, "svc", fake_task(2), r, 1u, ASX_NAME_COLLISION_WAIT,
                                         100u, &granted, &got, NULL) == ASX_OK &&
               got.outcome == ASX_NAME_ENQUEUED,
           "a first waiter");
    ASSERT(!asx_name_lease_is_active(&granted), "no lease is minted for it yet");
    ASSERT(asx_name_register_with_policy(&reg, "svc", fake_task(3), r, 2u, ASX_NAME_COLLISION_WAIT,
                                         100u, &granted, &got, NULL) == ASX_OK &&
               got.outcome == ASX_NAME_ENQUEUED,
           "a second");
    ASSERT(asx_name_waiter_count(&reg) == 2u, "two waiters");
    ASSERT(asx_name_whereis(&reg, "svc", &holder) == ASX_OK && holder == fake_task(1),
           "the name is still the holder's");

    ASSERT(asx_name_unregister_owned(&reg, &first, 10u) == ASX_OK, "the holder frees it");
    ASSERT(asx_name_whereis(&reg, "svc", &holder) == ASX_OK && holder == fake_task(2),
           "the first waiter holds it at once");
    ASSERT(asx_name_waiter_count(&reg) == 1u, "one waiter left");
    ASSERT(asx_name_take_granted_for(&reg, "svc", fake_task(3), r, &granted) == ASX_E_NOT_FOUND,
           "the second waiter has no grant");
    ASSERT(asx_name_take_granted_for(&reg, "other", fake_task(2), r, &granted) == ASX_E_NOT_FOUND,
           "and a name has its own");
    ASSERT(asx_name_take_granted_for(&reg, "svc", fake_task(2), r, &granted) == ASX_OK,
           "the first collects its grant");
    ASSERT(asx_name_lease_is_active(&granted) && granted.acquired_at == 10u &&
               granted.holder == fake_task(2),
           "acquired when the name was freed");
    ASSERT(asx_name_owns_lease(&reg, &granted), "and it owns the entry");
    ASSERT(asx_name_take_granted_for(&reg, "svc", fake_task(2), r, &granted) == ASX_E_NOT_FOUND,
           "a grant is collected once");

    ASSERT(asx_name_unregister_owned(&reg, &granted, 20u) == ASX_OK, "it frees the name in turn");
    ASSERT(asx_name_whereis(&reg, "svc", &holder) == ASX_OK && holder == fake_task(3),
           "which goes to the second");
    ASSERT(asx_name_waiter_count(&reg) == 0u, "no waiters");
}

static void test_wait_skips_the_expired_and_refuses_a_past_deadline(void) {
    asx_name_registry reg;
    asx_name_lease first;
    asx_name_lease granted;
    asx_name_registration got;
    asx_region_id r;
    asx_task_id holder = ASX_INVALID_ID;
    setup();
    r = child_region();
    MUST_OK(asx_name_registry_init(&reg));
    MUST_OK(asx_name_register(&reg, "svc", fake_task(1), r, 0u, &first, NULL));
    ASSERT(asx_name_register_with_policy(&reg, "svc", fake_task(2), r, 1u, ASX_NAME_COLLISION_WAIT,
                                         5u, &granted, &got, NULL) == ASX_OK,
           "a waiter that will expire");
    ASSERT(asx_name_register_with_policy(&reg, "svc", fake_task(3), r, 2u, ASX_NAME_COLLISION_WAIT,
                                         50u, &granted, &got, NULL) == ASX_OK,
           "and one that will not");
    ASSERT(asx_name_register_with_policy(&reg, "svc", fake_task(4), r, 10u, ASX_NAME_COLLISION_WAIT,
                                         9u, &granted, &got, NULL) == ASX_E_TIMED_OUT,
           "a deadline before now is WaitBudgetExceeded at once");
    ASSERT(asx_name_waiter_count(&reg) == 2u, "and enqueues nothing");
    ASSERT(asx_name_unregister_owned(&reg, &first, 10u) == ASX_OK, "freed at 10");
    ASSERT(asx_name_whereis(&reg, "svc", &holder) == ASX_OK && holder == fake_task(3),
           "the expired waiter is dropped, the next is granted");
    ASSERT(asx_name_waiter_count(&reg) == 0u, "no waiters");

    /* A waiter whose deadline is exactly now is still eligible (>=). */
    MUST_OK(asx_name_register(&reg, "edge", fake_task(1), r, 0u, &first, NULL));
    MUST_OK(asx_name_register_with_policy(&reg, "edge", fake_task(2), r, 1u,
                                          ASX_NAME_COLLISION_WAIT, 10u, &granted, &got, NULL));
    MUST_OK(asx_name_unregister_owned(&reg, &first, 10u));
    ASSERT(asx_name_whereis(&reg, "edge", &holder) == ASX_OK && holder == fake_task(2),
           "deadline == now is granted");
    ASSERT(asx_name_drain_expired_waiters(&reg, 1000u) == 0u, "nothing left to expire");
}

/* cancel_wait_for (:1433): removes the waiter, and a grant it never
 * collected is aborted and the name passed on. */
static void test_cancel_wait_passes_an_uncollected_grant_on(void) {
    asx_name_registry reg;
    asx_name_lease first;
    asx_name_lease granted;
    asx_name_registration got;
    asx_region_id r;
    asx_task_id holder = ASX_INVALID_ID;
    setup();
    r = child_region();
    MUST_OK(asx_name_registry_init(&reg));
    MUST_OK(asx_name_register(&reg, "svc", fake_task(1), r, 0u, &first, NULL));
    MUST_OK(asx_name_register_with_policy(&reg, "svc", fake_task(2), r, 1u, ASX_NAME_COLLISION_WAIT,
                                          100u, &granted, &got, NULL));
    MUST_OK(asx_name_register_with_policy(&reg, "svc", fake_task(3), r, 2u, ASX_NAME_COLLISION_WAIT,
                                          100u, &granted, &got, NULL));
    MUST_OK(asx_name_unregister_owned(&reg, &first, 10u));
    ASSERT(asx_name_whereis(&reg, "svc", &holder) == ASX_OK && holder == fake_task(2),
           "the first waiter was granted and never collected it");
    asx_name_cancel_wait_for(&reg, "svc", fake_task(2), r, 30u);
    ASSERT(asx_name_whereis(&reg, "svc", &holder) == ASX_OK && holder == fake_task(3),
           "its grant is aborted and the name goes to the next waiter");
    ASSERT(asx_name_take_granted_for(&reg, "svc", fake_task(2), r, &granted) == ASX_E_NOT_FOUND,
           "nothing of the first remains");
    ASSERT(asx_name_take_granted_for(&reg, "svc", fake_task(3), r, &granted) == ASX_OK &&
               granted.acquired_at == 30u,
           "the second holds a grant from the cancel's time");

    /* A waiter still queued is removed, others kept. */
    MUST_OK(asx_name_register_with_policy(&reg, "svc", fake_task(4), r, 31u,
                                          ASX_NAME_COLLISION_WAIT, 100u, &first, &got, NULL));
    MUST_OK(asx_name_register_with_policy(&reg, "svc", fake_task(5), r, 32u,
                                          ASX_NAME_COLLISION_WAIT, 100u, &first, &got, NULL));
    ASSERT(asx_name_waiter_count(&reg) == 2u, "two queued");
    asx_name_cancel_wait_for(&reg, "svc", fake_task(4), r, 33u);
    ASSERT(asx_name_waiter_count(&reg) == 1u, "one removed");
    asx_name_cancel_wait_for(&reg, "svc", fake_task(4), r, 33u);
    ASSERT(asx_name_waiter_count(&reg) == 1u, "cancelling again changes nothing");
}

/* cleanup_region_at / cleanup_task_at (:1520, :1593) grant the names they
 * free to waiters of other regions and tasks, and drop their own. */
static void test_cleanup_grants_freed_names_to_waiters(void) {
    asx_name_registry reg;
    asx_name_lease lease;
    asx_name_lease granted;
    asx_name_registration got;
    asx_region_id a;
    asx_region_id b;
    asx_task_id holder = ASX_INVALID_ID;
    setup();
    a = child_region();
    b = child_region();
    MUST_OK(asx_name_registry_init(&reg));
    MUST_OK(asx_name_register(&reg, "x", fake_task(1), a, 0u, &lease, NULL));
    MUST_OK(asx_name_register(&reg, "y", fake_task(2), a, 0u, &lease, NULL));
    MUST_OK(asx_name_register_with_policy(&reg, "x", fake_task(7), b, 1u, ASX_NAME_COLLISION_WAIT,
                                          100u, &granted, &got, NULL));
    MUST_OK(asx_name_register_with_policy(&reg, "y", fake_task(8), a, 1u, ASX_NAME_COLLISION_WAIT,
                                          100u, &granted, &got, NULL));
    ASSERT(asx_name_cleanup_region_at(&reg, a, 40u) == 2u, "region a held two names");
    ASSERT(asx_name_whereis(&reg, "x", &holder) == ASX_OK && holder == fake_task(7),
           "x goes to region b's waiter");
    ASSERT(asx_name_whereis(&reg, "y", &holder) == ASX_E_NOT_FOUND,
           "y's only waiter was in the cleaned region and is gone");
    ASSERT(asx_name_take_granted_for(&reg, "x", fake_task(7), b, &granted) == ASX_OK &&
               granted.acquired_at == 40u,
           "granted at the cleanup's time");

    /* By task, with the default time of Rust's unsuffixed form (1 s). */
    MUST_OK(asx_name_register_with_policy(&reg, "x", fake_task(9), b, 41u, ASX_NAME_COLLISION_WAIT,
                                          2000000000u, &lease, &got, NULL));
    ASSERT(asx_name_cleanup_task(&reg, fake_task(7)) == 1u, "task 7 held x");
    ASSERT(asx_name_whereis(&reg, "x", &holder) == ASX_OK && holder == fake_task(9),
           "its waiter is granted");
    ASSERT(asx_name_take_granted_for(&reg, "x", fake_task(9), b, &granted) == ASX_OK &&
               granted.acquired_at == 1000000000u,
           "at one second");
}

/* A waiter needs a non-root region and room: waiters and uncollected grants
 * together are bounded by the registry's capacity. */
static void test_wait_is_bounded_and_needs_a_non_root_region(void) {
    asx_name_registry reg;
    asx_name_lease lease;
    asx_name_registration got;
    asx_region_id r;
    uint32_t i;
    setup();
    r = child_region();
    MUST_OK(asx_name_registry_init(&reg));
    MUST_OK(asx_name_register(&reg, "svc", fake_task(1), r, 0u, &lease, NULL));
    ASSERT(asx_name_register_with_policy(&reg, "svc", fake_task(2), g_root, 1u,
                                         ASX_NAME_COLLISION_WAIT, 9u, &lease, &got,
                                         NULL) == ASX_E_INVALID_ARGUMENT,
           "a root-region waiter cannot be granted a lease ([ASUP-E103])");
    ASSERT(asx_name_waiter_count(&reg) == 0u, "and is not enqueued");
    for (i = 0; i < ASX_NAME_REGISTRY_CAPACITY; i++) {
        asx_name_lease l;
        MUST_OK(asx_name_register_with_policy(&reg, "svc", fake_task(10u + i), r, 1u,
                                              ASX_NAME_COLLISION_WAIT, 100u, &l, &got, NULL));
    }
    ASSERT(asx_name_register_with_policy(&reg, "svc", fake_task(99), r, 1u, ASX_NAME_COLLISION_WAIT,
                                         100u, &lease, &got, NULL) == ASX_E_RESOURCE_EXHAUSTED,
           "the next waiter is refused for want of room");
    ASSERT(asx_name_register_with_policy(&reg, "svc", fake_task(3), r, 1u, (asx_name_collision)9,
                                         0u, &lease, &got, NULL) == ASX_E_INVALID_ARGUMENT,
           "an unknown policy");
}

/* spawn_named_gen_server: the name belongs to the server's task. */
static void test_named_server_registers_its_task(void) {
    asx_name_registry reg;
    asx_named_actor named;
    rec_state s;
    asx_region_id r;
    asx_task_id tid = ASX_INVALID_ID;
    asx_task_id holder = ASX_INVALID_ID;
    setup();
    r = child_region();
    memset(&s, 0, sizeof(s));
    MUST_OK(asx_name_registry_init(&reg));
    ASSERT(asx_actor_spawn_named(&named, &reg, "counter", r, &g_rec, &s, 4u, 7u) == ASX_OK,
           "a named server spawns");
    ASSERT(asx_actor_task_id(named.actor, &tid) == ASX_OK, "it has a task");
    ASSERT(asx_name_whereis(&reg, "counter", &holder) == ASX_OK && holder == tid,
           "whereis names the server's task before it has run");
    ASSERT(named.lease.holder == tid && named.lease.region == r && named.lease.acquired_at == 7u,
           "the lease is the server's");
    run(r);
    MUST_OK(asx_actor_try_cast(named.actor, 4u));
    run(r);
    ASSERT(s.casts == 1u && s.sum == 4u, "the server serves its mailbox as any other");
}

/* How many more servers a region takes before an arena (actors, channels,
 * tasks) refuses one. */
static uint32_t spawnable_servers(asx_region_id region) {
    static rec_state sink;
    asx_actor_handle h;
    uint32_t n = 0u;
    memset(&sink, 0, sizeof(sink));
    while (n <= ASX_MAX_ACTORS && asx_actor_spawn(&h, region, &g_rec, &sink, 1u) == ASX_OK) n++;
    return n;
}

static void test_a_taken_name_spawns_no_server(void) {
    asx_name_registry reg;
    asx_named_actor first;
    asx_named_actor second;
    rec_state s1;
    rec_state s2;
    asx_region_id r;
    asx_task_id holder = ASX_INVALID_ID;
    asx_task_id first_task = ASX_INVALID_ID;
    uint32_t spawnable_without_conflict;
    uint32_t spawnable_after_conflict;
    memset(&s1, 0, sizeof(s1));
    memset(&s2, 0, sizeof(s2));

    /* The baseline: one named server, nothing else tried. */
    setup();
    r = child_region();
    MUST_OK(asx_name_registry_init(&reg));
    MUST_OK(asx_actor_spawn_named(&first, &reg, "svc", r, &g_rec, &s1, 2u, 0u));
    spawnable_without_conflict = spawnable_servers(r);

    /* The same, with a refused second spawn of the name in between. */
    setup();
    r = child_region();
    MUST_OK(asx_name_registry_init(&reg));
    ASSERT(asx_actor_spawn_named(&first, &reg, "svc", r, &g_rec, &s1, 2u, 0u) == ASX_OK, "first");
    MUST_OK(asx_actor_task_id(first.actor, &first_task));
    ASSERT(asx_actor_spawn_named(&second, &reg, "svc", r, &g_rec, &s2, 2u, 1u) ==
               ASX_E_NAME_CONFLICT,
           "the same name again is refused");
    ASSERT(asx_name_whereis(&reg, "svc", &holder) == ASX_OK && holder == first_task,
           "the first server keeps it");
    spawnable_after_conflict = spawnable_servers(r);
    ASSERT(spawnable_after_conflict == spawnable_without_conflict,
           "the refused spawn took no actor slot, channel or task");
    ASSERT(spawnable_without_conflict >= 1u, "and the arenas held something to compare");
}

static void test_release_name_waits_for_the_server_to_finish(void) {
    asx_name_registry reg;
    asx_named_actor named;
    rec_state s;
    asx_region_id r;
    asx_task_id holder = ASX_INVALID_ID;
    setup();
    r = child_region();
    memset(&s, 0, sizeof(s));
    MUST_OK(asx_name_registry_init(&reg));
    MUST_OK(asx_actor_spawn_named(&named, &reg, "svc", r, &g_rec, &s, 2u, 0u));
    run(r);
    ASSERT(asx_named_actor_release_name(&named, &reg, 1u) == ASX_E_TASKS_STILL_ACTIVE,
           "a running server keeps its name (StillRunning)");
    ASSERT(asx_name_lease_is_active(&named.lease), "and its lease stays active");
    ASSERT(asx_name_whereis(&reg, "svc", &holder) == ASX_OK, "still registered");

    MUST_OK(asx_actor_stop(named.actor));
    run(r);
    ASSERT(!asx_actor_is_alive(named.actor), "the server finished");
    ASSERT(asx_named_actor_release_name(&named, &reg, 2u) == ASX_OK, "now the name is released");
    ASSERT(!asx_name_lease_is_active(&named.lease), "the lease is committed");
    ASSERT(asx_name_whereis(&reg, "svc", &holder) == ASX_E_NOT_FOUND, "and the name is free");
    ASSERT(asx_named_actor_release_name(&named, &reg, 3u) == ASX_E_OBLIGATION_ALREADY_RESOLVED,
           "a second release finds the lease resolved");
}

static void test_abort_lease_frees_the_name_without_stopping_the_server(void) {
    asx_name_registry reg;
    asx_named_actor named;
    asx_named_actor again;
    rec_state s;
    rec_state s2;
    asx_region_id r;
    asx_task_id holder = ASX_INVALID_ID;
    setup();
    r = child_region();
    memset(&s, 0, sizeof(s));
    memset(&s2, 0, sizeof(s2));
    MUST_OK(asx_name_registry_init(&reg));
    MUST_OK(asx_actor_spawn_named(&named, &reg, "svc", r, &g_rec, &s, 2u, 0u));
    run(r);
    ASSERT(asx_named_actor_abort_lease(&named, &reg, 1u) == ASX_OK, "abort needs no stop");
    ASSERT(asx_name_whereis(&reg, "svc", &holder) == ASX_E_NOT_FOUND, "the name is free");
    ASSERT(asx_actor_is_alive(named.actor), "the server runs on");
    ASSERT(asx_named_actor_abort_lease(&named, &reg, 2u) == ASX_E_OBLIGATION_ALREADY_RESOLVED,
           "once");
    ASSERT(asx_actor_spawn_named(&again, &reg, "svc", r, &g_rec, &s2, 2u, 3u) == ASX_OK,
           "the freed name can be taken by another server");
}

static void test_release_resolves_the_lease_when_the_entry_is_gone(void) {
    asx_name_registry reg;
    asx_named_actor named;
    rec_state s;
    asx_region_id r;
    asx_task_id tid = ASX_INVALID_ID;
    setup();
    r = child_region();
    memset(&s, 0, sizeof(s));
    MUST_OK(asx_name_registry_init(&reg));
    MUST_OK(asx_actor_spawn_named(&named, &reg, "svc", r, &g_rec, &s, 2u, 0u));
    MUST_OK(asx_actor_task_id(named.actor, &tid));
    ASSERT(asx_name_cleanup_task(&reg, tid) == 1u, "something dropped the entry");
    MUST_OK(asx_actor_stop(named.actor));
    run(r);
    ASSERT(asx_named_actor_release_name(&named, &reg, 1u) == ASX_E_NOT_FOUND,
           "the registry no longer holds the entry: NotFound");
    ASSERT(!asx_name_lease_is_active(&named.lease),
           "the lease is aborted all the same, never left armed (:2693)");
}

/* ------------------------------------------------------------------ */
/* Info messages and the system lane (gen_server.rs:836-923, :2110)    */
/* ------------------------------------------------------------------ */

/* Records, in one sequence, what its handlers are given: a cast as 1000 +
 * its value, a user info as 2000 + its value, a system message as 3000 +
 * its reference. */
typedef struct {
    uint64_t seq[40];
    uint32_t n;
    asx_actor_info_msg last_system;
    uint32_t systems;
    int fail_on_system; /* handle_info fails on a system message */
} inf_state;

static void inf_push(inf_state *s, uint64_t v) {
    if (s->n < 40u) s->seq[s->n] = v;
    s->n++;
}

static asx_status inf_cast(void *state, uint64_t msg, asx_actor_handle self) {
    (void)self;
    inf_push((inf_state *)state, 1000u + msg);
    return ASX_OK;
}

static asx_status inf_info(void *state, const asx_actor_info_msg *m, asx_actor_handle self) {
    inf_state *s = (inf_state *)state;
    (void)self;
    if (m->kind == ASX_ACTOR_INFO_USER) {
        inf_push(s, 2000u + m->value);
        return ASX_OK;
    }
    s->last_system = *m;
    s->systems++;
    inf_push(s, 3000u + m->ref);
    return s->fail_on_system ? ASX_E_INVALID_STATE : ASX_OK;
}

static const asx_actor_behavior g_inf = {
    NULL, inf_cast, NULL, NULL, NULL, NULL, ASX_ACTOR_OVERFLOW_REJECT, inf_info};

static asx_actor_handle spawn_inf(asx_region_id region, inf_state *state, uint32_t capacity) {
    asx_actor_handle h;
    memset(state, 0, sizeof(*state));
    h.slot = UINT32_MAX;
    h.generation = 0;
    MUST_OK(asx_actor_spawn(&h, region, &g_inf, state, capacity));
    return h;
}

static asx_actor_info_msg down_msg(uint64_t ref, asx_task_id monitored) {
    asx_actor_info_msg m;
    memset(&m, 0, sizeof(m));
    m.kind = ASX_ACTOR_INFO_DOWN;
    m.ref = ref;
    m.task = monitored;
    m.vt = 7u;
    m.reason = asx_outcome_make(ASX_OUTCOME_OK);
    return m;
}

static void test_info_and_casts_are_served_in_arrival_order(void) {
    inf_state s;
    asx_actor_handle h;
    setup();
    h = spawn_inf(g_root, &s, 4);
    MUST_OK(asx_actor_try_cast(h, 1));
    MUST_OK(asx_actor_try_info(h, 2));
    MUST_OK(asx_actor_try_cast(h, 3));
    MUST_OK(asx_actor_try_info(h, 4));
    run(g_root);
    ASSERT(s.n == 4u, "all four were served");
    ASSERT(s.seq[0] == 1001u && s.seq[1] == 2002u && s.seq[2] == 1003u && s.seq[3] == 2004u,
           "in arrival order, info messages as USER info to handle_info");
}

static void test_a_system_message_goes_ahead_of_a_full_mailbox(void) {
    inf_state s;
    asx_actor_handle h;
    asx_actor_info_msg m;
    setup();
    h = spawn_inf(g_root, &s, 1);
    MUST_OK(asx_actor_try_cast(h, 1));
    ASSERT(asx_actor_try_cast(h, 2) == ASX_E_CHANNEL_FULL, "the mailbox is full");
    m = down_msg(9u, fake_task(5));
    ASSERT(asx_actor_system_push(h, &m) == ASX_OK, "a full mailbox never loses a system message");
    run(g_root);
    ASSERT(s.n == 2u && s.seq[0] == 3009u && s.seq[1] == 1001u,
           "the DOWN is taken before the queued cast");
    ASSERT(s.last_system.kind == ASX_ACTOR_INFO_DOWN && s.last_system.task == fake_task(5) &&
               s.last_system.vt == 7u && s.last_system.reason.severity == ASX_OUTCOME_OK,
           "its fields reach handle_info");
}

static void test_a_system_message_wakes_a_parked_server(void) {
    inf_state s;
    asx_actor_handle h;
    asx_actor_info_msg m;
    setup();
    h = spawn_inf(g_root, &s, 2);
    run(g_root);
    ASSERT(s.n == 0u && asx_actor_get_state(h) == ASX_ACTOR_RUNNING, "parked in its receive");
    m = down_msg(4u, fake_task(1));
    MUST_OK(asx_actor_system_push(h, &m));
    run(g_root);
    ASSERT(s.n == 1u && s.seq[0] == 3004u, "the push woke it and it served the message");
}

static void test_the_system_lane_is_bounded_and_fifo(void) {
    inf_state s;
    asx_actor_handle h;
    asx_actor_info_msg m;
    uint32_t i;
    setup();
    h = spawn_inf(g_root, &s, 2);
    for (i = 0; i < ASX_ACTOR_SYSTEM_LANE_CAPACITY; i++) {
        m = down_msg(i + 1u, fake_task(1));
        ASSERT(asx_actor_system_push(h, &m) == ASX_OK, "pushes up to the lane's capacity");
    }
    m = down_msg(99u, fake_task(1));
    ASSERT(asx_actor_system_push(h, &m) == ASX_E_RESOURCE_EXHAUSTED, "the next is refused");
    run(g_root);
    ASSERT(s.n == ASX_ACTOR_SYSTEM_LANE_CAPACITY, "every waiting message was served");
    for (i = 0; i < ASX_ACTOR_SYSTEM_LANE_CAPACITY && i < 40u; i++) {
        ASSERT(s.seq[i] == 3001u + i, "in the order they were pushed");
    }
}

static void test_a_graceful_stop_serves_the_lane_then_the_mailbox(void) {
    inf_state s;
    asx_actor_handle h;
    asx_actor_info_msg m;
    setup();
    h = spawn_inf(g_root, &s, 4);
    MUST_OK(asx_actor_try_cast(h, 1));
    m = down_msg(5u, fake_task(1));
    MUST_OK(asx_actor_system_push(h, &m));
    MUST_OK(asx_actor_stop(h));
    run(g_root);
    ASSERT(s.n == 2u && s.seq[0] == 3005u && s.seq[1] == 1001u,
           "the system message first, then the cast, before it stops");
    ASSERT(!asx_actor_is_alive(h), "stopped");
}

static void test_a_cancelled_server_does_not_handle_its_lane(void) {
    inf_state s;
    asx_actor_handle h;
    asx_actor_info_msg m;
    asx_region_id sr;
    setup();
    sr = child_region();
    h = spawn_inf(sr, &s, 4);
    MUST_OK(asx_actor_try_info(h, 1));
    m = down_msg(6u, fake_task(1));
    MUST_OK(asx_actor_system_push(h, &m));
    cancel(sr);
    run(g_root);
    ASSERT(s.n == 0u, "cancelled: neither the info nor the system message is handled");
    ASSERT(!asx_actor_is_alive(h) && asx_actor_exit_reason(h) == ASX_E_CANCELLED, "and it stopped");
}

static void test_a_failing_handler_drops_the_lane_and_closes_it(void) {
    inf_state s;
    asx_actor_handle h;
    asx_actor_info_msg m;
    setup();
    h = spawn_inf(g_root, &s, 4);
    s.fail_on_system = 1;
    m = down_msg(1u, fake_task(1));
    MUST_OK(asx_actor_system_push(h, &m));
    m = down_msg(2u, fake_task(1));
    MUST_OK(asx_actor_system_push(h, &m));
    run(g_root);
    ASSERT(s.systems == 1u, "the first failed the server; the second was never handled");
    ASSERT(asx_actor_get_state(h) == ASX_ACTOR_STOPPED && task_outcome(h) == ASX_OUTCOME_PANICKED,
           "its task completed PANICKED");
    m = down_msg(3u, fake_task(1));
    ASSERT(asx_actor_system_push(h, &m) == ASX_E_DISCONNECTED,
           "a stopped server drops what it is sent");
}

static void test_try_info_statuses(void) {
    inf_state s;
    asx_actor_handle h;
    asx_actor_handle stale;
    setup();
    h = spawn_inf(g_root, &s, 1);
    ASSERT(asx_actor_try_info(h, 1) == ASX_OK, "room");
    ASSERT(asx_actor_try_info(h, 2) == ASX_E_CHANNEL_FULL, "a full mailbox");
    run(g_root);
    MUST_OK(asx_actor_stop(h));
    ASSERT(asx_actor_try_info(h, 3) == ASX_E_DISCONNECTED, "a stopping server");
    stale = h;
    stale.generation++;
    ASSERT(asx_actor_try_info(stale, 1) == ASX_E_INVALID_ARGUMENT, "a stale handle");
}

static void test_send_info_from_a_task(void) {
    inf_state s;
    asx_actor_handle h;
    client c;
    asx_region_id r;
    uint64_t users_before;
    setup();
    r = child_region();
    h = spawn_inf(r, &s, 2);
    memset(&c, 0, sizeof(c));
    client_add(&c, CL_INFO, 7u);
    client_add(&c, CL_STOP_JOIN, 0u);
    client_add(&c, CL_INFO, 8u);
    client_start(&c, h, r);
    users_before = asx_trace_kind_total(test_runtime(), ASX_TRACE_USER);
    run(r);
    ASSERT(c.steps[0].status == ASX_OK, "an info send to a running server");
    ASSERT(s.n == 1u && s.seq[0] == 2007u, "reached handle_info as a USER message");
    ASSERT(c.steps[1].status == ASX_OK, "the server stopped and joined");
    ASSERT(c.steps[2].status == ASX_E_DISCONNECTED, "an info to a stopped server is refused");
    ASSERT(asx_trace_kind_total(test_runtime(), ASX_TRACE_USER) > users_before,
           "the server's loop and the rejection left user traces");
}

/* ------------------------------------------------------------------ */
/* CastOverflowPolicy::DropOldest (gen_server.rs:1305-1360)            */
/* ------------------------------------------------------------------ */

static asx_actor_handle spawn_rec_policy(asx_region_id region, rec_state *state, uint32_t capacity,
                                         asx_actor_overflow_policy policy) {
    asx_actor_behavior behavior = g_rec;
    asx_actor_handle h;
    behavior.cast_overflow_policy = policy;
    memset(state, 0, sizeof(*state));
    h.slot = UINT32_MAX;
    h.generation = 0;
    MUST_OK(asx_actor_spawn(&h, region, &behavior, state, capacity));
    return h;
}

static void test_drop_oldest_evicts_the_oldest_cast_to_make_room(void) {
    rec_state s;
    asx_actor_handle h;
    uint64_t users_before;
    setup();
    h = spawn_rec_policy(g_root, &s, 2, ASX_ACTOR_OVERFLOW_DROP_OLDEST);
    users_before = asx_trace_kind_total(test_runtime(), ASX_TRACE_USER);
    ASSERT(asx_actor_try_cast(h, 1) == ASX_OK && asx_actor_try_cast(h, 2) == ASX_OK, "room");
    ASSERT(asx_actor_evicted_count(h) == 0u, "nothing evicted while there is room");
    ASSERT(asx_actor_try_cast(h, 3) == ASX_OK, "a full mailbox takes the new cast");
    ASSERT(asx_actor_evicted_count(h) == 1u, "by evicting one");
    ASSERT(asx_actor_try_cast(h, 4) == ASX_OK, "again");
    ASSERT(asx_actor_evicted_count(h) == 2u, "the second eviction is counted");
    ASSERT(asx_actor_mailbox_count(h) == 2u, "the mailbox stays at its capacity");
    ASSERT(asx_trace_kind_total(test_runtime(), ASX_TRACE_USER) == users_before,
           "from the host there is no task to attribute the eviction to");
    run(g_root);
    ASSERT(s.casts == 2u && s.log[0] == 3u && s.log[1] == 4u,
           "the server serves the two newest casts, in order");
    ASSERT(s.sum == 7u, "the evicted casts never reached the handler");
}

static void test_reject_policy_never_evicts(void) {
    rec_state s;
    asx_actor_handle h;
    setup();
    h = spawn_rec_policy(g_root, &s, 1, ASX_ACTOR_OVERFLOW_REJECT);
    ASSERT(asx_actor_try_cast(h, 1) == ASX_OK, "room");
    ASSERT(asx_actor_try_cast(h, 2) == ASX_E_CHANNEL_FULL, "REJECT refuses a cast when full");
    ASSERT(asx_actor_evicted_count(h) == 0u, "nothing was evicted");
    run(g_root);
    ASSERT(s.casts == 1u && s.log[0] == 1u, "the queued cast is the one served");
}

/* An evicting try_cast from a task traces on that task (Cx::current(),
 * :1347), once per eviction. */
typedef struct {
    asx_actor_handle server;
    asx_status status[3];
} evictor;

static asx_status evictor_poll(void *user_data, asx_task_id self) {
    evictor *e = (evictor *)user_data;
    uint32_t i;
    (void)self;
    for (i = 0; i < 3u; i++) e->status[i] = asx_actor_try_cast(e->server, i + 1u);
    return ASX_OK;
}

static void test_drop_oldest_traces_the_eviction_on_the_calling_task(void) {
    rec_state s;
    asx_actor_handle h;
    evictor e;
    asx_task_id tid = ASX_INVALID_ID;
    uint64_t users_before;
    setup();
    memset(&e, 0, sizeof(e));
    /* The evictor is spawned first, so the one poll below is its own. */
    MUST_OK(asx_task_spawn(g_root, evictor_poll, &e, &tid));
    h = spawn_rec_policy(g_root, &s, 2, ASX_ACTOR_OVERFLOW_DROP_OLDEST);
    e.server = h;
    users_before = asx_trace_kind_total(test_runtime(), ASX_TRACE_USER);
    run_one_poll(g_root);
    ASSERT(e.status[0] == ASX_OK && e.status[1] == ASX_OK && e.status[2] == ASX_OK,
           "all three casts were accepted");
    ASSERT(asx_actor_evicted_count(h) == 1u, "the third evicted the first");
    ASSERT(asx_trace_kind_total(test_runtime(), ASX_TRACE_USER) == users_before + 1u,
           "one gen_server::cast_evicted_oldest trace, on the task");
}

/* A queued call is never evicted: only casts are (:1321, :5322 test). */
static void test_drop_oldest_never_evicts_a_queued_call(void) {
    rec_state s;
    asx_actor_handle h;
    asx_actor_handle placeholder;
    client c;
    asx_region_id r;
    setup();
    r = child_region();
    placeholder.slot = 0u;
    placeholder.generation = 0u;
    memset(&c, 0, sizeof(c));
    client_add(&c, CL_CALL, 5u);
    /* The client is spawned first: the single poll below is its, and the
     * server has not run when the casts arrive. */
    client_start(&c, placeholder, r);
    h = spawn_rec_policy(r, &s, 2, ASX_ACTOR_OVERFLOW_DROP_OLDEST);
    c.server = h;
    run_one_poll(r);
    ASSERT(s.init_called == 0, "the server has not run");
    ASSERT(asx_actor_mailbox_count(h) == 1u, "the call is queued");

    ASSERT(asx_actor_try_cast(h, 1) == ASX_OK, "a cast fits beside the call");
    ASSERT(asx_actor_try_cast(h, 2) == ASX_OK, "full: the oldest cast is evicted, not the call");
    ASSERT(asx_actor_evicted_count(h) == 1u, "one eviction");
    ASSERT(asx_actor_mailbox_count(h) == 2u, "the call and the newest cast are queued");

    run(r);
    ASSERT(c.steps[0].status == ASX_OK && c.steps[0].reply == 5u,
           "the call was served: its reply obligation was never dropped");
    ASSERT(s.calls == 1u, "the server handled the call");
    ASSERT(s.casts == 1u && s.log[0] == 2u, "and the newest cast, not the evicted one");
}

static void test_drop_oldest_with_only_calls_queued_is_full(void) {
    rec_state s;
    asx_actor_handle h;
    asx_actor_handle placeholder;
    client c1;
    client c2;
    asx_region_id r;
    setup();
    r = child_region();
    placeholder.slot = 0u;
    placeholder.generation = 0u;
    memset(&c1, 0, sizeof(c1));
    memset(&c2, 0, sizeof(c2));
    client_add(&c1, CL_CALL, 10u);
    client_add(&c2, CL_CALL, 20u);
    client_start(&c1, placeholder, r);
    client_start(&c2, placeholder, r);
    h = spawn_rec_policy(r, &s, 2, ASX_ACTOR_OVERFLOW_DROP_OLDEST);
    c1.server = h;
    c2.server = h;
    run_one_poll(r);
    run_one_poll(r);
    ASSERT(asx_actor_mailbox_count(h) == 2u, "two calls fill the mailbox");

    ASSERT(asx_actor_try_cast(h, 1) == ASX_E_CHANNEL_FULL,
           "no queued cast is evictable: the cast is refused");
    ASSERT(asx_actor_evicted_count(h) == 0u, "nothing was evicted");
    ASSERT(asx_actor_mailbox_count(h) == 2u, "both calls are still queued");

    run(r);
    ASSERT(c1.steps[0].status == ASX_OK && c1.steps[0].reply == 10u, "the first call is served");
    ASSERT(c2.steps[0].status == ASX_OK && c2.steps[0].reply == 20u, "and the second");
    ASSERT(s.casts == 0u && s.calls == 2u, "the refused cast never ran");
}

/* ------------------------------------------------------------------ */
/* Phase budgets (PhaseBudgetGuard, gen_server.rs:96-160)              */
/* ------------------------------------------------------------------ */

/* A server that records the task budget in each phase. The budget
 * callbacks see only the user state, so it holds the task id and reads the
 * budget just before the phase installs its own. */
typedef struct {
    asx_task_id task;
    asx_budget start_phase;  /* what on_start_budget returns */
    asx_budget stop_phase;   /* what on_stop_budget returns */
    uint64_t init_cost;      /* cost units init consumes */
    asx_budget before_start; /* the task's budget when init's phase begins */
    asx_budget at_start;     /* inside init */
    asx_budget after_init;   /* inside the first cast */
    asx_budget before_stop;  /* when the stop phase begins */
    asx_budget at_stop;      /* inside terminate */
    int start_budget_calls;
    int stop_budget_calls;
    int init_calls;
    int casts;
    int term_calls;
} bud_state;

static void bud_read(asx_task_id task, asx_budget *out) { MUST_OK(asx_task_get_budget(task, out)); }

static asx_budget bud_start_budget(void *state) {
    bud_state *b = (bud_state *)state;
    b->start_budget_calls++;
    bud_read(b->task, &b->before_start);
    return b->start_phase;
}

static asx_budget bud_stop_budget(void *state) {
    bud_state *b = (bud_state *)state;
    b->stop_budget_calls++;
    bud_read(b->task, &b->before_stop);
    return b->stop_phase;
}

static asx_status bud_init(void *state, asx_actor_handle self) {
    bud_state *b = (bud_state *)state;
    (void)self;
    b->init_calls++;
    bud_read(b->task, &b->at_start);
    if (b->init_cost > 0u) MUST_OK(asx_task_consume_cost(b->task, b->init_cost));
    return ASX_OK;
}

static asx_status bud_cast(void *state, uint64_t msg, asx_actor_handle self) {
    bud_state *b = (bud_state *)state;
    (void)msg;
    (void)self;
    if (b->casts++ == 0) bud_read(b->task, &b->after_init);
    return ASX_OK;
}

static void bud_terminate(void *state, asx_status reason, asx_actor_handle self) {
    bud_state *b = (bud_state *)state;
    (void)reason;
    (void)self;
    b->term_calls++;
    bud_read(b->task, &b->at_stop);
}

static const asx_actor_behavior g_bud = {bud_init,
                                         bud_cast,
                                         NULL,
                                         bud_terminate,
                                         bud_start_budget,
                                         bud_stop_budget,
                                         ASX_ACTOR_OVERFLOW_REJECT,
                                         NULL};
static const asx_actor_behavior g_bud_default = {
    bud_init, bud_cast, NULL, bud_terminate, NULL, NULL, ASX_ACTOR_OVERFLOW_REJECT, NULL};

/* A task the host spawns takes the infinite budget: the region's is not met
 * into it (Rust's create_task, lifecycle.c). A server a task spawns in the
 * task's own region takes the spawner's current budget (cx.spawn's
 * inherited budget, cx.rs:2504), so a budget under test is given to a
 * spawner. The state's task id is set before the server's first poll,
 * which its budget callbacks read. */
typedef struct {
    asx_region_id region;
    const asx_actor_behavior *behavior;
    bud_state *state;
    asx_actor_handle handle;
    asx_status status;
} bud_spawner;

static asx_status bud_spawner_poll(void *user_data, asx_task_id self) {
    bud_spawner *sp = (bud_spawner *)user_data;
    (void)self;
    sp->status = asx_actor_spawn(&sp->handle, sp->region, sp->behavior, sp->state, 4);
    return ASX_OK;
}

static asx_actor_handle spawn_bud_budgeted(asx_region_id region, const asx_actor_behavior *behavior,
                                           bud_state *state, const asx_budget *budget) {
    static bud_spawner sp;
    asx_task_id spawner = ASX_INVALID_ID;
    memset(&sp, 0, sizeof(sp));
    sp.region = region;
    sp.behavior = behavior;
    sp.state = state;
    sp.handle.slot = UINT32_MAX;
    MUST_OK(asx_task_spawn_with_budget(region, bud_spawner_poll, &sp, budget, &spawner));
    run_one_poll(region); /* the spawner's poll: the server is spawned, not yet run */
    MUST_OK(sp.status);
    MUST_OK(asx_actor_task_id(sp.handle, &state->task));
    return sp.handle;
}

static asx_actor_handle spawn_bud(asx_region_id region, const asx_actor_behavior *behavior,
                                  bud_state *state) {
    asx_actor_handle h;
    h.slot = UINT32_MAX;
    h.generation = 0;
    MUST_OK(asx_actor_spawn(&h, region, behavior, state, 4));
    MUST_OK(asx_actor_task_id(h, &state->task));
    return h;
}

/* gen_server::on_start_budget: init runs under meet(task, phase) with the
 * larger priority, and the task's budget comes back afterwards less what
 * the phase consumed (gen_server.rs:5800 init_budget_consumption_...). */
static void test_start_budget_tightens_init_and_is_restored(void) {
    bud_state s;
    asx_actor_handle h;
    asx_budget task_budget = asx_budget_from_polls(1000u);
    asx_budget before_cast;
    asx_region_id r;

    setup();
    memset(&s, 0, sizeof(s));
    task_budget.cost_quota = 100u;
    r = child_region();
    s.start_phase = asx_budget_from_polls(7u);
    s.start_phase.priority = 200u;
    s.start_phase.cost_quota = 10u;
    s.stop_phase = asx_budget_infinite();
    s.init_cost = 3u;
    h = spawn_bud_budgeted(r, &g_bud, &s, &task_budget);
    run(r);

    ASSERT(s.start_budget_calls == 1 && s.init_calls == 1,
           "the phase budget is asked once, at init");
    ASSERT(s.before_start.poll_quota > 7u, "the task's own quota is looser than the phase's");
    ASSERT(s.at_start.poll_quota == 7u, "init runs under the tighter poll quota");
    ASSERT(s.at_start.cost_quota == 10u, "and the tighter cost quota");
    ASSERT(s.at_start.priority == 200u, "and the larger priority");

    bud_read(s.task, &before_cast);
    ASSERT(before_cast.poll_quota == s.before_start.poll_quota,
           "init used no polls: the task's poll quota is back");
    ASSERT(before_cast.cost_quota == 97u, "init's 3 cost units are not refunded: 100 - 3");
    ASSERT(before_cast.priority == 128u, "the task's own priority is back");
    ASSERT(before_cast.deadline == ASX_TIME_INFINITE, "no deadline was invented");

    MUST_OK(asx_actor_try_cast(h, 1));
    run(r);
    ASSERT(s.casts == 1, "the server serves messages after init");
    ASSERT(s.after_init.poll_quota < before_cast.poll_quota && s.after_init.poll_quota > 7u,
           "the message loop spends the task's own quota, not the phase's");
    ASSERT(s.after_init.cost_quota == 97u && s.after_init.priority == 128u,
           "the loop runs under the task's own budget");
}

/* A phase budget looser than the task's changes nothing: it is met, not set. */
static void test_start_budget_never_loosens_the_task_budget(void) {
    bud_state s;
    asx_actor_handle h;
    asx_budget task_budget = asx_budget_from_polls(50u);
    asx_region_id r;

    setup();
    memset(&s, 0, sizeof(s));
    r = child_region();
    s.start_phase = asx_budget_from_polls(500u);
    s.stop_phase = asx_budget_infinite();
    h = spawn_bud_budgeted(r, &g_bud, &s, &task_budget);
    (void)h;
    run(r);
    ASSERT(s.init_calls == 1, "init ran");
    ASSERT(s.at_start.poll_quota == s.before_start.poll_quota && s.at_start.poll_quota < 50u,
           "the phase's 500 polls do not raise the task's remaining quota");
}

/* gen_server::on_stop_budget defaults to Budget::MINIMAL: 100 polls, no
 * deadline or cost limit, priority 128 (types/budget.rs:242). */
static void test_stop_budget_defaults_to_minimal(void) {
    bud_state s;
    asx_actor_handle h;
    setup();
    memset(&s, 0, sizeof(s));
    h = spawn_bud(g_root, &g_bud_default, &s);
    run(g_root);
    MUST_OK(asx_actor_stop(h));
    run(g_root);
    ASSERT(s.term_calls == 1, "terminate ran");
    ASSERT(s.at_stop.poll_quota == 100u, "the drain and terminate get 100 polls");
    ASSERT(s.at_stop.priority == 128u, "at priority 128");
    ASSERT(s.at_stop.deadline == ASX_TIME_INFINITE && s.at_stop.cost_quota == UINT64_MAX,
           "with no deadline or cost limit");
}

/* gen_server::stop_budget_constrains_stop_phase (gen_server.rs:5905). */
static void test_custom_stop_budget_is_met_with_the_task_budget(void) {
    bud_state s;
    asx_actor_handle h;
    asx_budget task_budget = asx_budget_from_polls(100000u);
    asx_region_id r;

    setup();
    memset(&s, 0, sizeof(s));
    r = child_region();
    s.start_phase = asx_budget_infinite();
    s.stop_phase = asx_budget_from_polls(42u);
    s.stop_phase.priority = 250u;
    h = spawn_bud_budgeted(r, &g_bud, &s, &task_budget);
    run(r);
    MUST_OK(asx_actor_stop(h));
    run(r);
    ASSERT(s.stop_budget_calls == 1 && s.term_calls == 1, "the stop budget is asked once");
    ASSERT(s.before_stop.poll_quota > 42u, "the task had more than the phase allows");
    ASSERT(s.at_stop.poll_quota == 42u, "terminate runs under the tighter stop quota");
    ASSERT(s.at_stop.priority == 250u, "and the larger priority");
}

static void test_stop_budget_never_loosens_the_task_budget(void) {
    bud_state s;
    asx_actor_handle h;
    asx_budget task_budget = asx_budget_from_polls(30u);
    asx_region_id r;

    setup();
    memset(&s, 0, sizeof(s));
    r = child_region();
    s.start_phase = asx_budget_infinite();
    s.stop_phase = asx_budget_from_polls(500u);
    h = spawn_bud_budgeted(r, &g_bud, &s, &task_budget);
    run(r);
    MUST_OK(asx_actor_stop(h));
    run(r);
    ASSERT(s.term_calls == 1, "terminate ran");
    ASSERT(s.at_stop.poll_quota == s.before_stop.poll_quota && s.at_stop.poll_quota < 30u,
           "a looser stop budget leaves the task's remaining quota alone");
}

/* A stop before the first poll skips init, so its budget is never asked;
 * the stop phase still runs under its own. */
static void test_skipped_init_does_not_ask_for_the_start_budget(void) {
    bud_state s;
    asx_actor_handle h;
    setup();
    memset(&s, 0, sizeof(s));
    s.start_phase = asx_budget_from_polls(7u);
    s.stop_phase = asx_budget_from_polls(9u);
    h = spawn_bud(g_root, &g_bud, &s);
    MUST_OK(asx_actor_stop(h));
    run(g_root);
    ASSERT(s.init_calls == 0 && s.start_budget_calls == 0, "init and its budget are skipped");
    ASSERT(s.stop_budget_calls == 1 && s.term_calls == 1, "the stop phase ran");
    ASSERT(s.at_stop.poll_quota == 9u, "under the stop budget");
}

static void test_forged_and_reset_handles_are_rejected(void) {
    rec_state s;
    asx_actor_handle h;
    asx_actor_handle forged;
    setup();
    h = spawn_rec(g_root, &s, 4);
    forged = h;
    forged.generation++;
    ASSERT(asx_actor_try_cast(forged, 1) == ASX_E_INVALID_ARGUMENT, "wrong generation");
    ASSERT(asx_actor_stop(forged) == ASX_E_INVALID_ARGUMENT, "stop of a forged handle");
    asx_actor_reset();
    ASSERT(!asx_actor_is_alive(h), "reset forgets every server");
    ASSERT(asx_actor_try_cast(h, 1) == ASX_E_INVALID_ARGUMENT, "stale after reset");
}

/* asx_actor_reset() (through asx_runtime_reset) clears only the slots spawn
 * selected since the last reset. After an epoch that leaves evictions
 * counted and a server panicked, a server spawned into any of those slots
 * starts clean, whatever footprint the epochs before and after had. */
#define ACTOR_EPOCH_MAX ((uint32_t)(ASX_MAX_ACTORS < 6u ? ASX_MAX_ACTORS : 6u))

static void actor_epoch_dirty(uint32_t n, rec_state *st, asx_actor_handle *hs) {
    uint32_t i;
    uint32_t k;

    for (i = 0; i < n; i++) {
        if (i % 2u == 0u) {
            hs[i] = spawn_rec_policy(g_root, &st[i], 2, ASX_ACTOR_OVERFLOW_DROP_OLDEST);
            for (k = 1u; k <= 4u; k++) MUST_OK(asx_actor_try_cast(hs[i], k));
        } else {
            hs[i] = spawn_rec(g_root, &st[i], 4);
            st[i].fail_cast_at = 1;
            MUST_OK(asx_actor_try_cast(hs[i], 1));
        }
    }
    run(g_root);
}

/* n servers in the first n slots: Created, no exit reason, nothing
 * evicted, nothing queued, and none has run anything but its own init. */
static int actor_epoch_fresh(uint32_t n) {
    static rec_state st[ACTOR_EPOCH_MAX];
    uint32_t i;

    for (i = 0; i < n; i++) {
        asx_actor_handle h = spawn_rec_policy(g_root, &st[i], 2, ASX_ACTOR_OVERFLOW_DROP_OLDEST);
        if (!asx_actor_is_alive(h)) return 0;
        if (asx_actor_get_state(h) != ASX_ACTOR_CREATED) return 0;
        if (asx_actor_exit_reason(h) != ASX_OK) return 0;
        if (asx_actor_evicted_count(h) != 0u) return 0;
        if (asx_actor_mailbox_count(h) != 0u) return 0;
    }
    run(g_root);
    for (i = 0; i < n; i++) {
        if (st[i].init_called != 1 || st[i].casts != 0u) return 0;
    }
    return 1;
}

static void test_reset_after_heavy_use_leaves_no_stale_state(void) {
    static rec_state dirty[ACTOR_EPOCH_MAX];
    asx_actor_handle hs[ACTOR_EPOCH_MAX];
    uint32_t pass;

    /* heavy, light, heavy */
    for (pass = 0; pass < 3u; pass++) {
        uint32_t n = (pass == 1u) ? 2u : ACTOR_EPOCH_MAX;

        setup();
        actor_epoch_dirty(n, dirty, hs);
        ASSERT(asx_actor_evicted_count(hs[0]) == 2u, "dirty: evictions counted");
        ASSERT(asx_actor_exit_reason(hs[1]) == ASX_E_INVALID_STATE, "dirty: a panicked server");

        setup(); /* asx_runtime_reset clears the actor table */
        ASSERT(actor_epoch_fresh(ACTOR_EPOCH_MAX), "servers spawned after the reset start clean");
    }
}

/* ------------------------------------------------------------------ */
/* GH #8 acceptance: overflow policies, cancel blocked sender, system  */
/* lane delivery order, and named actor stop/recreate generation checks*/
/* ------------------------------------------------------------------ */

static asx_status gh8_peer_poll(void *user_data, asx_task_id self) {
    int *release = (int *)user_data;
    if (*release) return ASX_OK;
    MUST_OK(asx_task_park(self));
    return ASX_E_PENDING;
}

static void test_gh8_overflow_policies_cancel_blocked_sender_and_system_lane_order(void) {
    rec_state s;
    inf_state inf;
    asx_actor_behavior bad_beh = g_rec;
    asx_actor_behavior inf_drop_new = g_inf;
    asx_actor_handle h;
    asx_region_id sender_r;
    client blocked;
    asx_task_id peer = ASX_INVALID_ID;
    asx_monitor_ref mref = 0u;
    int peer_release = 0;

    /* 1. Invalid overflow policy is rejected at spawn. */
    setup();
    bad_beh.cast_overflow_policy = (asx_actor_overflow_policy)9;
    memset(&s, 0, sizeof(s));
    ASSERT(asx_actor_spawn(&h, g_root, &bad_beh, &s, 2) == ASX_E_INVALID_ARGUMENT,
           "invalid overflow policy refused");

    /* 2. REJECT policy: full mailbox refuses try_cast; cancelling a blocked
     *    cast sender releases its reservation cleanly so full capacity remains. */
    setup();
    sender_r = child_region();
    h = spawn_rec_policy(g_root, &s, 1, ASX_ACTOR_OVERFLOW_REJECT);
    ASSERT(asx_actor_try_cast(h, 10u) == ASX_OK, "fill cap-1 mailbox");
    ASSERT(asx_actor_try_cast(h, 11u) == ASX_E_CHANNEL_FULL, "REJECT refuses full mailbox");
    ASSERT(asx_actor_evicted_count(h) == 0u && asx_actor_dropped_count(h) == 0u,
           "REJECT neither evicts nor drops");

    memset(&blocked, 0, sizeof(blocked));
    client_add(&blocked, CL_CAST, 99u);
    client_start(&blocked, h, sender_r);
    run(sender_r); /* sender parks waiting on the full mailbox */
    ASSERT(blocked.steps[0].status == ASX_E_PENDING, "sender is blocked on full mailbox");
    cancel(sender_r);
    run(sender_r);
    ASSERT(blocked.steps[0].status == ASX_E_CANCELLED,
           "cancelled blocked sender exits cleanly with ASX_E_CANCELLED");
    /* Drain queued 10u, then verify full capacity (1) is completely intact (no lost permit). */
    run(g_root);
    ASSERT(s.casts == 1u && s.log[0] == 10u, "only original cast ran; cancelled cast never sent");
    ASSERT(asx_actor_try_cast(h, 20u) == ASX_OK, "full capacity available after cancelled sender");
    ASSERT(asx_actor_try_cast(h, 21u) == ASX_E_CHANNEL_FULL, "capacity bound unchanged");
    run(g_root);
    ASSERT(s.casts == 2u && s.log[1] == 20u, "post-cancel cast delivered deterministically");

    /* 3. DROP_OLDEST policy: deterministic FIFO eviction with exact count. */
    setup();
    h = spawn_rec_policy(g_root, &s, 2, ASX_ACTOR_OVERFLOW_DROP_OLDEST);
    MUST_OK(asx_actor_try_cast(h, 1u));
    MUST_OK(asx_actor_try_cast(h, 2u));
    ASSERT(asx_actor_try_cast(h, 3u) == ASX_OK, "DROP_OLDEST accepts incoming");
    ASSERT(asx_actor_evicted_count(h) == 1u && asx_actor_dropped_count(h) == 0u,
           "evicted_count incremented");
    run(g_root);
    ASSERT(s.casts == 2u && s.log[0] == 2u && s.log[1] == 3u, "newest two preserved in order");

    /* 4. DROP_NEW policy + live monitor DOWN delivered ahead of full mailbox. */
    setup();
    sender_r = child_region();
    inf_drop_new.cast_overflow_policy = ASX_ACTOR_OVERFLOW_DROP_NEW;
    memset(&inf, 0, sizeof(inf));
    MUST_OK(asx_actor_spawn(&h, g_root, &inf_drop_new, &inf, 2));
    MUST_OK(asx_task_spawn(sender_r, gh8_peer_poll, &peer_release, &peer));
    MUST_OK(asx_monitor_establish_server(h, peer, &mref));
    ASSERT(mref != 0u, "monitor ref allocated");
    /* Let server init and peer park. */
    run(g_root);
    ASSERT(inf.n == 0u, "idle before traffic");

    /* Fill mailbox and overflow under DROP_NEW while server is parked. */
    ASSERT(asx_actor_try_cast(h, 10u) == ASX_OK, "slot 1");
    ASSERT(asx_actor_try_cast(h, 20u) == ASX_OK, "slot 2 (now full)");
    ASSERT(asx_actor_try_cast(h, 30u) == ASX_OK, "DROP_NEW drops 30 cleanly");
    ASSERT(asx_actor_try_cast(h, 40u) == ASX_OK, "DROP_NEW drops 40 cleanly");
    ASSERT(asx_actor_dropped_count(h) == 2u && asx_actor_evicted_count(h) == 0u,
           "dropped_count == 2, evicted_count == 0");
    ASSERT(asx_actor_mailbox_count(h) == 2u, "mailbox keeps original 2 entries");

    /* Complete monitored peer in its own region BEFORE polling server, so DOWN
     * enters the system lane while the mailbox is full. */
    peer_release = 1;
    MUST_OK(asx_task_wake(peer));
    run(sender_r);
    ASSERT(asx_actor_mailbox_count(h) == 2u, "server mailbox still full when DOWN arrives");
    run(g_root);

    ASSERT(inf.n == 3u, "DOWN plus 2 retained casts delivered");
    ASSERT(inf.systems == 1u && inf.last_system.kind == ASX_ACTOR_INFO_DOWN &&
               inf.last_system.ref == mref && asx_handle_same_entity(inf.last_system.task, peer) &&
               inf.last_system.reason.severity == ASX_OUTCOME_OK,
           "exact monitor DOWN delivered via system lane");
    ASSERT(inf.seq[0] == 3000u + mref && inf.seq[1] == 1010u && inf.seq[2] == 1020u,
           "system-lane DOWN precedes full-mailbox casts 10 and 20; dropped 30/40 never arrive");
    ASSERT(asx_monitor_count() == 0u, "fired server monitor cleaned up cleanly");
}

static void test_gh8_stop_recreate_named_actor_generation_and_stale_identities(void) {
    asx_name_registry reg;
    asx_named_actor gen1;
    asx_named_actor gen2;
    rec_state s1;
    rec_state s2;
    asx_region_id r;
    asx_task_id obs1 = ASX_INVALID_ID;
    asx_task_id obs2 = ASX_INVALID_ID;
    asx_task_id gen1_tid = ASX_INVALID_ID;
    asx_task_id gen2_tid = ASX_INVALID_ID;
    asx_task_id where_tid = ASX_INVALID_ID;
    asx_monitor_ref mon1 = 0u;
    asx_monitor_ref mon2 = 0u;
    asx_link_ref link1 = 0u;
    asx_down d1;
    asx_down d2;
    int hold_obs = 0;

    setup();
    r = child_region();
    memset(&s1, 0, sizeof(s1));
    memset(&s2, 0, sizeof(s2));
    MUST_OK(asx_name_registry_init(&reg));

    /* Two live observer tasks that stay alive across both generations. */
    MUST_OK(asx_task_spawn(r, gh8_peer_poll, &hold_obs, &obs1));
    MUST_OK(asx_task_spawn(r, gh8_peer_poll, &hold_obs, &obs2));

    /* Spawn generation 1 named "svc" and attach monitor (obs1) + trapping link (obs2). */
    MUST_OK(asx_actor_spawn_named(&gen1, &reg, "svc", r, &g_rec, &s1, 2u, 10u));
    MUST_OK(asx_actor_task_id(gen1.actor, &gen1_tid));
    MUST_OK(asx_monitor_establish(obs1, gen1_tid, &mon1));
    MUST_OK(asx_link_establish(obs2, gen1_tid, ASX_EXIT_TRAP, &link1));
    run(r);
    ASSERT(asx_name_whereis(&reg, "svc", &where_tid) == ASX_OK && where_tid == gen1_tid,
           "whereis resolves to generation 1");

    /* Stop generation 1, leave observer DOWN/EXIT notifications UNCOLLECTED (pending),
     * release name, and immediately recreate "svc" as generation 2. */
    MUST_OK(asx_actor_stop(gen1.actor));
    run(r);
    ASSERT(!asx_actor_is_alive(gen1.actor), "generation 1 stopped");
    MUST_OK(asx_named_actor_release_name(&gen1, &reg, 20u));
    ASSERT(asx_name_whereis(&reg, "svc", &where_tid) == ASX_E_NOT_FOUND, "name freed");

    MUST_OK(asx_actor_spawn_named(&gen2, &reg, "svc", r, &g_rec, &s2, 2u, 30u));
    MUST_OK(asx_actor_task_id(gen2.actor, &gen2_tid));
    ASSERT(gen2_tid != gen1_tid, "recreated actor has a fresh task identity");
    ASSERT(gen2.actor.slot != gen1.actor.slot || gen2.actor.generation != gen1.actor.generation,
           "recreated actor handle identity differs from generation 1");
    MUST_OK(asx_monitor_establish(obs2, gen2_tid, &mon2));
    ASSERT(mon2 != mon1, "distinct monitor ref for generation 2");
    run(r);

    /* Stale generation 1 identities MUST fail while generation 2 operates normally. */
    ASSERT(asx_actor_try_cast(gen1.actor, 1u) == ASX_E_DISCONNECTED,
           "gen1 handle cannot send to recreated actor");
    ASSERT(asx_actor_try_info(gen1.actor, 1u) == ASX_E_DISCONNECTED, "gen1 info refused");
    ASSERT(asx_name_unregister_owned(&reg, &gen1.lease, 31u) == ASX_E_PERMISSION_DENIED,
           "stale gen1 lease cannot unregister gen2");
    ASSERT(asx_name_whereis(&reg, "svc", &where_tid) == ASX_OK && where_tid == gen2_tid,
           "whereis resolves exclusively to generation 2");
    ASSERT(asx_actor_try_cast(gen2.actor, 77u) == ASX_OK, "gen2 accepts traffic");
    run(r);
    ASSERT(s1.casts == 0u && s2.casts == 1u && s2.sum == 77u,
           "only generation 2 processed the new cast");

    /* Pending notification from gen1 still delivers gen1's exact task id while gen2 is alive. */
    ASSERT(asx_monitor_down(mon1, &d1) == ASX_OK, "obs1 receives gen1 pending DOWN");
    ASSERT(asx_handle_same_entity(d1.monitored, gen1_tid) && d1.ref == mon1 &&
               d1.reason.severity == ASX_OUTCOME_OK,
           "obs1 DOWN matches generation 1 exactly");
    ASSERT(asx_monitor_down(mon2, &d2) == ASX_E_PENDING,
           "obs2 monitor on live gen2 has not fired yet");

    /* Stop gen2 and verify obs2 receives gen2's distinct DOWN event. */
    MUST_OK(asx_actor_stop(gen2.actor));
    run(r);
    ASSERT(asx_monitor_down(mon2, &d2) == ASX_OK, "obs2 receives gen2 DOWN");
    ASSERT(asx_handle_same_entity(d2.monitored, gen2_tid) && d2.ref == mon2 &&
               !asx_handle_same_entity(d2.monitored, d1.monitored),
           "obs2 DOWN matches generation 2 distinctly");

    /* Release monitors/links and verify zero leaked watches. */
    asx_monitor_release(mon1);
    asx_monitor_release(mon2);
    asx_link_release(link1);
    ASSERT(asx_monitor_count() == 0u, "zero leaked monitors");
    ASSERT(asx_link_count() == 0u, "zero leaked links");
}

/* ------------------------------------------------------------------ */
/* Main                                                                */
/* ------------------------------------------------------------------ */

int main(void) {
    printf("test_actor:\n");

    RUN(test_spawn_basic);
    RUN(test_spawn_rejects_bad_arguments);
    RUN(test_spawn_arena_exhaustion);
    RUN(test_spawn_refused_by_region_limit);
    RUN(test_refused_server_reply_does_not_repoll_following_sleep);
    RUN(test_reseed_refuses_pending_actor_admission_then_cleanup_completes);

    RUN(test_init_runs_once_on_first_poll);
    RUN(test_try_cast_delivers_in_order);
    RUN(test_try_cast_reports_a_full_mailbox);
    RUN(test_ready_batch_yields_after_eight);

    RUN(test_call_from_task_gets_reply);
    RUN(test_call_from_root_region_is_rejected);
    RUN(test_cast_from_task_waits_for_capacity);
    RUN(test_full_mailbox_at_the_largest_capacity_parks_the_next_cast);

    RUN(test_stop_runs_terminate);
    RUN(test_stop_before_first_poll_skips_init);
    RUN(test_stop_succeeds_on_a_full_mailbox);
    RUN(test_messages_after_stop_are_refused);
    RUN(test_join_waits_for_the_server);

    RUN(test_region_cancel_skips_queued_casts);
    RUN(test_cancelled_server_drops_queued_call);
    RUN(test_cancel_reaches_a_waiting_server);

    RUN(test_failing_cast_panics_the_server);
    RUN(test_call_without_handler_panics_the_server);
    RUN(test_failing_init_panics_the_server);

    RUN(test_register_and_whereis);
    RUN(test_taken_name_is_refused_and_changes_nothing);
    RUN(test_unregister_checks_the_caller_and_the_lease_identity);
    RUN(test_a_lease_resolves_once_and_leaves_the_registry_alone);
    RUN(test_root_region_holder_and_full_registry_are_refused);
    RUN(test_name_arguments_are_checked);
    RUN(test_cleanup_drops_a_regions_and_a_tasks_names);
    RUN(test_replace_displaces_the_holder);
    RUN(test_wait_grants_the_name_to_the_first_waiter);
    RUN(test_wait_skips_the_expired_and_refuses_a_past_deadline);
    RUN(test_cancel_wait_passes_an_uncollected_grant_on);
    RUN(test_cleanup_grants_freed_names_to_waiters);
    RUN(test_wait_is_bounded_and_needs_a_non_root_region);
    RUN(test_named_server_registers_its_task);
    RUN(test_a_taken_name_spawns_no_server);
    RUN(test_release_name_waits_for_the_server_to_finish);
    RUN(test_abort_lease_frees_the_name_without_stopping_the_server);
    RUN(test_release_resolves_the_lease_when_the_entry_is_gone);

    RUN(test_info_and_casts_are_served_in_arrival_order);
    RUN(test_a_system_message_goes_ahead_of_a_full_mailbox);
    RUN(test_a_system_message_wakes_a_parked_server);
    RUN(test_the_system_lane_is_bounded_and_fifo);
    RUN(test_a_graceful_stop_serves_the_lane_then_the_mailbox);
    RUN(test_a_cancelled_server_does_not_handle_its_lane);
    RUN(test_a_failing_handler_drops_the_lane_and_closes_it);
    RUN(test_try_info_statuses);
    RUN(test_send_info_from_a_task);

    RUN(test_drop_oldest_evicts_the_oldest_cast_to_make_room);
    RUN(test_reject_policy_never_evicts);
    RUN(test_drop_oldest_traces_the_eviction_on_the_calling_task);
    RUN(test_drop_oldest_never_evicts_a_queued_call);
    RUN(test_drop_oldest_with_only_calls_queued_is_full);

    RUN(test_start_budget_tightens_init_and_is_restored);
    RUN(test_start_budget_never_loosens_the_task_budget);
    RUN(test_stop_budget_defaults_to_minimal);
    RUN(test_custom_stop_budget_is_met_with_the_task_budget);
    RUN(test_stop_budget_never_loosens_the_task_budget);
    RUN(test_skipped_init_does_not_ask_for_the_start_budget);

    RUN(test_forged_and_reset_handles_are_rejected);
    RUN(test_reset_after_heavy_use_leaves_no_stale_state);
    RUN(test_gh8_overflow_policies_cancel_blocked_sender_and_system_lane_order);
    RUN(test_gh8_stop_recreate_named_actor_generation_and_stale_identities);

    printf("\n  %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
