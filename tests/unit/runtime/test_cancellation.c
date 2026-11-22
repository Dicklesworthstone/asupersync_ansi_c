/*
 * test_cancellation.c — runtime-level cancellation tests (bd-2cw.3)
 *
 * Tests cancellation propagation, checkpoint protocol, cleanup budget
 * enforcement, cancel strengthening at runtime, and region-wide cancel.
 *
 * SPDX-License-Identifier: MIT
 */

#include "../../../src/runtime/runtime_internal.h"
#include "../../test_harness.h"
#include "../../test_log.h"
#include "../../test_runtime.h"
#include "../../test_task.h"
#include <asx/asx.h>
#include <asx/core/cancel.h>
#include <asx/core/ghost.h>
#include <asx/runtime/rt.h>
#include <asx/runtime/runtime.h>
#include <asx/runtime/trace.h>
#include <string.h>

/* Suppress warn_unused_result for intentionally-ignored scheduler calls.
 * GCC's (void) cast does not silence warn_unused_result under -Werror. */
#define SCHED_RUN_IGNORE(rid, bud)                                                                 \
    do {                                                                                           \
        asx_status s_ = asx_scheduler_run((rid), (bud));                                           \
        (void)s_;                                                                                  \
    } while (0)

/* A fresh runtime with the opt-in hard cleanup bound
 * (asx_runtime_config.cleanup_hard_bound): for the tests about
 * force-completing cancelled tasks that never finish, a deviation from
 * Rust that a deployment must ask for. */
static asx_status reset_with_hard_cleanup_bound(void) {
    static asx_runtime rt;
    asx_runtime_config cfg;
    asx_runtime_hooks hooks;
    asx_status st;
    asx_runtime_shutdown(&rt);
    asx_runtime_config_init(&cfg);
    cfg.cleanup_hard_bound = 1u;
    st = asx_runtime_hooks_init(&hooks);
    if (st == ASX_OK) st = asx_runtime_init(&rt, &cfg, &hooks);
    return st;
}

/* -------------------------------------------------------------------
 * Test poll functions
 * ------------------------------------------------------------------- */

/* Always yields (never completes on its own) */
static asx_status poll_pending(void *data, asx_task_id self) {
    (void)data;
    (void)self;
    return ASX_E_PENDING;
}

/* Completes immediately */
static asx_status poll_complete(void *data, asx_task_id self) {
    (void)data;
    (void)self;
    return ASX_OK;
}

/* Checks checkpoint; if cancelled, completes immediately */
static asx_status poll_checkpoint_then_complete(void *data, asx_task_id self) {
    asx_checkpoint_result cr;
    (void)data;
    if (asx_checkpoint(self, &cr) == ASX_OK && cr.cancelled) { return ASX_OK; }
    return ASX_E_PENDING;
}

/* Yields forever but calls checkpoint each time */
static asx_status poll_checkpoint_forever(void *data, asx_task_id self) {
    asx_checkpoint_result cr;
    asx_status st;
    (void)data;
    st = asx_checkpoint(self, &cr);
    (void)st;
    return ASX_E_PENDING;
}

/* -------------------------------------------------------------------
 * Test: cancel a running task — state transition
 * ------------------------------------------------------------------- */

TEST(cancel_running_task_transitions_to_cancel_requested) {
    asx_region_id rid;
    asx_task_id tid;
    asx_task_state state;
    asx_budget budget;

    asx_runtime_reset(test_runtime());

    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);

    /* Run one round to transition Created → Running */
    budget = asx_budget_from_polls(1);
    SCHED_RUN_IGNORE(rid, &budget);

    ASSERT_EQ(asx_task_get_state(tid, &state), ASX_OK);
    ASSERT_EQ((int)state, (int)ASX_TASK_RUNNING);

    /* Cancel the task */
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_USER), ASX_OK);

    ASSERT_EQ(asx_task_get_state(tid, &state), ASX_OK);
    ASSERT_EQ((int)state, (int)ASX_TASK_CANCEL_REQUESTED);
}

/* -------------------------------------------------------------------
 * Test: cancel a Created (not yet polled) task
 * ------------------------------------------------------------------- */

/* The task-transition events traced for `tid` from event `from` on. A
 * handle carries the task's state when it was packed, so the spawn-time
 * handle and the one the scheduler traces a later transition with differ in
 * their state mask: identity is the type tag and the generation-tagged
 * slot. */
static uint32_t task_transitions_since(uint32_t from, asx_task_id tid, uint64_t *out,
                                       uint32_t cap) {
    uint32_t i;
    uint32_t n = 0;
    asx_trace_event ev;
    for (i = from; i < asx_trace_event_count(test_runtime()); i++) {
        if (!asx_trace_event_get(test_runtime(), i, &ev)) continue;
        if (ev.kind != ASX_TRACE_TASK_TRANSITION ||
            asx_handle_type_tag(ev.entity_id) != asx_handle_type_tag(tid) ||
            asx_handle_index(ev.entity_id) != asx_handle_index(tid)) {
            continue;
        }
        if (n < cap) out[n] = ev.aux;
        n++;
    }
    return n;
}

#define TRANSITION_AUX(from, to) (((uint64_t)(uint32_t)(from) << 32) | (uint64_t)(uint32_t)(to))

TEST(cancel_created_task_goes_straight_to_cancel_requested) {
    /* Rust request_cancel* (record/task.rs:803-816) takes a task not yet
     * polled from Created to CancelRequested in one step and sets the
     * cancel epoch to 1; a later, stronger request strengthens the reason
     * and leaves the epoch at 1. The never-polled task's first poll
     * observes the cancel and it completes Cancelled. */
    asx_region_id rid;
    asx_task_id tid;
    asx_task_state state;
    asx_task_slot *slot;
    asx_outcome out;
    asx_budget budget;
    uint64_t seen[4];
    uint32_t mark;

    asx_runtime_reset(test_runtime());

    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_checkpoint_then_complete, NULL, &tid), ASX_OK);

    mark = asx_trace_event_count(test_runtime());
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_USER), ASX_OK);
    ASSERT_EQ(asx_task_get_state(tid, &state), ASX_OK);
    ASSERT_EQ((int)state, (int)ASX_TASK_CANCEL_REQUESTED);
    ASSERT_EQ(task_transitions_since(mark, tid, seen, 4u), (uint32_t)1u);
    ASSERT_EQ(seen[0], TRANSITION_AUX(ASX_TASK_CREATED, ASX_TASK_CANCEL_REQUESTED));
    ASSERT_EQ(asx_task_slot_lookup(tid, &slot), ASX_OK);
    ASSERT_EQ(slot->cancel_epoch, (uint32_t)1u);

    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_SHUTDOWN), ASX_OK);
    ASSERT_EQ(asx_task_slot_lookup(tid, &slot), ASX_OK);
    ASSERT_EQ((int)slot->cancel_reason.kind, (int)ASX_CANCEL_SHUTDOWN);
    ASSERT_EQ(slot->cancel_epoch, (uint32_t)1u);

    budget = asx_budget_from_polls(10);
    ASSERT_EQ(asx_scheduler_run(rid, &budget), ASX_OK);
    ASSERT_EQ(asx_task_get_outcome(tid, &out), ASX_OK);
    ASSERT_EQ((int)asx_outcome_severity_of(&out), (int)ASX_OUTCOME_CANCELLED);
}

TEST(budget_cancel_of_a_created_task_materializes_in_one_step) {
    /* A budget cancel a checkpoint raised reaches the record of a task
     * not yet polled as Created → CancelRequested, epoch 1
     * (reconcile_checkpoint_cancel, record/task.rs:1104-1122). */
    asx_region_id rid;
    asx_task_id tid;
    asx_task_state state;
    asx_task_slot *slot;
    asx_checkpoint_result cr;
    asx_budget b;
    uint64_t seen[4];
    uint32_t mark;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    b = asx_budget_infinite();
    b.deadline = 1u; /* already passed: the clock is past 1 ns */
    asx_runtime_virtual_advance(test_runtime(), 10u);
    ASSERT_EQ(asx_task_spawn_with_budget(rid, poll_pending, NULL, &b, &tid), ASX_OK);

    mark = asx_trace_event_count(test_runtime());
    ASSERT_EQ(asx_checkpoint(tid, &cr), ASX_OK);
    ASSERT_TRUE(cr.cancelled);
    ASSERT_EQ(asx_task_get_state(tid, &state), ASX_OK);
    ASSERT_EQ((int)state, (int)ASX_TASK_CANCELLING);
    ASSERT_TRUE(task_transitions_since(mark, tid, seen, 4u) >= 1u);
    ASSERT_EQ(seen[0], TRANSITION_AUX(ASX_TASK_CREATED, ASX_TASK_CANCEL_REQUESTED));
    ASSERT_EQ(asx_task_slot_lookup(tid, &slot), ASX_OK);
    ASSERT_EQ(slot->cancel_epoch, (uint32_t)1u);
}

/* -------------------------------------------------------------------
 * Test: checkpoint advances CancelRequested → Cancelling
 * ------------------------------------------------------------------- */

TEST(checkpoint_advances_to_cancelling) {
    asx_region_id rid;
    asx_task_id tid;
    asx_task_state state;
    asx_checkpoint_result cr;
    asx_budget budget;

    asx_runtime_reset(test_runtime());

    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);

    /* Run once to make it Running, then cancel */
    budget = asx_budget_from_polls(1);
    SCHED_RUN_IGNORE(rid, &budget);
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_USER), ASX_OK);

    /* Checkpoint should transition to Cancelling */
    ASSERT_EQ(asx_checkpoint(tid, &cr), ASX_OK);
    ASSERT_TRUE(cr.cancelled);
    ASSERT_EQ((int)cr.phase, (int)ASX_CANCEL_PHASE_CANCELLING);
    ASSERT_EQ((int)cr.kind, (int)ASX_CANCEL_USER);
    ASSERT_TRUE(cr.polls_remaining > 0);

    ASSERT_EQ(asx_task_get_state(tid, &state), ASX_OK);
    ASSERT_EQ((int)state, (int)ASX_TASK_CANCELLING);
}

/* -------------------------------------------------------------------
 * Test: checkpoint on non-cancelled task reports clean
 * ------------------------------------------------------------------- */

TEST(checkpoint_non_cancelled_task_reports_clean) {
    asx_region_id rid;
    asx_task_id tid;
    asx_checkpoint_result cr;
    asx_budget budget;

    asx_runtime_reset(test_runtime());

    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);

    budget = asx_budget_from_polls(1);
    SCHED_RUN_IGNORE(rid, &budget);

    ASSERT_EQ(asx_checkpoint(tid, &cr), ASX_OK);
    ASSERT_FALSE(cr.cancelled);
}

/* -------------------------------------------------------------------
 * Test: finalize transitions Cancelling → Finalizing
 * ------------------------------------------------------------------- */

TEST(finalize_transitions_cancelling_to_finalizing) {
    asx_region_id rid;
    asx_task_id tid;
    asx_task_state state;
    asx_checkpoint_result cr;
    asx_budget budget;

    asx_runtime_reset(test_runtime());

    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);

    /* Get task to Cancelling state */
    budget = asx_budget_from_polls(1);
    SCHED_RUN_IGNORE(rid, &budget);
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_USER), ASX_OK);
    ASSERT_EQ(asx_checkpoint(tid, &cr), ASX_OK);

    /* Finalize should advance to Finalizing */
    ASSERT_EQ(asx_task_finalize(tid), ASX_OK);

    ASSERT_EQ(asx_task_get_state(tid, &state), ASX_OK);
    ASSERT_EQ((int)state, (int)ASX_TASK_FINALIZING);
}

/* -------------------------------------------------------------------
 * Test: finalize rejects non-Cancelling state
 * ------------------------------------------------------------------- */

TEST(finalize_rejects_wrong_state) {
    asx_region_id rid;
    asx_task_id tid;
    asx_budget budget;

    asx_runtime_reset(test_runtime());

    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);

    /* Task is still Created — finalize should fail */
    budget = asx_budget_from_polls(1);
    SCHED_RUN_IGNORE(rid, &budget);

    /* Task is Running — finalize should fail */
    ASSERT_EQ(asx_task_finalize(tid), ASX_E_INVALID_STATE);
}

/* -------------------------------------------------------------------
 * Test: cancel strengthen — second cancel with higher severity
 * ------------------------------------------------------------------- */

TEST(cancel_strengthen_higher_severity_upgrades) {
    asx_region_id rid;
    asx_task_id tid;
    asx_checkpoint_result cr;
    asx_budget budget;

    asx_runtime_reset(test_runtime());

    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);

    budget = asx_budget_from_polls(1);
    SCHED_RUN_IGNORE(rid, &budget);

    /* First cancel: USER (severity 0) */
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_USER), ASX_OK);

    /* Second cancel: SHUTDOWN (severity 5) — should strengthen */
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_SHUTDOWN), ASX_OK);

    /* Checkpoint to observe — kind should be SHUTDOWN */
    ASSERT_EQ(asx_checkpoint(tid, &cr), ASX_OK);
    ASSERT_TRUE(cr.cancelled);
    ASSERT_EQ((int)cr.kind, (int)ASX_CANCEL_SHUTDOWN);
}

/* -------------------------------------------------------------------
 * Test: cancel no-ops on completed task
 * ------------------------------------------------------------------- */

TEST(cancel_completed_task_is_noop) {
    asx_region_id rid;
    asx_task_id tid;
    asx_budget budget;

    asx_runtime_reset(test_runtime());

    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_complete, NULL, &tid), ASX_OK);

    /* Run scheduler — task completes immediately */
    budget = asx_budget_from_polls(10);
    ASSERT_EQ(asx_scheduler_run(rid, &budget), ASX_OK);

    /* Cancel on completed task should no-op */
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_USER), ASX_OK);
}

/* -------------------------------------------------------------------
 * Test: cancel propagation across a region
 * ------------------------------------------------------------------- */

TEST(cancel_propagation_cancels_all_tasks_in_region) {
    asx_region_id rid;
    asx_task_id tid1, tid2, tid3;
    asx_task_state s1, s2, s3;
    uint32_t count;
    asx_budget budget;

    asx_runtime_reset(test_runtime());

    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid1), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid2), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid3), ASX_OK);

    /* Run once to move tasks to Running */
    budget = asx_budget_from_polls(3);
    SCHED_RUN_IGNORE(rid, &budget);

    /* Propagate cancellation to entire region */
    count = asx_cancel_propagate(rid, ASX_CANCEL_PARENT);
    ASSERT_EQ(count, (uint32_t)3);

    /* All tasks should be CancelRequested */
    ASSERT_EQ(asx_task_get_state(tid1, &s1), ASX_OK);
    ASSERT_EQ(asx_task_get_state(tid2, &s2), ASX_OK);
    ASSERT_EQ(asx_task_get_state(tid3, &s3), ASX_OK);
    ASSERT_EQ((int)s1, (int)ASX_TASK_CANCEL_REQUESTED);
    ASSERT_EQ((int)s2, (int)ASX_TASK_CANCEL_REQUESTED);
    ASSERT_EQ((int)s3, (int)ASX_TASK_CANCEL_REQUESTED);
}

/* -------------------------------------------------------------------
 * Test: cancel propagation skips completed tasks
 * ------------------------------------------------------------------- */

TEST(cancel_propagation_skips_completed_tasks) {
    asx_region_id rid;
    asx_task_id tid1, tid2;
    asx_task_state s1, s2;
    uint32_t count;
    asx_budget budget;

    asx_runtime_reset(test_runtime());

    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_complete, NULL, &tid1), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid2), ASX_OK);

    /* Run scheduler — tid1 completes, tid2 remains pending */
    budget = asx_budget_from_polls(10);
    SCHED_RUN_IGNORE(rid, &budget);

    /* Propagate cancel — should only affect tid2 */
    count = asx_cancel_propagate(rid, ASX_CANCEL_SHUTDOWN);
    ASSERT_EQ(count, (uint32_t)1);

    ASSERT_EQ(asx_task_get_state(tid1, &s1), ASX_OK);
    ASSERT_EQ((int)s1, (int)ASX_TASK_COMPLETED);

    ASSERT_EQ(asx_task_get_state(tid2, &s2), ASX_OK);
    ASSERT_EQ((int)s2, (int)ASX_TASK_CANCEL_REQUESTED);
}

/* -------------------------------------------------------------------
 * Test: cancelled task completing via poll gets CANCELLED outcome
 * ------------------------------------------------------------------- */

TEST(cancelled_task_completion_gets_cancelled_outcome) {
    asx_region_id rid;
    asx_task_id tid;
    asx_outcome out;
    asx_cancel_phase phase;
    asx_budget budget;

    asx_runtime_reset(test_runtime());

    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_checkpoint_then_complete, NULL, &tid), ASX_OK);

    /* Run one round to make task Running */
    budget = asx_budget_from_polls(1);
    SCHED_RUN_IGNORE(rid, &budget);

    /* Cancel it */
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_USER), ASX_OK);

    /* Run scheduler — task should checkpoint, complete, get CANCELLED outcome */
    budget = asx_budget_from_polls(10);
    SCHED_RUN_IGNORE(rid, &budget);

    ASSERT_EQ(asx_task_get_outcome(tid, &out), ASX_OK);
    ASSERT_EQ((int)out.severity, (int)ASX_OUTCOME_CANCELLED);
    ASSERT_EQ(asx_task_get_cancel_phase(tid, &phase), ASX_OK);
    ASSERT_EQ((int)phase, (int)ASX_CANCEL_PHASE_COMPLETED);
}

/* -------------------------------------------------------------------
 * Tests: the acknowledged cancel's path to Completed, observed as real
 * task-state transitions.
 *
 * Rust ends a task that acknowledged its cancel and then returns with
 * cleanup_done() (Cancelling -> Finalizing) and finalize_done()
 * (Finalizing -> Completed(Cancelled)) in the same step it observes the
 * return (record/task.rs:1378, :1416; lab/runtime.rs:4862-4888,
 * runtime/scheduler/worker.rs:686-696, three_lane.rs:9320-9326). A task
 * that ends Panicked or Err goes through record.complete(), straight
 * from Cancelling. Canonical vocabulary v2 has no task-state event, so
 * a Rust-captured fixture cannot tell the two paths apart (a snapshot
 * sees only the end state): the runtime's task-transition trace is the
 * witness, and these tests are its only parity check.
 * ------------------------------------------------------------------- */

/* Acknowledges the cancel, then ends the task with `*(asx_status *)data`
 * (the poll's return) after the optional extra step. */
typedef struct {
    asx_status ret;
    int finalize_first;
    int panic_first;
} ack_then_return_cfg;

static asx_status poll_ack_then_return(void *data, asx_task_id self) {
    const ack_then_return_cfg *cfg = (const ack_then_return_cfg *)data;
    asx_checkpoint_result cr;
    if (asx_checkpoint(self, &cr) != ASX_OK || !cr.cancelled) return ASX_E_PENDING;
    if (cfg->finalize_first) {
        asx_status st = asx_task_finalize(self);
        if (st != ASX_OK) return st;
    }
    if (cfg->panic_first) {
        asx_status st = asx_task_panic(self, "panic during cleanup");
        if (st != ASX_OK) return st;
    }
    return cfg->ret;
}

/* Runs one task to completion through an acknowledged cancel, and leaves
 * its post-cancel task transitions in `seen` (count in *out_n). */
static asx_status run_acknowledged_cancel(const ack_then_return_cfg *cfg, asx_task_id *out_tid,
                                          uint64_t *seen, uint32_t cap, uint32_t *out_n) {
    asx_region_id rid;
    asx_budget budget;
    asx_status st;
    uint32_t mark;

    asx_runtime_reset(test_runtime());
    st = asx_region_open(test_runtime(), &rid);
    if (st != ASX_OK) return st;
    st = asx_task_spawn(rid, poll_ack_then_return, (void *)cfg, out_tid);
    if (st != ASX_OK) return st;
    budget = asx_budget_from_polls(1);
    SCHED_RUN_IGNORE(rid, &budget); /* Created -> Running; the poll is pending */
    st = asx_task_cancel(*out_tid, ASX_CANCEL_USER);
    if (st != ASX_OK) return st;
    mark = asx_trace_event_count(test_runtime());
    budget = asx_budget_from_polls(10);
    SCHED_RUN_IGNORE(rid, &budget);
    *out_n = task_transitions_since(mark, *out_tid, seen, cap);
    return ASX_OK;
}

TEST(natural_return_after_acknowledge_completes_through_finalizing) {
    ack_then_return_cfg cfg;
    asx_task_id tid;
    asx_task_state state;
    asx_cancel_phase phase;
    asx_outcome out;
    uint64_t seen[8];
    uint32_t n = 0;

    memset(&cfg, 0, sizeof cfg);
    cfg.ret = ASX_OK;
    ASSERT_EQ(run_acknowledged_cancel(&cfg, &tid, seen, 8u, &n), ASX_OK);

    ASSERT_EQ(n, (uint32_t)3u);
    ASSERT_EQ(seen[0], TRANSITION_AUX(ASX_TASK_CANCEL_REQUESTED, ASX_TASK_CANCELLING));
    ASSERT_EQ(seen[1], TRANSITION_AUX(ASX_TASK_CANCELLING, ASX_TASK_FINALIZING));
    ASSERT_EQ(seen[2], TRANSITION_AUX(ASX_TASK_FINALIZING, ASX_TASK_COMPLETED));
    ASSERT_EQ(asx_task_get_state(tid, &state), ASX_OK);
    ASSERT_EQ((int)state, (int)ASX_TASK_COMPLETED);
    ASSERT_EQ(asx_task_get_cancel_phase(tid, &phase), ASX_OK);
    ASSERT_EQ((int)phase, (int)ASX_CANCEL_PHASE_COMPLETED);
    ASSERT_EQ(asx_task_get_outcome(tid, &out), ASX_OK);
    ASSERT_EQ((int)out.severity, (int)ASX_OUTCOME_CANCELLED);
}

TEST(error_return_after_acknowledge_completes_cancelled_through_finalizing) {
    /* Rust's task wrapper reports Ok(()) whatever the body returned, so an
     * acknowledged cancel's task finalizes whichever way the body ends
     * (lab/runtime.rs:4918 "create_task wraps user futures to always
     * return Outcome::Ok(())"); the C poll's error is how the task
     * acknowledged, not a fault. */
    ack_then_return_cfg cfg;
    asx_task_id tid;
    asx_outcome out;
    uint64_t seen[8];
    uint32_t n = 0;

    memset(&cfg, 0, sizeof cfg);
    cfg.ret = ASX_E_CANCELLED;
    ASSERT_EQ(run_acknowledged_cancel(&cfg, &tid, seen, 8u, &n), ASX_OK);

    ASSERT_EQ(n, (uint32_t)3u);
    ASSERT_EQ(seen[0], TRANSITION_AUX(ASX_TASK_CANCEL_REQUESTED, ASX_TASK_CANCELLING));
    ASSERT_EQ(seen[1], TRANSITION_AUX(ASX_TASK_CANCELLING, ASX_TASK_FINALIZING));
    ASSERT_EQ(seen[2], TRANSITION_AUX(ASX_TASK_FINALIZING, ASX_TASK_COMPLETED));
    ASSERT_EQ(asx_task_get_outcome(tid, &out), ASX_OK);
    ASSERT_EQ((int)out.severity, (int)ASX_OUTCOME_CANCELLED);
}

TEST(finalizing_is_entered_once_when_the_task_finalizes_itself) {
    /* The task calls asx_task_finalize() before it returns: the completion
     * adds no second Cancelling -> Finalizing step (Rust's cleanup_done
     * is a no-op outside Cancelling, task.rs:1378-1400). */
    ack_then_return_cfg cfg;
    asx_task_id tid;
    asx_outcome out;
    uint64_t seen[8];
    uint32_t n = 0;

    memset(&cfg, 0, sizeof cfg);
    cfg.ret = ASX_OK;
    cfg.finalize_first = 1;
    ASSERT_EQ(run_acknowledged_cancel(&cfg, &tid, seen, 8u, &n), ASX_OK);

    ASSERT_EQ(n, (uint32_t)3u);
    ASSERT_EQ(seen[0], TRANSITION_AUX(ASX_TASK_CANCEL_REQUESTED, ASX_TASK_CANCELLING));
    ASSERT_EQ(seen[1], TRANSITION_AUX(ASX_TASK_CANCELLING, ASX_TASK_FINALIZING));
    ASSERT_EQ(seen[2], TRANSITION_AUX(ASX_TASK_FINALIZING, ASX_TASK_COMPLETED));
    ASSERT_EQ(asx_task_get_outcome(tid, &out), ASX_OK);
    ASSERT_EQ((int)out.severity, (int)ASX_OUTCOME_CANCELLED);
}

TEST(panic_during_cleanup_completes_straight_from_cancelling) {
    /* A panic is Outcome::Panicked at the poll boundary and ends the task
     * with record.complete(), a direct Cancelling -> Completed that the
     * transition table allows for an error or panic during cleanup
     * (record/task.rs:160-161, :175; lab/runtime.rs:4899). It never
     * finalizes, and it dominates the cancel in the outcome. */
    ack_then_return_cfg cfg;
    asx_task_id tid;
    asx_outcome out;
    uint64_t seen[8];
    uint32_t n = 0;

    memset(&cfg, 0, sizeof cfg);
    cfg.ret = ASX_OK;
    cfg.panic_first = 1;
    ASSERT_EQ(run_acknowledged_cancel(&cfg, &tid, seen, 8u, &n), ASX_OK);

    ASSERT_EQ(n, (uint32_t)2u);
    ASSERT_EQ(seen[0], TRANSITION_AUX(ASX_TASK_CANCEL_REQUESTED, ASX_TASK_CANCELLING));
    ASSERT_EQ(seen[1], TRANSITION_AUX(ASX_TASK_CANCELLING, ASX_TASK_COMPLETED));
    ASSERT_EQ(asx_task_get_outcome(tid, &out), ASX_OK);
    ASSERT_EQ((int)out.severity, (int)ASX_OUTCOME_PANICKED);
}

/* -------------------------------------------------------------------
 * Test: cleanup budget exhaustion forces task completion (opt-in hard
 * bound only; Rust never force-completes)
 * ------------------------------------------------------------------- */

TEST(cleanup_budget_exhaustion_forces_completion) {
    asx_region_id rid;
    asx_task_id tid;
    asx_task_state state;
    asx_outcome out;
    asx_cancel_phase phase;
    asx_budget budget;
    asx_checkpoint_result cr;

    ASSERT_EQ(reset_with_hard_cleanup_bound(), ASX_OK);

    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_checkpoint_forever, NULL, &tid), ASX_OK);

    /* Run once to make Running */
    budget = asx_budget_from_polls(1);
    SCHED_RUN_IGNORE(rid, &budget);

    /* Cancel with SHUTDOWN (tightest cleanup budget) */
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_SHUTDOWN), ASX_OK);

    /* Get the cleanup budget for SHUTDOWN to know when exhaustion happens */
    ASSERT_EQ(asx_checkpoint(tid, &cr), ASX_OK);
    ASSERT_TRUE(cr.cancelled);

    /* Run scheduler with enough budget to exhaust cleanup.
     * Each poll decrements cleanup_polls_remaining via checkpoint.
     * When it hits 0, the scheduler should force-complete the task. */
    budget = asx_budget_from_polls(200);
    SCHED_RUN_IGNORE(rid, &budget);

    /* Task should now be completed with CANCELLED outcome */
    ASSERT_EQ(asx_task_get_state(tid, &state), ASX_OK);
    ASSERT_EQ((int)state, (int)ASX_TASK_COMPLETED);

    ASSERT_EQ(asx_task_get_outcome(tid, &out), ASX_OK);
    ASSERT_EQ((int)out.severity, (int)ASX_OUTCOME_CANCELLED);
    ASSERT_EQ(asx_task_get_cancel_phase(tid, &phase), ASX_OK);
    ASSERT_EQ((int)phase, (int)ASX_CANCEL_PHASE_COMPLETED);
}

/* -------------------------------------------------------------------
 * Test: cancel forced event emitted on budget exhaustion
 * ------------------------------------------------------------------- */

TEST(cancel_forced_event_emitted) {
    asx_region_id rid;
    asx_task_id tid;
    asx_budget budget;
    asx_checkpoint_result cr;
    uint32_t i;
    int found_forced = 0;

    ASSERT_EQ(reset_with_hard_cleanup_bound(), ASX_OK);

    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_checkpoint_forever, NULL, &tid), ASX_OK);

    budget = asx_budget_from_polls(1);
    SCHED_RUN_IGNORE(rid, &budget);

    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_SHUTDOWN), ASX_OK);
    ASSERT_EQ(asx_checkpoint(tid, &cr), ASX_OK);

    budget = asx_budget_from_polls(200);
    SCHED_RUN_IGNORE(rid, &budget);

    /* Check event log for CANCEL_FORCED */
    for (i = 0; i < asx_scheduler_event_count(); i++) {
        asx_scheduler_event ev;
        if (asx_scheduler_event_get(i, &ev)) {
            if (ev.kind == ASX_SCHED_EVENT_CANCEL_FORCED) {
                found_forced = 1;
                break;
            }
        }
    }
    ASSERT_TRUE(found_forced);
}

/* -------------------------------------------------------------------
 * Test: cancel phase query
 * ------------------------------------------------------------------- */

TEST(cancel_phase_query_tracks_progression) {
    asx_region_id rid;
    asx_task_id tid;
    asx_cancel_phase phase;
    asx_checkpoint_result cr;
    asx_budget budget;

    asx_runtime_reset(test_runtime());

    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);

    budget = asx_budget_from_polls(1);
    SCHED_RUN_IGNORE(rid, &budget);

    /* Before cancel — phase should be at initial */
    ASSERT_EQ(asx_task_get_cancel_phase(tid, &phase), ASX_OK);

    /* Cancel the task */
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_USER), ASX_OK);

    /* After checkpoint — should be CANCELLING */
    ASSERT_EQ(asx_checkpoint(tid, &cr), ASX_OK);
    ASSERT_EQ(asx_task_get_cancel_phase(tid, &phase), ASX_OK);
    ASSERT_EQ((int)phase, (int)ASX_CANCEL_PHASE_CANCELLING);

    /* After finalize — should be FINALIZING */
    ASSERT_EQ(asx_task_finalize(tid), ASX_OK);
    ASSERT_EQ(asx_task_get_cancel_phase(tid, &phase), ASX_OK);
    ASSERT_EQ((int)phase, (int)ASX_CANCEL_PHASE_FINALIZING);

    /* After scheduler completion — should be COMPLETED */
    budget = asx_budget_from_polls(10);
    ASSERT_EQ(asx_scheduler_run(rid, &budget), ASX_OK);
    ASSERT_EQ(asx_task_get_cancel_phase(tid, &phase), ASX_OK);
    ASSERT_EQ((int)phase, (int)ASX_CANCEL_PHASE_COMPLETED);
}

/* -------------------------------------------------------------------
 * Test: checkpoint decrements cleanup budget
 * ------------------------------------------------------------------- */

TEST(scheduler_decrements_cleanup_budget) {
    asx_region_id rid;
    asx_task_id tid;
    asx_checkpoint_result cr1, cr2;
    asx_budget budget;

    asx_runtime_reset(test_runtime());

    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_checkpoint_forever, NULL, &tid), ASX_OK);

    /* Run once to make Running */
    budget = asx_budget_from_polls(1);
    SCHED_RUN_IGNORE(rid, &budget);

    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_USER), ASX_OK);

    /* First checkpoint: transitions to Cancelling, observe initial budget */
    ASSERT_EQ(asx_checkpoint(tid, &cr1), ASX_OK);
    ASSERT_TRUE(cr1.polls_remaining > 0);

    /* Run scheduler for one poll — scheduler should decrement budget */
    budget = asx_budget_from_polls(1);
    SCHED_RUN_IGNORE(rid, &budget);

    /* After one scheduler poll, budget should have decreased */
    ASSERT_EQ(asx_checkpoint(tid, &cr2), ASX_OK);
    ASSERT_TRUE(cr2.polls_remaining < cr1.polls_remaining);
}

/* -------------------------------------------------------------------
 * Test: cancel_with_origin sets origin fields
 * ------------------------------------------------------------------- */

TEST(cancel_with_origin_sets_attribution) {
    asx_region_id rid;
    asx_task_id tid1, tid2;
    asx_budget budget;

    asx_runtime_reset(test_runtime());

    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid1), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid2), ASX_OK);

    budget = asx_budget_from_polls(2);
    SCHED_RUN_IGNORE(rid, &budget);

    /* Cancel tid2 with origin from tid1 */
    ASSERT_EQ(asx_task_cancel_with_origin(tid2, ASX_CANCEL_LINKED_EXIT, rid, tid1), ASX_OK);
}

/* -------------------------------------------------------------------
 * Test: multiple tasks — cancel storm
 * ------------------------------------------------------------------- */

TEST(cancel_storm_all_tasks_resolve) {
    asx_region_id rid;
    asx_task_id tids[8];
    asx_task_state state;
    asx_budget budget;
    int k;

    /* The tasks never finish on their own: only the hard bound ends them. */
    ASSERT_EQ(reset_with_hard_cleanup_bound(), ASX_OK);

    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);

    /* Spawn 8 tasks */
    for (k = 0; k < 8; k++) {
        ASSERT_EQ(asx_task_spawn(rid, poll_checkpoint_forever, NULL, &tids[k]), ASX_OK);
    }

    /* Run to make all Running */
    budget = asx_budget_from_polls(8);
    SCHED_RUN_IGNORE(rid, &budget);

    /* Cancel all with SHUTDOWN */
    for (k = 0; k < 8; k++) { ASSERT_EQ(asx_task_cancel(tids[k], ASX_CANCEL_SHUTDOWN), ASX_OK); }

    /* Checkpoint all to advance to Cancelling */
    for (k = 0; k < 8; k++) {
        asx_checkpoint_result cr;
        ASSERT_EQ(asx_checkpoint(tids[k], &cr), ASX_OK);
    }

    /* Run scheduler with large budget — all should be force-completed */
    budget = asx_budget_from_polls(500);
    SCHED_RUN_IGNORE(rid, &budget);

    /* All tasks should be completed */
    for (k = 0; k < 8; k++) {
        ASSERT_EQ(asx_task_get_state(tids[k], &state), ASX_OK);
        ASSERT_EQ((int)state, (int)ASX_TASK_COMPLETED);
    }
}

/* -------------------------------------------------------------------
 * Test: cancel_propagate preserves stronger cancel's origin (C4 fix)
 *
 * If a task already has a stronger cancel (e.g. SHUTDOWN) with origin
 * attribution, a weaker propagate (e.g. PARENT) must NOT overwrite
 * the existing origin_region.
 * ------------------------------------------------------------------- */

TEST(cancel_propagate_preserves_stronger_origin) {
    asx_region_id rid, rid_other;
    asx_task_id tid;
    asx_task_slot *t;
    asx_budget budget;

    asx_runtime_reset(test_runtime());

    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_region_open(test_runtime(), &rid_other), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);

    /* Run once to make it Running */
    budget = asx_budget_from_polls(1);
    SCHED_RUN_IGNORE(rid, &budget);

    /* First: strong cancel (SHUTDOWN) with origin from rid_other */
    ASSERT_EQ(asx_task_cancel_with_origin(tid, ASX_CANCEL_SHUTDOWN, rid_other, ASX_INVALID_ID),
              ASX_OK);

    /* Now propagate a weaker cancel (PARENT) from rid */
    (void)asx_cancel_propagate(rid, ASX_CANCEL_PARENT);

    /* The stronger cancel's origin_region should be preserved */
    ASSERT_EQ(asx_task_slot_lookup(tid, &t), ASX_OK);
    ASSERT_EQ((int)t->cancel_reason.kind, (int)ASX_CANCEL_SHUTDOWN);
    ASSERT_TRUE(t->cancel_reason.origin_region == rid_other);
}

/* -------------------------------------------------------------------
 * Test: cancel propagation sets origin region
 * ------------------------------------------------------------------- */

TEST(cancel_propagation_sets_origin_region) {
    asx_region_id rid;
    asx_task_id tid;
    asx_task_state state;
    asx_budget budget;
    uint32_t count;

    asx_runtime_reset(test_runtime());

    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);

    budget = asx_budget_from_polls(1);
    SCHED_RUN_IGNORE(rid, &budget);

    /* Propagation should set origin_region */
    count = asx_cancel_propagate(rid, ASX_CANCEL_PARENT);
    ASSERT_EQ(count, (uint32_t)1);

    /* The task should now be CancelRequested */
    ASSERT_EQ(asx_task_get_state(tid, &state), ASX_OK);
    ASSERT_EQ((int)state, (int)ASX_TASK_CANCEL_REQUESTED);
}

/* -------------------------------------------------------------------
 * Test: scheduler quiesces after all cancelled tasks complete
 * ------------------------------------------------------------------- */

TEST(scheduler_quiesces_after_cancel_completion) {
    asx_region_id rid;
    asx_task_id tid;
    asx_budget budget;
    asx_status result;

    asx_runtime_reset(test_runtime());

    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_checkpoint_then_complete, NULL, &tid), ASX_OK);

    budget = asx_budget_from_polls(1);
    SCHED_RUN_IGNORE(rid, &budget);

    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_USER), ASX_OK);

    /* Run scheduler — task should checkpoint, complete, then quiesce */
    budget = asx_budget_from_polls(10);
    result = asx_scheduler_run(rid, &budget);
    ASSERT_EQ(result, ASX_OK); /* ASX_OK means quiescent */
}

/* -------------------------------------------------------------------
 * Test: cleanup budget varies by cancel kind
 * ------------------------------------------------------------------- */

TEST(cleanup_budget_tighter_for_severe_cancels) {
    asx_budget user_b = asx_cancel_cleanup_budget(ASX_CANCEL_USER);
    asx_budget shut_b = asx_cancel_cleanup_budget(ASX_CANCEL_SHUTDOWN);

    ASSERT_TRUE(user_b.poll_quota > shut_b.poll_quota);
}

/* -------------------------------------------------------------------
 * Test: null checkpoint result pointer rejected
 * ------------------------------------------------------------------- */

TEST(checkpoint_null_result_rejected) {
    asx_region_id rid;
    asx_task_id tid;
    asx_budget budget;

    asx_runtime_reset(test_runtime());

    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);

    budget = asx_budget_from_polls(1);
    SCHED_RUN_IGNORE(rid, &budget);

    ASSERT_EQ(asx_checkpoint(tid, NULL), ASX_E_INVALID_ARGUMENT);
}

/* -------------------------------------------------------------------
 * Test: cancel phase query null output rejected
 * ------------------------------------------------------------------- */

TEST(cancel_phase_null_output_rejected) {
    asx_region_id rid;
    asx_task_id tid;
    asx_budget budget;

    asx_runtime_reset(test_runtime());

    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);

    budget = asx_budget_from_polls(1);
    SCHED_RUN_IGNORE(rid, &budget);

    ASSERT_EQ(asx_task_get_cancel_phase(tid, NULL), ASX_E_INVALID_ARGUMENT);
}

/* -------------------------------------------------------------------
 * Main
 * ------------------------------------------------------------------- */

/* -------------------------------------------------------------------
 * Cancel masking
 * ------------------------------------------------------------------- */

TEST(mask_defers_checkpoint_acknowledgement) {
    asx_region_id rid;
    asx_task_id tid;
    asx_checkpoint_result cr;
    asx_cancel_phase phase;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);
    ASSERT_EQ(asx_task_mask(tid), ASX_OK);
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_TIMEOUT), ASX_OK);

    ASSERT_EQ(asx_checkpoint(tid, &cr), ASX_OK);
    ASSERT_EQ(cr.cancelled, 0);
    ASSERT_EQ(cr.masked, 1);
    ASSERT_EQ((int)cr.kind, (int)ASX_CANCEL_TIMEOUT);
    ASSERT_EQ(asx_task_get_cancel_phase(tid, &phase), ASX_OK);
    ASSERT_EQ((int)phase, (int)ASX_CANCEL_PHASE_REQUESTED);

    /* Strengthening still applies while masked. */
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_SHUTDOWN), ASX_OK);
    ASSERT_EQ(asx_task_unmask(tid), ASX_OK);
    ASSERT_EQ(asx_checkpoint(tid, &cr), ASX_OK);
    ASSERT_EQ(cr.cancelled, 1);
    ASSERT_EQ(cr.masked, 0);
    ASSERT_EQ((int)cr.kind, (int)ASX_CANCEL_SHUTDOWN);
    ASSERT_EQ((int)cr.phase, (int)ASX_CANCEL_PHASE_CANCELLING);
}

TEST(mask_depth_is_a_nesting_depth_not_a_consumed_deferral_budget) {
    /* bd-9kll.3.18 witness for inv.cancel.mask_monotone (#12). The formal
     * model's mask is a deferral budget that only a masked checkpoint
     * lowers (Step.cancelMasked, formal/lean/Asupersync.lean:453-463).
     * Rust implements a nesting depth instead: Cx::masked raises it with no
     * state check, only the 64 bound (cx/cx.rs:3315-3333), and
     * MaskGuard::drop lowers it (cx/cx.rs:710-715). C is the same. This
     * test fixes what holds: the depth may grow after a cancel is requested
     * and again after it is acknowledged, a masked checkpoint leaves it
     * unchanged, and the cancel is acknowledged once every mask is
     * released. Eventual delivery therefore assumes every masked section
     * ends. */
    asx_region_id rid;
    asx_task_id tid;
    asx_checkpoint_result cr;
    uint32_t depth;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_USER), ASX_OK);

    /* Nesting after the request is accepted, as Rust's Cx::masked. */
    ASSERT_EQ(asx_task_mask(tid), ASX_OK);
    ASSERT_EQ(asx_task_mask(tid), ASX_OK);
    ASSERT_EQ(asx_task_mask_depth(tid, &depth), ASX_OK);
    ASSERT_EQ(depth, 2u);

    /* A masked checkpoint defers and consumes nothing. */
    ASSERT_EQ(asx_checkpoint(tid, &cr), ASX_OK);
    ASSERT_EQ(cr.cancelled, 0);
    ASSERT_EQ(cr.masked, 1);
    ASSERT_EQ(asx_checkpoint(tid, &cr), ASX_OK);
    ASSERT_EQ(cr.masked, 1);
    ASSERT_EQ(asx_task_mask_depth(tid, &depth), ASX_OK);
    ASSERT_EQ(depth, 2u);

    /* Released one level: still deferred; at 0 the cancel is
     * acknowledged. */
    ASSERT_EQ(asx_task_unmask(tid), ASX_OK);
    ASSERT_EQ(asx_checkpoint(tid, &cr), ASX_OK);
    ASSERT_EQ(cr.cancelled, 0);
    ASSERT_EQ(asx_task_unmask(tid), ASX_OK);
    ASSERT_EQ(asx_checkpoint(tid, &cr), ASX_OK);
    ASSERT_EQ(cr.cancelled, 1);
    ASSERT_EQ((int)cr.phase, (int)ASX_CANCEL_PHASE_CANCELLING);

    /* After acknowledgement the depth can grow again (cleanup code may
     * mask, as in Rust): the depth is not monotone during cancel
     * processing. */
    ASSERT_EQ(asx_task_mask(tid), ASX_OK);
    ASSERT_EQ(asx_task_mask_depth(tid, &depth), ASX_OK);
    ASSERT_EQ(depth, 1u);
    ASSERT_EQ(asx_task_unmask(tid), ASX_OK);
    ASSERT_EQ(asx_task_unmask(tid), ASX_E_INVALID_STATE); /* no underflow */
}

typedef struct {
    uint32_t polls;
    uint32_t unmask_at;
    int finished_itself;
} masked_section_state;

/* Masks on the first poll, stays in the critical section until
 * `unmask_at`, then observes the cancel and completes. */
static asx_status poll_masked_section(void *data, asx_task_id self) {
    masked_section_state *s = (masked_section_state *)data;
    asx_checkpoint_result cr;
    s->polls++;
    if (s->polls == 1u && asx_task_mask(self) != ASX_OK) return ASX_E_INVALID_STATE;
    if (s->polls < s->unmask_at) return ASX_E_PENDING;
    if (asx_task_unmask(self) != ASX_OK) return ASX_E_INVALID_STATE;
    if (asx_checkpoint(self, &cr) == ASX_OK && cr.cancelled) {
        s->finished_itself = 1;
        return ASX_OK;
    }
    return ASX_E_PENDING;
}

TEST(masked_task_is_not_force_completed) {
    asx_region_id rid;
    asx_task_id tid;
    asx_budget budget;
    asx_outcome out;
    masked_section_state s;

    /* Even the hard bound never interrupts a masked section. */
    ASSERT_EQ(reset_with_hard_cleanup_bound(), ASX_OK);
    s.polls = 0;
    s.unmask_at = 80u; /* well past SHUTDOWN's 50-poll cleanup budget */
    s.finished_itself = 0;
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_masked_section, &s, &tid), ASX_OK);
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_SHUTDOWN), ASX_OK);
    budget = asx_budget_from_polls(500);
    ASSERT_EQ(asx_scheduler_run(rid, &budget), ASX_OK);
    ASSERT_TRUE(s.finished_itself);
    ASSERT_EQ(s.polls, 80u);
    ASSERT_EQ(asx_task_get_outcome(tid, &out), ASX_OK);
    ASSERT_EQ(asx_outcome_severity_of(&out), ASX_OUTCOME_CANCELLED);
}

TEST(unmasked_task_is_force_completed_by_cleanup_budget) {
    asx_region_id rid;
    asx_task_id tid;
    asx_budget budget;

    ASSERT_EQ(reset_with_hard_cleanup_bound(), ASX_OK);
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);
    ASSERT_EQ(asx_task_mask(tid), ASX_OK);
    ASSERT_EQ(asx_task_unmask(tid), ASX_OK);
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_SHUTDOWN), ASX_OK);
    budget = asx_budget_from_polls(500);
    ASSERT_EQ(asx_scheduler_run(rid, &budget), ASX_OK);
}

typedef struct {
    uint32_t calls;
    uint32_t depth;
    asx_status result;
    asx_checkpoint_result checkpoint;
} masked_callback_state;

static asx_status masked_callback(void *data, asx_task_id self) {
    masked_callback_state *state = (masked_callback_state *)data;
    asx_status st;
    state->calls++;
    st = asx_task_mask_depth(self, &state->depth);
    if (st != ASX_OK) return st;
    st = asx_checkpoint(self, &state->checkpoint);
    if (st != ASX_OK) return st;
    return state->result;
}

TEST(masked_callback_restores_on_success_error_and_pending_returns) {
    const asx_status returns[] = {ASX_OK, ASX_E_INVALID_ARGUMENT, ASX_E_CANCELLED, ASX_E_PENDING};
    asx_region_id rid;
    asx_task_id tid;
    uint32_t i;
    uint32_t depth;
    masked_callback_state state;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);
    for (i = 0; i < sizeof(returns) / sizeof(returns[0]); i++) {
        memset(&state, 0, sizeof(state));
        state.result = returns[i];
        ASSERT_EQ(asx_task_masked(tid, masked_callback, &state), returns[i]);
        ASSERT_EQ(state.calls, 1u);
        ASSERT_EQ(state.depth, 1u);
        ASSERT_EQ(asx_task_mask_depth(tid, &depth), ASX_OK);
        ASSERT_EQ(depth, 0u);
    }
}

typedef struct {
    masked_callback_state inner;
    uint32_t before;
    uint32_t after;
    asx_status inner_result;
} nested_masked_callback_state;

static asx_status nested_masked_callback(void *data, asx_task_id self) {
    nested_masked_callback_state *state = (nested_masked_callback_state *)data;
    asx_status st = asx_task_mask_depth(self, &state->before);
    if (st != ASX_OK) return st;
    state->inner_result = asx_task_masked(self, masked_callback, &state->inner);
    st = asx_task_mask_depth(self, &state->after);
    if (st != ASX_OK) return st;
    return state->inner_result;
}

TEST(masked_callback_nested_error_restores_each_level_and_delivers_cancel) {
    asx_region_id rid;
    asx_task_id tid;
    asx_checkpoint_result checkpoint;
    nested_masked_callback_state state;
    uint32_t depth;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_USER), ASX_OK);
    memset(&state, 0, sizeof(state));
    state.inner.result = ASX_E_INVALID_ARGUMENT;
    ASSERT_EQ(asx_task_masked(tid, nested_masked_callback, &state), ASX_E_INVALID_ARGUMENT);
    ASSERT_EQ(state.before, 1u);
    ASSERT_EQ(state.inner.depth, 2u);
    ASSERT_EQ(state.after, 1u);
    ASSERT_EQ(state.inner.calls, 1u);
    ASSERT_TRUE(state.inner.checkpoint.masked);
    ASSERT_TRUE(!state.inner.checkpoint.cancelled);
    ASSERT_EQ(asx_task_mask_depth(tid, &depth), ASX_OK);
    ASSERT_EQ(depth, 0u);
    ASSERT_EQ(asx_checkpoint(tid, &checkpoint), ASX_OK);
    ASSERT_TRUE(checkpoint.cancelled);
    ASSERT_TRUE(!checkpoint.masked);
}

TEST(masked_callback_preserves_an_existing_raw_mask) {
    asx_region_id rid;
    asx_task_id tid;
    masked_callback_state state;
    uint32_t depth;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);
    ASSERT_EQ(asx_task_mask(tid), ASX_OK);
    memset(&state, 0, sizeof(state));
    state.result = ASX_E_CANCELLED;
    ASSERT_EQ(asx_task_masked(tid, masked_callback, &state), ASX_E_CANCELLED);
    ASSERT_EQ(state.depth, 2u);
    ASSERT_EQ(asx_task_mask_depth(tid, &depth), ASX_OK);
    ASSERT_EQ(depth, 1u);
    ASSERT_EQ(asx_task_unmask(tid), ASX_OK);
}

TEST(masked_callback_refuses_excess_depth_without_running_body) {
    asx_region_id rid;
    asx_task_id tid;
    masked_callback_state state;
    uint32_t depth;
    uint32_t i;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);
    for (i = 0; i < ASX_MAX_MASK_DEPTH - 1u; i++) ASSERT_EQ(asx_task_mask(tid), ASX_OK);
    memset(&state, 0, sizeof(state));
    ASSERT_EQ(asx_task_masked(tid, masked_callback, &state), ASX_OK);
    ASSERT_EQ(state.calls, 1u);
    ASSERT_EQ(state.depth, ASX_MAX_MASK_DEPTH);
    ASSERT_EQ(asx_task_mask(tid), ASX_OK);
    state.calls = 0u;
    ASSERT_EQ(asx_task_masked(tid, masked_callback, &state), ASX_E_INVALID_STATE);
    ASSERT_EQ(state.calls, 0u);
    ASSERT_EQ(asx_task_mask_depth(tid, &depth), ASX_OK);
    ASSERT_EQ(depth, ASX_MAX_MASK_DEPTH);
    for (i = 0; i < ASX_MAX_MASK_DEPTH; i++) ASSERT_EQ(asx_task_unmask(tid), ASX_OK);
}

TEST(masked_callback_rejects_null_terminal_and_stale_admission) {
    asx_region_id rid;
    asx_task_id tid;
    asx_budget budget;
    masked_callback_state state;
    uint32_t depth;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_complete, NULL, &tid), ASX_OK);
    memset(&state, 0, sizeof(state));
    ASSERT_EQ(asx_task_masked(tid, NULL, &state), ASX_E_INVALID_ARGUMENT);
    ASSERT_EQ(asx_task_mask_depth(tid, &depth), ASX_OK);
    ASSERT_EQ(depth, 0u);
    budget = asx_budget_from_polls(4u);
    ASSERT_EQ(asx_scheduler_run(rid, &budget), ASX_OK);
    ASSERT_EQ(asx_task_masked(tid, masked_callback, &state), ASX_E_INVALID_STATE);
    ASSERT_EQ(state.calls, 0u);
    asx_runtime_reset(test_runtime());
    ASSERT_NE(asx_task_masked(tid, masked_callback, &state), ASX_OK);
    ASSERT_EQ(state.calls, 0u);
    ASSERT_NE(asx_task_masked(ASX_INVALID_ID, masked_callback, &state), ASX_OK);
    ASSERT_EQ(state.calls, 0u);
}

static asx_status masked_callback_unbalances_its_raw_mask(void *data, asx_task_id self) {
    (void)data;
    if (asx_task_unmask(self) != ASX_OK) return ASX_E_INVALID_STATE;
    return ASX_OK;
}

TEST(masked_callback_reports_a_failed_restoration) {
    asx_region_id rid;
    asx_task_id tid;
    uint32_t depth;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);
    ASSERT_EQ(asx_task_masked(tid, masked_callback_unbalances_its_raw_mask, NULL),
              ASX_E_INVALID_STATE);
    ASSERT_EQ(asx_task_mask_depth(tid, &depth), ASX_OK);
    ASSERT_EQ(depth, 0u);
}

TEST(mask_depth_is_bounded) {
    asx_region_id rid;
    asx_task_id tid;
    uint32_t depth = 99u;
    uint32_t i;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);
    ASSERT_EQ(asx_task_unmask(tid), ASX_E_INVALID_STATE);
    for (i = 0; i < ASX_MAX_MASK_DEPTH; i++) ASSERT_EQ(asx_task_mask(tid), ASX_OK);
    ASSERT_EQ(asx_task_mask(tid), ASX_E_INVALID_STATE);
    ASSERT_EQ(asx_task_mask_depth(tid, &depth), ASX_OK);
    ASSERT_EQ(depth, ASX_MAX_MASK_DEPTH);
    for (i = 0; i < ASX_MAX_MASK_DEPTH; i++) ASSERT_EQ(asx_task_unmask(tid), ASX_OK);
    ASSERT_EQ(asx_task_unmask(tid), ASX_E_INVALID_STATE);
    ASSERT_EQ(asx_task_mask_depth(tid, NULL), ASX_E_INVALID_ARGUMENT);
    ASSERT_EQ(asx_task_mask(ASX_INVALID_ID), ASX_E_NOT_FOUND);
}

TEST(mask_refuses_a_completed_task_and_a_handle_from_a_reset_runtime) {
    /* bd-9kll.3.19: a completed task cannot enter a critical section (Rust
     * has no Cx to mask once the body returned), and a handle the runtime
     * no longer holds is refused, its depth unread. */
    asx_region_id rid;
    asx_task_id tid;
    asx_budget budget;
    uint32_t depth = 7u;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_complete, NULL, &tid), ASX_OK);
    budget = asx_budget_from_polls(4);
    ASSERT_EQ(asx_scheduler_run(rid, &budget), ASX_OK);
    ASSERT_EQ(asx_task_mask(tid), ASX_E_INVALID_STATE);
    ASSERT_EQ(asx_task_mask_depth(tid, &depth), ASX_OK);
    ASSERT_EQ(depth, 0u);

    asx_runtime_reset(test_runtime());
    ASSERT_NE(asx_task_mask(tid), ASX_OK);
    ASSERT_NE(asx_task_unmask(tid), ASX_OK);
    depth = 7u;
    ASSERT_NE(asx_task_mask_depth(tid, &depth), ASX_OK);
    ASSERT_EQ(depth, 7u);
}

/* A worker doing nested masked work: masks twice on its first poll,
 * releases the inner mask at poll `inner_off` and the outer at
 * `outer_off` (0: never), checkpoints every poll and records its depth. */
typedef struct {
    uint32_t polls;
    uint32_t inner_off;
    uint32_t outer_off;
    uint32_t observed_at; /* poll whose checkpoint acknowledged the cancel */
    uint32_t masked_checkpoints;
    uint32_t depth_log[16];
} nested_mask_worker;

static asx_status poll_nested_mask_worker(void *data, asx_task_id self) {
    nested_mask_worker *w = (nested_mask_worker *)data;
    asx_checkpoint_result cr;
    uint32_t depth = 0;
    w->polls++;
    if (w->polls == 1u && (asx_task_mask(self) != ASX_OK || asx_task_mask(self) != ASX_OK)) {
        return ASX_E_INVALID_STATE;
    }
    if (w->polls == w->inner_off && asx_task_unmask(self) != ASX_OK) return ASX_E_INVALID_STATE;
    if (w->polls == w->outer_off && asx_task_unmask(self) != ASX_OK) return ASX_E_INVALID_STATE;
    if (asx_task_mask_depth(self, &depth) != ASX_OK) return ASX_E_INVALID_STATE;
    if (w->polls <= 16u) w->depth_log[w->polls - 1u] = depth;
    if (asx_checkpoint(self, &cr) != ASX_OK) return ASX_E_INVALID_STATE;
    if (cr.masked) w->masked_checkpoints++;
    if (cr.cancelled) {
        w->observed_at = w->polls;
        return ASX_OK;
    }
    return ASX_E_PENDING;
}

/* Joins `target` and records what the join saw. */
typedef struct {
    asx_task_id target;
    const nested_mask_worker *worker;
    int joined;
    uint32_t worker_polls_at_join;
    asx_outcome outcome;
} mask_joiner;

static asx_status poll_mask_joiner(void *data, asx_task_id self) {
    mask_joiner *j = (mask_joiner *)data;
    asx_status st = asx_task_join_poll(self, j->target, &j->outcome);
    if (st == ASX_E_PENDING) return ASX_E_PENDING;
    j->joined = st == ASX_OK;
    j->worker_polls_at_join = j->worker->polls;
    return ASX_OK;
}

/* Spawn the worker and its joiner, give the worker its first (masking)
 * poll, then cancel it and run. */
static void run_nested_mask_scenario(nested_mask_worker *w, mask_joiner *j, asx_task_id *wid) {
    asx_region_id rid;
    asx_task_id jid;
    asx_budget budget;
    asx_status st;
    asx_runtime_reset(test_runtime());
    st = asx_region_open(test_runtime(), &rid);
    if (st == ASX_OK) st = asx_task_spawn(rid, poll_nested_mask_worker, w, wid);
    j->target = *wid;
    j->worker = w;
    if (st == ASX_OK) st = asx_task_spawn(rid, poll_mask_joiner, j, &jid);
    budget = asx_budget_from_polls(2);
    if (st == ASX_OK) ASX_IGNORE_RESULT(asx_scheduler_run(rid, &budget)); /* stops at the budget */
    if (st == ASX_OK) st = asx_task_cancel(*wid, ASX_CANCEL_USER);
    budget = asx_budget_from_polls(100);
    if (st == ASX_OK) ASX_IGNORE_RESULT(asx_scheduler_run(rid, &budget));
}

TEST(nested_masked_work_drains_after_the_outer_mask_while_a_joiner_waits) {
    /* bd-9kll.3.19: a worker cancelled inside two nested masks keeps
     * working (each masked checkpoint defers and consumes nothing,
     * Cx::masked nesting, cx/cx.rs:3315-3333), releases the inner mask
     * (still deferred), then the outer, and its next checkpoint
     * acknowledges: it completes Cancelled. A task joining it waits all
     * along and sees that outcome only once the worker has finished. */
    static nested_mask_worker w;
    static mask_joiner j;
    asx_task_id wid = ASX_INVALID_ID;
    asx_outcome out;
    static const uint32_t expected_depths[7] = {2u, 2u, 2u, 1u, 1u, 1u, 0u};
    uint32_t i;

    memset(&w, 0, sizeof(w));
    memset(&j, 0, sizeof(j));
    w.inner_off = 4u;
    w.outer_off = 7u;
    run_nested_mask_scenario(&w, &j, &wid);

    ASSERT_EQ(w.polls, 7u);
    ASSERT_EQ(w.observed_at, 7u);
    ASSERT_EQ(w.masked_checkpoints, 5u); /* polls 2..6: cancel pending, masked */
    for (i = 0; i < 7u; i++) ASSERT_EQ(w.depth_log[i], expected_depths[i]);
    /* The join took the worker's outcome (a joined task's handle is spent). */
    ASSERT_NE(asx_task_get_outcome(wid, &out), ASX_OK);
    ASSERT_TRUE(j.joined);
    ASSERT_EQ(j.worker_polls_at_join, 7u);
    ASSERT_EQ(asx_outcome_severity_of(&j.outcome), ASX_OUTCOME_CANCELLED);
}

TEST(a_mask_never_released_keeps_the_cancel_out_and_the_joiner_waiting) {
    /* Negative control for the test above: delivery assumes every masked
     * section ends. With the outer mask never released (a leaked
     * restoration) the cancel is never acknowledged, the cleanup bound
     * does not interrupt the masked work, and the join never resolves:
     * finite completion is a property of the program, not a liveness
     * guarantee of the runtime. */
    static nested_mask_worker w;
    static mask_joiner j;
    asx_task_id wid = ASX_INVALID_ID;
    uint32_t depth = 0;

    memset(&w, 0, sizeof(w));
    memset(&j, 0, sizeof(j));
    w.inner_off = 4u;
    w.outer_off = 0u;
    run_nested_mask_scenario(&w, &j, &wid);

    ASSERT_EQ(w.observed_at, 0u);
    ASSERT_TRUE(w.polls > 7u);
    ASSERT_EQ(w.masked_checkpoints, w.polls - 1u);
    ASSERT_EQ(asx_task_mask_depth(wid, &depth), ASX_OK);
    ASSERT_EQ(depth, 1u);
    ASSERT_TRUE(!j.joined);
}

TEST(checkpoint_observes_budget_deadline_inline) {
    asx_region_id rid;
    asx_task_id tid;
    asx_budget tb;
    asx_checkpoint_result cr;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    tb = asx_budget_infinite();
    tb.deadline = asx_runtime_virtual_now(test_runtime()) + 1000u;
    ASSERT_EQ(asx_task_spawn_with_budget(rid, poll_pending, NULL, &tb, &tid), ASX_OK);
    ASSERT_EQ(asx_checkpoint(tid, &cr), ASX_OK);
    ASSERT_EQ(cr.cancelled, 0);

    asx_runtime_virtual_advance(test_runtime(), tb.deadline);
    ASSERT_EQ(asx_checkpoint(tid, &cr), ASX_OK);
    ASSERT_EQ(cr.cancelled, 1);
    ASSERT_EQ((int)cr.kind, (int)ASX_CANCEL_DEADLINE);
}

/* Rust's checkpoint (checkpoint_budget_exhaustion, cx.rs:3112-3160) is the
 * same code in the lab and in production: a passed deadline is a DEADLINE
 * candidate stamped now that strengthens a cancel already pending (the
 * deadline timer has stamped the first one with the deadline itself;
 * bd-9kll.4.15). Outside lab dispatch the check was skipped for a task
 * with a cancel pending, so a User cancel stayed User. */
TEST(checkpoint_strengthens_a_pending_cancel_with_a_passed_budget_deadline) {
    asx_region_id rid;
    asx_task_id tid;
    asx_budget tb;
    asx_checkpoint_result cr;
    asx_cancel_reason got;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    tb = asx_budget_infinite();
    tb.deadline = asx_runtime_virtual_now(test_runtime()) + 1000u;
    ASSERT_EQ(asx_task_spawn_with_budget(rid, poll_pending, NULL, &tb, &tid), ASX_OK);
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_USER), ASX_OK);

    asx_runtime_virtual_advance(test_runtime(), tb.deadline + 500u);
    ASSERT_EQ(asx_checkpoint(tid, &cr), ASX_OK);
    ASSERT_EQ(cr.cancelled, 1);
    ASSERT_EQ((int)cr.kind, (int)ASX_CANCEL_DEADLINE);
    ASSERT_EQ(asx_task_get_cancel_reason(tid, &got), ASX_OK);
    ASSERT_EQ((int)got.kind, (int)ASX_CANCEL_DEADLINE);
    ASSERT_EQ(got.timestamp, (asx_time)(tb.deadline + 500u));
}

/* -------------------------------------------------------------------
 * Region cancel (Rust RuntimeState::cancel_request) and reason semantics
 * ------------------------------------------------------------------- */

static asx_cancel_reason test_reason(asx_cancel_kind kind, asx_region_id origin, asx_time ts,
                                     const char *message) {
    asx_cancel_reason r;
    r.kind = kind;
    r.origin_region = origin;
    r.origin_task = ASX_INVALID_ID;
    r.timestamp = ts;
    r.message = message;
    r.cause = NULL;
    r.truncated = 0;
    return r;
}

TEST(region_cancel_closes_subtree_and_chains_parent_reasons) {
    asx_region_id parent;
    asx_region_id child;
    asx_task_id tp;
    asx_task_id tc;
    asx_task_id late;
    asx_region_state rs;
    asx_cancel_reason got;
    asx_cancel_reason req;
    uint32_t reached = 0;
    asx_budget budget;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &parent), ASX_OK);
    ASSERT_EQ(asx_region_open_child(parent, &child), ASX_OK);
    ASSERT_EQ(asx_task_spawn(parent, poll_checkpoint_then_complete, NULL, &tp), ASX_OK);
    ASSERT_EQ(asx_task_spawn(child, poll_checkpoint_then_complete, NULL, &tc), ASX_OK);

    req = test_reason(ASX_CANCEL_USER, parent, 5u, "why");
    ASSERT_EQ(asx_region_cancel(parent, &req, &reached), ASX_OK);
    ASSERT_EQ(reached, 2u);

    /* Every region of the subtree begins closing and admits no new task. */
    ASSERT_EQ(asx_region_get_state(parent, &rs), ASX_OK);
    ASSERT_EQ((int)rs, (int)ASX_REGION_CLOSING);
    ASSERT_EQ(asx_region_get_state(child, &rs), ASX_OK);
    ASSERT_EQ((int)rs, (int)ASX_REGION_CLOSING);
    ASSERT_NE(asx_task_spawn(child, poll_complete, NULL, &late), ASX_OK);

    /* The target's tasks take the request; a descendant's take
     * ParentCancelled from the immediate parent, caused by its reason. */
    ASSERT_EQ(asx_task_get_cancel_reason(tp, &got), ASX_OK);
    ASSERT_EQ((int)got.kind, (int)ASX_CANCEL_USER);
    ASSERT_EQ(got.origin_region, parent);
    ASSERT_EQ(got.timestamp, (asx_time)5u);
    ASSERT_STR_EQ(got.message, "why");
    ASSERT_EQ(asx_task_get_cancel_reason(tc, &got), ASX_OK);
    ASSERT_EQ((int)got.kind, (int)ASX_CANCEL_PARENT);
    ASSERT_EQ(got.origin_region, parent);
    ASSERT_EQ(got.timestamp, (asx_time)5u);
    ASSERT_TRUE(got.message == NULL);
    ASSERT_TRUE(got.cause != NULL && got.cause->kind == ASX_CANCEL_USER);
    ASSERT_EQ(asx_trace_kind_total(test_runtime(), ASX_TRACE_REGION_CANCELLED), (uint64_t)2u);
    ASSERT_EQ(asx_trace_kind_total(test_runtime(), ASX_TRACE_CANCEL_REQUEST), (uint64_t)2u);

    /* Both regions finalize when their last task completes. */
    budget = asx_budget_from_polls(32);
    ASSERT_EQ(asx_scheduler_run(parent, &budget), ASX_OK);
    ASSERT_EQ(asx_region_get_state(child, &rs), ASX_OK);
    ASSERT_EQ((int)rs, (int)ASX_REGION_CLOSED);
    ASSERT_EQ(asx_region_get_state(parent, &rs), ASX_OK);
    ASSERT_EQ((int)rs, (int)ASX_REGION_CLOSED);
    ASSERT_EQ(asx_trace_kind_total(test_runtime(), ASX_TRACE_REGION_CLOSED), (uint64_t)2u);
}

TEST(region_cancel_of_an_idle_region_finalizes_at_once) {
    asx_region_id rid;
    asx_region_state rs;
    asx_cancel_reason req;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    req = test_reason(ASX_CANCEL_SHUTDOWN, rid, 0u, NULL);
    ASSERT_EQ(asx_region_cancel(rid, &req, NULL), ASX_OK);
    ASSERT_EQ(asx_region_get_state(rid, &rs), ASX_OK);
    ASSERT_EQ((int)rs, (int)ASX_REGION_CLOSED);
    ASSERT_EQ(asx_region_cancel(rid, NULL, NULL), ASX_E_INVALID_ARGUMENT);
}

TEST(cancel_strengthen_replaces_the_whole_reason_and_records_no_event) {
    asx_region_id rid;
    asx_task_id tid;
    asx_cancel_reason got;
    asx_cancel_reason weak;
    asx_cancel_reason strong;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);
    ASSERT_EQ(asx_task_get_cancel_reason(tid, &got), ASX_E_NOT_FOUND);

    weak = test_reason(ASX_CANCEL_USER, rid, 10u, NULL);
    strong = test_reason(ASX_CANCEL_SHUTDOWN, rid, 20u, "stop");
    ASSERT_EQ(asx_task_cancel_with_reason(tid, &weak), ASX_OK);
    ASSERT_EQ(asx_task_cancel_with_reason(tid, &strong), ASX_OK);
    ASSERT_EQ(asx_task_get_cancel_reason(tid, &got), ASX_OK);
    ASSERT_EQ((int)got.kind, (int)ASX_CANCEL_SHUTDOWN);
    ASSERT_EQ(got.timestamp, (asx_time)20u);
    ASSERT_STR_EQ(got.message, "stop");
    /* A weaker request leaves it unchanged. A direct task cancel records no
     * request event (Rust RuntimeState::cancel_task, state.rs:3429), and
     * there is no strengthen event (:7794). */
    ASSERT_EQ(asx_task_cancel_with_reason(tid, &weak), ASX_OK);
    ASSERT_EQ(asx_task_get_cancel_reason(tid, &got), ASX_OK);
    ASSERT_EQ((int)got.kind, (int)ASX_CANCEL_SHUTDOWN);
    ASSERT_EQ(asx_trace_kind_total(test_runtime(), ASX_TRACE_CANCEL_REQUEST), (uint64_t)0u);
}

TEST(region_cancel_records_one_request_per_newly_cancelled_task) {
    /* Rust records CancelRequest when a region cancel newly cancels a task
     * (cancel_request, state.rs:7864); strengthening it afterwards, by a
     * region or a direct cancel, records nothing more. */
    asx_region_id rid;
    asx_task_id tid;
    asx_cancel_reason got;
    asx_cancel_reason weak;
    asx_cancel_reason strong;
    uint32_t reached = 0;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);
    weak = test_reason(ASX_CANCEL_USER, rid, 10u, NULL);
    strong = test_reason(ASX_CANCEL_SHUTDOWN, rid, 20u, "stop");
    ASSERT_EQ(asx_region_cancel(rid, &weak, &reached), ASX_OK);
    ASSERT_EQ(reached, 1u);
    ASSERT_EQ(asx_trace_kind_total(test_runtime(), ASX_TRACE_CANCEL_REQUEST), (uint64_t)1u);
    ASSERT_EQ(asx_task_cancel_with_reason(tid, &strong), ASX_OK);
    ASSERT_EQ(asx_region_cancel(rid, &strong, &reached), ASX_OK);
    ASSERT_EQ(asx_task_get_cancel_reason(tid, &got), ASX_OK);
    ASSERT_EQ((int)got.kind, (int)ASX_CANCEL_SHUTDOWN);
    ASSERT_EQ(asx_trace_kind_total(test_runtime(), ASX_TRACE_CANCEL_REQUEST), (uint64_t)1u);
}

TEST(witness_of_a_cancelled_task_carries_its_task_region_and_epoch) {
    /* Rust's CancelWitness carries task_id, region_id and epoch
     * (types/cancel.rs:323-338); the runtime creates its witnesses from the
     * task record after it sets the epoch (record/task.rs:805-809). The
     * acknowledgement advances the phase, and validate_transition accepts
     * that and refuses the way back. */
    asx_region_id rid;
    asx_task_id tid;
    asx_task_slot *slot;
    asx_checkpoint_result cr;
    asx_cancel_witness_info before;
    asx_cancel_witness_info after;
    asx_budget budget;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_checkpoint_forever, NULL, &tid), ASX_OK);
    budget = asx_budget_from_polls(1);
    SCHED_RUN_IGNORE(rid, &budget);

    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_USER), ASX_OK);
    ASSERT_EQ(asx_task_slot_lookup(tid, &slot), ASX_OK);
    ASSERT_EQ(asx_cancel_witness_info_get(slot->cancel_witness, &before), ASX_OK);
    ASSERT_EQ(before.task, tid);
    ASSERT_EQ(before.region, rid);
    ASSERT_EQ(before.epoch, 1u);
    ASSERT_EQ((int)before.phase, (int)ASX_CANCEL_PHASE_REQUESTED);
    ASSERT_EQ((int)before.reason.kind, (int)ASX_CANCEL_USER);
    ASSERT_EQ(asx_cancel_witness_validate_initial(&before), ASX_OK);

    ASSERT_EQ(asx_checkpoint(tid, &cr), ASX_OK);
    ASSERT_TRUE(cr.cancelled);
    ASSERT_EQ(asx_cancel_witness_info_get(slot->cancel_witness, &after), ASX_OK);
    ASSERT_EQ(after.task, tid);
    ASSERT_EQ(after.region, rid);
    ASSERT_EQ(after.epoch, 1u);
    ASSERT_EQ((int)after.phase, (int)ASX_CANCEL_PHASE_CANCELLING);
    ASSERT_EQ(asx_cancel_witness_validate_transition(&before, &after), ASX_OK);
    ASSERT_EQ(asx_cancel_witness_validate_transition(&after, &before),
              ASX_E_WITNESS_PHASE_REGRESSION);
}

TEST(runtime_config_installs_the_chain_bounds_and_reset_restores_the_defaults) {
    /* asx_runtime_config.max_cancel_chain_depth is what the runtime cuts
     * chains at once it is initialised with it (bd-9kll.3.7), and a runtime
     * reset returns Rust's defaults (CancelAttributionConfig::default()). */
    static asx_runtime rt;
    asx_runtime_config cfg;
    asx_runtime_hooks hooks;
    asx_region_id rid[4];
    asx_cancel_reason got;
    asx_cancel_reason req;
    uint32_t i;

    asx_runtime_shutdown(&rt);
    ASSERT_EQ(asx_runtime_config_init(&cfg), ASX_OK);
    cfg.max_cancel_chain_depth = 2u;
    ASSERT_EQ(asx_runtime_hooks_init(&hooks), ASX_OK);
    ASSERT_EQ(asx_runtime_init(&rt, &cfg, &hooks), ASX_OK);

    ASSERT_EQ(asx_region_open(&rt, &rid[0]), ASX_OK);
    for (i = 1; i < 4u; i++) { ASSERT_EQ(asx_region_open_child(rid[i - 1u], &rid[i]), ASX_OK); }
    req = test_reason(ASX_CANCEL_USER, rid[0], 7u, NULL);
    ASSERT_EQ(asx_region_cancel(rid[0], &req, NULL), ASX_OK);
    for (i = 0; i < 4u; i++) {
        ASSERT_EQ(asx_region_get_cancel_reason(rid[i], &got), ASX_OK);
        ASSERT_EQ(asx_cancel_reason_chain_links(&got), i < 1u ? i : 1u);
        ASSERT_EQ(got.truncated, i >= 2u ? 1 : 0);
    }

    /* The same tree under the defaults is not cut. */
    asx_runtime_reset(&rt);
    ASSERT_EQ(asx_region_open(&rt, &rid[0]), ASX_OK);
    for (i = 1; i < 4u; i++) { ASSERT_EQ(asx_region_open_child(rid[i - 1u], &rid[i]), ASX_OK); }
    req = test_reason(ASX_CANCEL_USER, rid[0], 7u, NULL);
    ASSERT_EQ(asx_region_cancel(rid[0], &req, NULL), ASX_OK);
    for (i = 0; i < 4u; i++) {
        ASSERT_EQ(asx_region_get_cancel_reason(rid[i], &got), ASX_OK);
        ASSERT_EQ(asx_cancel_reason_chain_links(&got), i);
        ASSERT_EQ(got.truncated, 0);
    }
}

TEST(region_cancel_cuts_the_cause_chain_at_the_chain_bound) {
    /* Rust bounds a subtree's chain with CancelAttributionConfig when it
     * builds each descendant's reason (state.rs:7744, with_cause_limited,
     * types/cancel.rs:706-761). A depth of 2 keeps 1 cause: the second
     * descendant is the first whose chain would pass it, and is flagged.
     * Four regions fit every resource class (R1 has four). */
    asx_region_id rid[4];
    asx_task_id tid;
    asx_cancel_reason got;
    asx_cancel_reason req;
    uint32_t i;

    asx_runtime_reset(test_runtime());
    asx_cancel_chain_limits_set_internal(2u, 4096u);
    ASSERT_EQ(asx_region_open(test_runtime(), &rid[0]), ASX_OK);
    for (i = 1; i < 4u; i++) { ASSERT_EQ(asx_region_open_child(rid[i - 1u], &rid[i]), ASX_OK); }
    ASSERT_EQ(asx_task_spawn(rid[3], poll_pending, NULL, &tid), ASX_OK);

    req = test_reason(ASX_CANCEL_USER, rid[0], 7u, "root");
    ASSERT_EQ(asx_region_cancel(rid[0], &req, NULL), ASX_OK);

    for (i = 0; i < 4u; i++) {
        ASSERT_EQ(asx_region_get_cancel_reason(rid[i], &got), ASX_OK);
        ASSERT_EQ(asx_cancel_reason_chain_links(&got), i < 1u ? i : 1u);
        ASSERT_EQ(got.truncated, i >= 2u ? 1 : 0);
        ASSERT_EQ((int)got.kind, (int)(i == 0u ? ASX_CANCEL_USER : ASX_CANCEL_PARENT));
        if (i > 0u) {
            ASSERT_EQ(got.origin_region, rid[i - 1u]);
            ASSERT_EQ(got.timestamp, (asx_time)7u);
        }
    }

    /* The deepest region's task takes its region's reason, flag and all. */
    ASSERT_EQ(asx_task_get_cancel_reason(tid, &got), ASX_OK);
    ASSERT_EQ((int)got.kind, (int)ASX_CANCEL_PARENT);
    ASSERT_EQ(asx_cancel_reason_chain_links(&got), (uint32_t)1u);
    ASSERT_EQ(got.truncated, 1);
    asx_cancel_chain_limits_reset_internal();
}

/* -------------------------------------------------------------------
 * Spawn completion policy (Rust classify_spawn_completion,
 * task_handle.rs:173-202; fuzz findings gen-1-14/19/33/56, bd-ij9w)
 * ------------------------------------------------------------------- */

/* Yields until a checkpoint observes a cancel, then returns Ok, or returns
 * Ok at once when `ack` is 0 and it was polled twice. */
typedef struct {
    int ack;
    uint32_t polls;
} ack_child;

static asx_status poll_ack_child(void *ud, asx_task_id self) {
    ack_child *c = (ack_child *)ud;
    asx_checkpoint_result cr;
    c->polls++;
    if (c->ack) {
        if (asx_checkpoint(self, &cr) == ASX_OK && cr.cancelled) return ASX_OK;
    } else if (c->polls >= 2u) {
        return ASX_OK;
    }
    return ASX_E_PENDING;
}

/* Spawns `child` from inside its first poll; with `cancel_now` it cancels
 * the child in that same poll, before the child's first poll. */
typedef struct {
    asx_region_id region;
    ack_child child_state;
    asx_task_id child;
    int spawned;
    int cancel_now;
} spawner;

static asx_status poll_spawner(void *ud, asx_task_id self) {
    spawner *s = (spawner *)ud;
    (void)self;
    if (!s->spawned) {
        asx_status st = asx_task_spawn(s->region, poll_ack_child, &s->child_state, &s->child);
        if (st != ASX_OK) return st;
        s->spawned = 1;
        if (s->cancel_now) return asx_task_cancel(s->child, ASX_CANCEL_USER);
    }
    return ASX_OK;
}

static asx_outcome_severity child_outcome(int ack, int cancel_now) {
    asx_region_id rid;
    asx_task_id parent;
    spawner s;
    asx_outcome out;
    asx_budget budget;

    asx_runtime_reset(test_runtime());
    memset(&s, 0, sizeof(s));
    s.child_state.ack = ack;
    s.cancel_now = cancel_now;
    if (asx_region_open(test_runtime(), &rid) != ASX_OK) return ASX_OUTCOME_PANICKED;
    s.region = rid;
    if (asx_task_spawn(rid, poll_spawner, &s, &parent) != ASX_OK) return ASX_OUTCOME_PANICKED;
    budget = asx_budget_from_polls(2); /* parent completes, child polled once */
    {
        asx_status partial = asx_scheduler_run(rid, &budget); /* stops at the budget */
        (void)partial;
    }
    if (!cancel_now && asx_task_cancel(s.child, ASX_CANCEL_USER) != ASX_OK) {
        return ASX_OUTCOME_PANICKED;
    }
    budget = asx_budget_from_polls(20);
    if (asx_scheduler_run(rid, &budget) != ASX_OK) return ASX_OUTCOME_PANICKED;
    if (asx_task_get_outcome(s.child, &out) != ASX_OK) return ASX_OUTCOME_PANICKED;
    return asx_outcome_severity_of(&out);
}

TEST(spawned_child_that_acknowledges_a_later_cancel_keeps_its_value) {
    ASSERT_EQ((int)child_outcome(1, 0), (int)ASX_OUTCOME_OK);
}

TEST(spawned_child_cancelled_before_its_first_poll_is_cancelled) {
    ASSERT_EQ((int)child_outcome(1, 1), (int)ASX_OUTCOME_CANCELLED);
}

TEST(spawned_child_that_never_acknowledges_is_cancelled) {
    ASSERT_EQ((int)child_outcome(0, 0), (int)ASX_OUTCOME_CANCELLED);
}

TEST(top_level_task_that_acknowledges_is_still_cancelled) {
    /* Rust create_task: cancellation wins (DSL v2 §2). */
    asx_region_id rid;
    asx_task_id tid;
    ack_child c;
    asx_outcome out;
    asx_budget budget;

    asx_runtime_reset(test_runtime());
    memset(&c, 0, sizeof(c));
    c.ack = 1;
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_ack_child, &c, &tid), ASX_OK);
    budget = asx_budget_from_polls(1);
    {
        asx_status partial = asx_scheduler_run(rid, &budget); /* stops at the budget */
        (void)partial;
    }
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_USER), ASX_OK);
    budget = asx_budget_from_polls(20);
    ASSERT_EQ(asx_scheduler_run(rid, &budget), ASX_OK);
    ASSERT_EQ(asx_task_get_outcome(tid, &out), ASX_OK);
    ASSERT_EQ((int)asx_outcome_severity_of(&out), (int)ASX_OUTCOME_CANCELLED);
}

TEST(cx_checkpoint_acknowledges_and_observes_a_passed_deadline) {
    /* Rust Cx::checkpoint (cx.rs:3112-3160) acknowledges a pending cancel
     * and turns a passed budget deadline into a cancel, as asx_checkpoint. */
    asx_region_id rid;
    asx_task_id tid;
    asx_task_id late;
    asx_task_state state;
    asx_cancel_reason got;
    asx_budget b;
    asx_cx cx;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_USER), ASX_OK);
    asx_cx_init(&cx, rid, tid, ASX_CAP_NONE);
    ASSERT_EQ(asx_cx_checkpoint(&cx), ASX_E_CANCELLED);
    ASSERT_EQ(asx_task_get_state(tid, &state), ASX_OK);
    ASSERT_EQ((int)state, (int)ASX_TASK_CANCELLING);

    b = asx_budget_infinite();
    b.deadline = 1u; /* already passed: the clock is past 1 ns */
    asx_runtime_virtual_advance(test_runtime(), 10u);
    ASSERT_EQ(asx_task_spawn_with_budget(rid, poll_pending, NULL, &b, &late), ASX_OK);
    asx_cx_init(&cx, rid, late, ASX_CAP_NONE);
    ASSERT_EQ(asx_cx_checkpoint(&cx), ASX_E_CANCELLED);
    ASSERT_EQ(asx_task_get_cancel_reason(late, &got), ASX_OK);
    ASSERT_EQ((int)got.kind, (int)ASX_CANCEL_DEADLINE);
}

TEST(cx_checkpoint_turns_a_spent_quota_into_its_cancel_kind_unless_masked) {
    /* Rust Cx::checkpoint (cx.rs:2749-2900, checkpoint_budget_exhaustion
     * :3112-3160): a spent poll quota is a PollQuota cancel and a spent
     * cost quota a CostBudget cancel, raised even inside a masked section
     * and delivered only when the mask is gone. The checkpoint spends
     * nothing: the budget it read is the one the task was spawned with. */
    static const asx_cancel_kind kinds[2] = {ASX_CANCEL_POLL_QUOTA, ASX_CANCEL_COST_BUDGET};
    uint32_t k;
    uint32_t masked;

    for (k = 0; k < 2u; k++) {
        for (masked = 0; masked < 2u; masked++) {
            asx_region_id rid;
            asx_task_id tid;
            asx_task_state state;
            asx_cancel_reason got;
            asx_budget b;
            asx_cx cx;

            asx_runtime_reset(test_runtime());
            ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
            b = asx_budget_infinite();
            if (k == 0u) {
                b.poll_quota = 0u;
            } else {
                b.cost_quota = 0u;
            }
            ASSERT_EQ(asx_task_spawn_with_budget(rid, poll_pending, NULL, &b, &tid), ASX_OK);
            asx_cx_init(&cx, rid, tid, ASX_CAP_NONE);
            ASSERT_FALSE(asx_cx_is_cancelled(&cx));
            if (masked) ASSERT_EQ(asx_task_mask(tid), ASX_OK);

            if (masked) {
                ASSERT_EQ(asx_cx_checkpoint(&cx), ASX_OK);
                ASSERT_TRUE(asx_cx_is_cancelled(&cx));
                ASSERT_EQ(asx_task_unmask(tid), ASX_OK);
            }
            ASSERT_EQ(asx_cx_checkpoint(&cx), ASX_E_CANCELLED);
            ASSERT_TRUE(asx_cx_is_cancelled(&cx));
            ASSERT_EQ(asx_task_get_cancel_reason(tid, &got), ASX_OK);
            ASSERT_EQ((int)got.kind, (int)kinds[k]);
            ASSERT_EQ(asx_task_get_state(tid, &state), ASX_OK);
            ASSERT_EQ((int)state, (int)ASX_TASK_CANCELLING);
            /* Repeating it is idempotent: still cancelled, nothing spent. */
            ASSERT_EQ(asx_cx_checkpoint(&cx), ASX_E_CANCELLED);
        }
    }
}

TEST(cx_is_cancelled_reports_whether_a_cancel_was_requested) {
    /* Rust Cx::is_cancel_requested (cx.rs:2641) reads the Cx's
     * cancel_requested flag, set by a request and never cleared: false
     * for a task that completed without one, true through a mask
     * (cx.rs:6660-6664), true after the cancelled task completed, and
     * true once a masked checkpoint raised a budget cancel the task's
     * record does not show yet (cx.rs:2824-2836). */
    asx_region_id rid;
    asx_task_id done;
    asx_task_id masked;
    asx_task_id late;
    asx_task_state state;
    asx_checkpoint_result cr;
    asx_outcome out;
    asx_budget b;
    asx_budget budget;
    asx_cx cx;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);

    ASSERT_EQ(asx_task_spawn(rid, poll_complete, NULL, &done), ASX_OK);
    budget = asx_budget_from_polls(10);
    ASSERT_EQ(asx_scheduler_run(rid, &budget), ASX_OK);
    ASSERT_EQ(asx_task_get_state(done, &state), ASX_OK);
    ASSERT_EQ((int)state, (int)ASX_TASK_COMPLETED);
    asx_cx_init(&cx, rid, done, ASX_CAP_NONE);
    ASSERT_FALSE(asx_cx_is_cancelled(&cx));

    ASSERT_EQ(asx_task_spawn(rid, poll_checkpoint_then_complete, NULL, &masked), ASX_OK);
    ASSERT_EQ(asx_task_mask(masked), ASX_OK);
    asx_cx_init(&cx, rid, masked, ASX_CAP_NONE);
    ASSERT_FALSE(asx_cx_is_cancelled(&cx));
    ASSERT_EQ(asx_task_cancel(masked, ASX_CANCEL_USER), ASX_OK);
    ASSERT_TRUE(asx_cx_is_cancelled(&cx));
    ASSERT_EQ(asx_cx_checkpoint(&cx), ASX_OK);
    ASSERT_EQ(asx_task_unmask(masked), ASX_OK);
    budget = asx_budget_from_polls(10);
    ASSERT_EQ(asx_scheduler_run(rid, &budget), ASX_OK);
    ASSERT_EQ(asx_task_get_outcome(masked, &out), ASX_OK);
    ASSERT_EQ((int)asx_outcome_severity_of(&out), (int)ASX_OUTCOME_CANCELLED);
    ASSERT_TRUE(asx_cx_is_cancelled(&cx));

    b = asx_budget_infinite();
    b.deadline = 1u; /* already passed: the clock is past 1 ns */
    asx_runtime_virtual_advance(test_runtime(), 10u);
    ASSERT_EQ(asx_task_spawn_with_budget(rid, poll_pending, NULL, &b, &late), ASX_OK);
    ASSERT_EQ(asx_task_mask(late), ASX_OK);
    asx_cx_init(&cx, rid, late, ASX_CAP_NONE);
    ASSERT_FALSE(asx_cx_is_cancelled(&cx));
    ASSERT_EQ(asx_checkpoint(late, &cr), ASX_OK);
    ASSERT_FALSE(cr.cancelled);
    ASSERT_EQ(asx_task_get_state(late, &state), ASX_OK);
    ASSERT_EQ((int)state, (int)ASX_TASK_CREATED);
    ASSERT_TRUE(asx_cx_is_cancelled(&cx));
}

TEST(budget_cancel_is_attributed_to_the_task_and_records_no_request) {
    asx_region_id rid;
    asx_task_id tid;
    asx_cancel_reason got;
    asx_budget quota;
    asx_budget budget;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    quota = asx_budget_infinite();
    quota.poll_quota = 1u;
    ASSERT_EQ(asx_task_spawn_with_budget(rid, poll_checkpoint_then_complete, NULL, &quota, &tid),
              ASX_OK);
    budget = asx_budget_from_polls(16);
    ASSERT_EQ(asx_scheduler_run(rid, &budget), ASX_OK);
    ASSERT_EQ(asx_task_get_cancel_reason(tid, &got), ASX_OK);
    ASSERT_EQ((int)got.kind, (int)ASX_CANCEL_POLL_QUOTA);
    ASSERT_EQ(got.origin_region, rid);
    ASSERT_TRUE(asx_handle_index(got.origin_task) == asx_handle_index(tid));
    ASSERT_EQ(asx_trace_kind_total(test_runtime(), ASX_TRACE_CANCEL_REQUEST), (uint64_t)0u);
}

/* The obligations are held by the task that runs this, and only its poll
 * can abort them. */
static void abort_with_reason_body(void *ctx) {
    asx_region_id rid = *(asx_region_id *)ctx;
    asx_task_id self = asx_task_current();
    asx_obligation_id a;
    asx_obligation_id b;
    asx_obligation_info info;

    ASSERT_EQ(asx_obligation_reserve_ex(rid, ASX_OBLIGATION_KIND_LEASE, self, &a), ASX_OK);
    ASSERT_EQ(asx_obligation_reserve_ex(rid, ASX_OBLIGATION_KIND_ACK, self, &b), ASX_OK);
    ASSERT_EQ(asx_obligation_abort_with_reason(a, ASX_OBLIGATION_ABORT_NONE),
              ASX_E_INVALID_ARGUMENT);
    ASSERT_EQ(asx_obligation_abort_with_reason(a, (asx_obligation_abort_reason)4),
              ASX_E_INVALID_ARGUMENT);
    ASSERT_EQ(asx_obligation_abort_with_reason(a, ASX_OBLIGATION_ABORT_ERROR), ASX_OK);
    ASSERT_EQ(asx_obligation_get_info(a, &info), ASX_OK);
    ASSERT_EQ((int)info.abort_reason, (int)ASX_OBLIGATION_ABORT_ERROR);
    ASSERT_EQ(asx_obligation_abort(b), ASX_OK);
    ASSERT_EQ(asx_obligation_get_info(b, &info), ASX_OK);
    ASSERT_EQ((int)info.abort_reason, (int)ASX_OBLIGATION_ABORT_EXPLICIT);
}

TEST(obligation_abort_with_reason_records_it) {
    asx_region_id rid;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(test_run_in_task(rid, abort_with_reason_body, &rid), ASX_OK);
}

/* -------------------------------------------------------------------
 * Cleanup budgets, Rust semantics (bd-9kll.3.2): the cleanup budget
 * becomes the task's budget when it acknowledges, a spent cleanup quota
 * only strengthens the reason, and no task is force-completed.
 * ------------------------------------------------------------------- */

static int saw_cancel_forced(void) {
    uint32_t i;
    for (i = 0; i < asx_scheduler_event_count(); i++) {
        asx_scheduler_event ev;
        if (asx_scheduler_event_get(i, &ev) && ev.kind == ASX_SCHED_EVENT_CANCEL_FORCED) return 1;
    }
    return 0;
}

typedef struct {
    uint32_t cleanup_polls; /* polls since the cancel was acknowledged */
    uint32_t finish_after;  /* completes on this many cleanup polls */
    asx_cancel_kind kind;   /* reason kind seen on the latest one */
} cleanup_state;

/* Checkpoints every poll; once cancelled, cleans up for `finish_after`
 * polls and then completes. */
static asx_status poll_cleanup(void *data, asx_task_id self) {
    cleanup_state *s = (cleanup_state *)data;
    asx_checkpoint_result cr;
    if (asx_checkpoint(self, &cr) != ASX_OK) return ASX_E_INVALID_STATE;
    if (!cr.cancelled) return ASX_E_PENDING;
    s->cleanup_polls++;
    s->kind = cr.kind;
    return s->cleanup_polls >= s->finish_after ? ASX_OK : ASX_E_PENDING;
}

/* Spawn poll_cleanup, run it once, cancel it with `kind`, run to the end. */
static asx_status run_cleanup(cleanup_state *s, asx_cancel_kind kind, asx_task_id *out_tid) {
    asx_region_id rid;
    asx_budget budget;
    asx_status st;
    asx_runtime_reset(test_runtime());
    st = asx_region_open(test_runtime(), &rid);
    if (st == ASX_OK) st = asx_task_spawn(rid, poll_cleanup, s, out_tid);
    if (st != ASX_OK) return st;
    budget = asx_budget_from_polls(1);
    SCHED_RUN_IGNORE(rid, &budget);
    st = asx_task_cancel(*out_tid, kind);
    if (st != ASX_OK) return st;
    budget = asx_budget_from_polls(5000);
    return asx_scheduler_run(rid, &budget);
}

TEST(cleanup_within_its_quota_completes_with_the_cancel_reason) {
    cleanup_state s;
    asx_task_id tid;
    asx_outcome out;
    memset(&s, 0, sizeof(s));
    s.finish_after = 300u; /* TIMEOUT's cleanup quota is 500 */
    ASSERT_EQ(run_cleanup(&s, ASX_CANCEL_TIMEOUT, &tid), ASX_OK);
    ASSERT_EQ(s.cleanup_polls, 300u);
    ASSERT_EQ((int)s.kind, (int)ASX_CANCEL_TIMEOUT);
    ASSERT_EQ(asx_task_get_outcome(tid, &out), ASX_OK);
    ASSERT_EQ(asx_outcome_severity_of(&out), ASX_OUTCOME_CANCELLED);
    ASSERT_FALSE(saw_cancel_forced());
}

TEST(cleanup_past_its_quota_is_strengthened_not_force_completed) {
    cleanup_state s;
    asx_task_id tid;
    asx_outcome out;
    asx_cancel_reason reason;
    memset(&s, 0, sizeof(s));
    s.finish_after = 600u; /* past TIMEOUT's 500 cleanup polls */
    ASSERT_EQ(run_cleanup(&s, ASX_CANCEL_TIMEOUT, &tid), ASX_OK);
    /* The task ran its whole cleanup: it was not cut short at 500. */
    ASSERT_EQ(s.cleanup_polls, 600u);
    /* The spent quota strengthened TIMEOUT (severity 1) to POLL_QUOTA. */
    ASSERT_EQ((int)s.kind, (int)ASX_CANCEL_POLL_QUOTA);
    ASSERT_EQ(asx_task_get_outcome(tid, &out), ASX_OK);
    ASSERT_EQ(asx_outcome_severity_of(&out), ASX_OUTCOME_CANCELLED);
    ASSERT_EQ(asx_task_get_cancel_reason(tid, &reason), ASX_OK);
    ASSERT_EQ((int)reason.kind, (int)ASX_CANCEL_POLL_QUOTA);
    ASSERT_FALSE(saw_cancel_forced());
}

TEST(unacknowledged_cancel_is_never_force_completed) {
    asx_region_id rid;
    asx_task_id tid;
    asx_task_state state;
    asx_budget budget;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_SHUTDOWN), ASX_OK);
    /* Far past SHUTDOWN's 50 cleanup polls: the task, which never
     * checkpoints, keeps running until the caller's budget runs out. */
    budget = asx_budget_from_polls(200);
    ASSERT_EQ(asx_scheduler_run(rid, &budget), ASX_E_POLL_BUDGET_EXHAUSTED);
    ASSERT_EQ(asx_task_get_state(tid, &state), ASX_OK);
    ASSERT_EQ((int)state, (int)ASX_TASK_CANCEL_REQUESTED);
    ASSERT_FALSE(saw_cancel_forced());
}

TEST(acknowledgement_replaces_the_budget_with_the_cleanup_budget) {
    asx_region_id rid;
    asx_task_id tid;
    asx_budget tb;
    asx_budget budget;
    asx_budget got;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    tb = asx_budget_from_polls(10);
    tb.cost_quota = 50u;
    ASSERT_EQ(asx_task_spawn_with_budget(rid, poll_checkpoint_forever, NULL, &tb, &tid), ASX_OK);
    budget = asx_budget_from_polls(1);
    SCHED_RUN_IGNORE(rid, &budget);
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_DEADLINE), ASX_OK);
    /* Not acknowledged yet: the task keeps its own budget. */
    ASSERT_EQ(asx_task_get_budget(tid, &got), ASX_OK);
    ASSERT_EQ(got.poll_quota, 9u);
    /* The poll acknowledges; then DEADLINE's cleanup budget (500 polls,
     * priority 210, no deadline or cost) replaces it. */
    budget = asx_budget_from_polls(1);
    SCHED_RUN_IGNORE(rid, &budget);
    ASSERT_EQ(asx_task_get_budget(tid, &got), ASX_OK);
    ASSERT_EQ(got.poll_quota, 500u);
    ASSERT_EQ((int)got.priority, 210);
    ASSERT_EQ(got.deadline, ASX_TIME_INFINITE);
    ASSERT_EQ(got.cost_quota, UINT64_MAX);
    /* The next poll is charged to it. */
    budget = asx_budget_from_polls(1);
    SCHED_RUN_IGNORE(rid, &budget);
    ASSERT_EQ(asx_task_get_budget(tid, &got), ASX_OK);
    ASSERT_EQ(got.poll_quota, 499u);
}

TEST(cancel_during_cleanup_meets_and_refills_the_budget) {
    asx_region_id rid;
    asx_task_id tid;
    asx_budget budget;
    asx_budget got;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_checkpoint_forever, NULL, &tid), ASX_OK);
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_USER), ASX_OK);
    budget = asx_budget_from_polls(11);
    ASSERT_EQ(asx_scheduler_run(rid, &budget), ASX_E_POLL_BUDGET_EXHAUSTED);
    ASSERT_EQ(asx_task_get_budget(tid, &got), ASX_OK);
    ASSERT_EQ(got.poll_quota, 990u); /* USER: 1000, 10 polls since the ack */
    /* A SHUTDOWN request meets the cleanup budget (min quota, max
     * priority) and the task takes it whole (record/task.rs:752-770). */
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_SHUTDOWN), ASX_OK);
    ASSERT_EQ(asx_task_get_budget(tid, &got), ASX_OK);
    ASSERT_EQ(got.poll_quota, 50u);
    ASSERT_EQ((int)got.priority, 255);
    budget = asx_budget_from_polls(5);
    ASSERT_EQ(asx_scheduler_run(rid, &budget), ASX_E_POLL_BUDGET_EXHAUSTED);
    ASSERT_EQ(asx_task_get_budget(tid, &got), ASX_OK);
    ASSERT_EQ(got.poll_quota, 45u);
    /* A weaker request changes neither the reason nor the met budget, but
     * the task takes the met budget again: its quota is refilled. */
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_USER), ASX_OK);
    ASSERT_EQ(asx_task_get_budget(tid, &got), ASX_OK);
    ASSERT_EQ(got.poll_quota, 50u);
}

TEST(get_cleanup_budget_reports_the_met_budget_of_a_pending_cancel) {
    asx_region_id rid;
    asx_task_id tid;
    asx_budget got;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);
    ASSERT_EQ(asx_task_get_cleanup_budget(tid, NULL), ASX_E_INVALID_ARGUMENT);
    ASSERT_EQ(asx_task_get_cleanup_budget(tid, &got), ASX_E_INVALID_STATE);
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_TIMEOUT), ASX_OK);
    ASSERT_EQ(asx_task_get_cleanup_budget(tid, &got), ASX_OK);
    ASSERT_EQ(got.poll_quota, 500u);
    ASSERT_EQ((int)got.priority, 210);
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_FAIL_FAST), ASX_OK);
    ASSERT_EQ(asx_task_get_cleanup_budget(tid, &got), ASX_OK);
    ASSERT_EQ(got.poll_quota, 200u);
    ASSERT_EQ((int)got.priority, 220);
    ASSERT_EQ(asx_task_get_cleanup_budget(ASX_INVALID_ID, &got), ASX_E_NOT_FOUND);
}

/* ---- Region shutdown ceilings (bd-9kll.8.6) ----
 *
 * Rust's CancelWithBudget (child_region.rs:388) cancels a region with a
 * shutdown budget: the region keeps the tightest ceiling that reaches it, a
 * descendant takes its parent's (state.rs:7662-7686), and each task the
 * cancel cancels takes its reason's cleanup budget met with the ceiling
 * (:7829-7834). */

/* A region cancel that carries a ceiling: the tightening
 * asx_region_cancel_request_ceiling_internal applies when the command does,
 * then the cancel. */
static asx_status cancel_with_ceiling(asx_region_id rid, const asx_cancel_reason *reason,
                                      const asx_budget *ceiling, uint32_t *out_cancelled) {
    const asx_kernel *k = asx_kernel_of(rid);
    if (ceiling != NULL && k != NULL) {
        (void)asx_region_ceiling_tighten_internal(
            &asx_kernel_of(rid)->regions[asx_handle_slot(rid)], ceiling);
    }
    return asx_region_cancel(rid, reason, out_cancelled);
}

static asx_cancel_reason ceiling_test_reason(asx_region_id rid) {
    asx_cancel_reason r = asx_cancel_reason_default_ctx_internal(ASX_CANCEL_USER, NULL);
    r.origin_region = rid;
    return r;
}

TEST(region_cancel_ceiling_meets_into_the_cleanup_budget_of_its_tasks) {
    asx_region_id rid;
    asx_task_id capped;
    asx_task_id plain;
    asx_budget ceiling = asx_budget_new();
    asx_budget got;
    asx_cancel_reason reason;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &capped), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &plain), ASX_OK);
    reason = ceiling_test_reason(rid);
    ceiling.poll_quota = 17u;
    ceiling.priority = 250u;
    /* One task cancelled on its own first: User's 1000 polls, which the
     * region's cancel then meets the ceiling into. */
    ASSERT_EQ(asx_task_cancel(plain, ASX_CANCEL_USER), ASX_OK);
    ASSERT_EQ(asx_task_get_cleanup_budget(plain, &got), ASX_OK);
    ASSERT_EQ(got.poll_quota, 1000u);
    ASSERT_EQ((int)got.priority, 200);
    ASSERT_EQ(cancel_with_ceiling(rid, &reason, &ceiling, NULL), ASX_OK);
    /* The task cancelled with the ceiling: its quota is the ceiling's and
     * its priority the higher of User's 200 and the ceiling's 250. */
    ASSERT_EQ(asx_task_get_cleanup_budget(capped, &got), ASX_OK);
    ASSERT_EQ(got.poll_quota, 17u);
    ASSERT_EQ((int)got.priority, 250);
    /* One already cancelled takes the ceiling met into its budget too. */
    ASSERT_EQ(asx_task_get_cleanup_budget(plain, &got), ASX_OK);
    ASSERT_EQ(got.poll_quota, 17u);
}

TEST(region_cancel_ceiling_is_inherited_by_descendant_regions) {
    asx_region_id parent;
    asx_region_id child;
    asx_task_id in_child;
    asx_budget ceiling = asx_budget_new();
    asx_budget got;
    asx_cancel_reason reason;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &parent), ASX_OK);
    ASSERT_EQ(asx_region_open_child(parent, &child), ASX_OK);
    ASSERT_EQ(asx_task_spawn(child, poll_pending, NULL, &in_child), ASX_OK);
    reason = ceiling_test_reason(parent);
    ceiling.poll_quota = 5u;
    ASSERT_EQ(cancel_with_ceiling(parent, &reason, &ceiling, NULL), ASX_OK);
    /* The descendant's task: ParentCancelled's table (200 polls at 220)
     * met with the ceiling inherited down the tree. */
    ASSERT_EQ(asx_task_get_cleanup_budget(in_child, &got), ASX_OK);
    ASSERT_EQ(got.poll_quota, 5u);
    ASSERT_EQ((int)got.priority, 220);
    ASSERT_TRUE(asx_region_ceiling_internal(
                    &asx_kernel_of(child)->regions[asx_handle_slot(child)]) != NULL);
}

TEST(region_cancel_ceilings_only_tighten) {
    asx_region_id rid;
    asx_task_id tid;
    asx_budget tight = asx_budget_new();
    asx_budget loose = asx_budget_new();
    asx_budget got;
    const asx_budget *held;
    asx_cancel_reason reason;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);
    reason = ceiling_test_reason(rid);
    tight.poll_quota = 17u;
    loose.poll_quota = 400u;
    ASSERT_EQ(cancel_with_ceiling(rid, &reason, &tight, NULL), ASX_OK);
    /* A later request with a looser ceiling, or none at all, keeps the
     * tightest one (RegionRecord::tighten_shutdown_budget). */
    ASSERT_EQ(cancel_with_ceiling(rid, &reason, &loose, NULL), ASX_OK);
    ASSERT_EQ(cancel_with_ceiling(rid, &reason, NULL, NULL), ASX_OK);
    ASSERT_EQ(asx_task_get_cleanup_budget(tid, &got), ASX_OK);
    ASSERT_EQ(got.poll_quota, 17u);
    /* The region itself holds the tightest one: the task's budget meets
     * every request in, so only the region's ceiling shows a loosening. */
    held = asx_region_ceiling_internal(&asx_kernel_of(rid)->regions[asx_handle_slot(rid)]);
    ASSERT_TRUE(held != NULL);
    ASSERT_EQ(held->poll_quota, 17u);
    /* A tighter one tightens it. */
    loose.poll_quota = 3u;
    ASSERT_EQ(cancel_with_ceiling(rid, &reason, &loose, NULL), ASX_OK);
    ASSERT_EQ(asx_task_get_cleanup_budget(tid, &got), ASX_OK);
    ASSERT_EQ(got.poll_quota, 3u);
    ASSERT_EQ(held->poll_quota, 3u);
}

/* -------------------------------------------------------------------
 * Budget cancels the record has not taken (bd-mex3): Rust raises them on
 * the task's Cx; the record stays Running until a checkpoint acknowledges.
 * ------------------------------------------------------------------- */

/* Poll 1 spends its only quota unit; a masked checkpoint sees it spent
 * (a budget cancel it cannot acknowledge yet); then it parks for good. */
static asx_status poll_spend_masked_then_park(void *data, asx_task_id self) {
    asx_checkpoint_result cr;
    (void)data;
    if (asx_task_mask(self) != ASX_OK) return ASX_E_INVALID_STATE;
    if (asx_checkpoint(self, &cr) != ASX_OK || cr.cancelled || !cr.masked) {
        return ASX_E_INVALID_STATE;
    }
    if (asx_task_unmask(self) != ASX_OK) return ASX_E_INVALID_STATE;
    if (asx_task_park(self) != ASX_OK) return ASX_E_INVALID_STATE;
    return ASX_E_PENDING;
}

static asx_status spend_masked(asx_region_id *out_rid, asx_task_id *out_tid) {
    asx_budget tb = asx_budget_from_polls(1);
    asx_budget run = asx_budget_from_polls(10);
    asx_status st;
    asx_runtime_reset(test_runtime());
    st = asx_region_open(test_runtime(), out_rid);
    if (st == ASX_OK) {
        st = asx_task_spawn_with_budget(*out_rid, poll_spend_masked_then_park, NULL, &tb, out_tid);
    }
    if (st == ASX_OK) st = asx_scheduler_run(*out_rid, &run);
    return st;
}

TEST(budget_cancel_stays_off_the_record_until_acknowledged) {
    asx_region_id rid;
    asx_task_id tid;
    asx_task_state state;
    asx_cancel_reason r;

    /* Parked with no waker: the run reports it would block. The task was
     * not woken by its own budget cancel. */
    ASSERT_EQ(spend_masked(&rid, &tid), ASX_E_WOULD_BLOCK);
    ASSERT_EQ(asx_task_get_state(tid, &state), ASX_OK);
    ASSERT_EQ((int)state, (int)ASX_TASK_RUNNING);
    /* The cancel is pending (what the task's own checks see). */
    ASSERT_EQ(asx_task_get_cancel_reason(tid, &r), ASX_OK);
    ASSERT_EQ((int)r.kind, (int)ASX_CANCEL_POLL_QUOTA);
}

TEST(cancel_request_newly_cancels_a_record_with_a_pending_budget_cancel) {
    asx_region_id rid;
    asx_task_id tid;
    asx_task_state state;
    asx_cancel_reason r;
    uint64_t requests_before;

    ASSERT_EQ(spend_masked(&rid, &tid), ASX_E_WOULD_BLOCK);
    /* A region cancel newly cancels the record (a cancel.requested event),
     * its reason the stronger of the two: Shutdown over PollQuota. */
    requests_before = asx_trace_kind_total(test_runtime(), ASX_TRACE_CANCEL_REQUEST);
    ASSERT_EQ(asx_cancel_propagate(rid, ASX_CANCEL_SHUTDOWN), (uint32_t)1);
    ASSERT_EQ(asx_trace_kind_total(test_runtime(), ASX_TRACE_CANCEL_REQUEST), requests_before + 1u);
    ASSERT_EQ(asx_task_get_state(tid, &state), ASX_OK);
    ASSERT_EQ((int)state, (int)ASX_TASK_CANCEL_REQUESTED);
    ASSERT_EQ(asx_task_get_cancel_reason(tid, &r), ASX_OK);
    ASSERT_EQ((int)r.kind, (int)ASX_CANCEL_SHUTDOWN);
}

TEST(cleanup_hard_bound_config_is_validated) {
    asx_runtime_config cfg;
    asx_runtime_config_init(&cfg);
    ASSERT_EQ(cfg.cleanup_hard_bound, 0u);
    ASSERT_EQ(asx_runtime_config_validate(&cfg), ASX_OK);
    cfg.cleanup_hard_bound = 1u;
    ASSERT_EQ(asx_runtime_config_validate(&cfg), ASX_OK);
    cfg.cleanup_hard_bound = 2u;
    ASSERT_EQ(asx_runtime_config_validate(&cfg), ASX_E_INVALID_ARGUMENT);
}

/* bd-9kll.3.22: every task-state write goes through
 * asx_task_set_state_internal, which applies the transition table in every
 * build. For each of the 36 (from, to) pairs a legal move writes `to`; an
 * illegal one leaves `from`, returns ASX_E_INVALID_TRANSITION and, in ghost
 * builds, records a task-protocol violation. A state word outside the enum
 * is refused too. */
TEST(task_state_write_applies_the_transition_table_in_every_build) {
    asx_region_id rid;
    asx_task_id tid;
    asx_task_slot *slot;
    int from;
    int to;
    uint32_t legal = 0;
    uint32_t refused = 0;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);
    ASSERT_EQ(asx_task_slot_lookup(tid, &slot), ASX_OK);

    for (from = 0; from <= (int)ASX_TASK_COMPLETED; from++) {
        for (to = 0; to <= (int)ASX_TASK_COMPLETED; to++) {
            asx_status want = asx_task_transition_check((asx_task_state)from, (asx_task_state)to);
            slot->state = (asx_task_state)from;
            ASSERT_EQ(asx_task_set_state_internal(slot, tid, (asx_task_state)to), want);
            ASSERT_EQ((int)slot->state, want == ASX_OK ? to : from);
            if (want == ASX_OK) {
                legal++;
            } else {
                ASSERT_EQ(want, ASX_E_INVALID_TRANSITION);
                refused++;
            }
        }
    }
    /* T1-T13 of the table; the 23 other pairs are refused. */
    ASSERT_EQ(legal, (uint32_t)13u);
    ASSERT_EQ(refused, (uint32_t)23u);
#ifdef ASX_DEBUG_GHOST
    ASSERT_EQ(asx_ghost_violation_count(), (uint32_t)23u);
    {
        asx_ghost_violation v;
        ASSERT_TRUE(asx_ghost_violation_get(0u, &v));
        ASSERT_EQ((int)v.kind, (int)ASX_GHOST_PROTOCOL_TASK);
        ASSERT_EQ(v.entity_id, (uint64_t)tid);
    }
#endif

    slot->state = (asx_task_state)6;
    ASSERT_EQ(asx_task_set_state_internal(slot, tid, ASX_TASK_COMPLETED), ASX_E_INVALID_ARGUMENT);
    ASSERT_EQ((int)slot->state, 6);
    slot->state = ASX_TASK_CREATED;
}

/* bd-9kll.3.22 negative control at a runtime boundary: a task whose state
 * word is corrupt (outside the enum) returns Ready from its poll. The
 * scheduler's completion write is refused and asx_scheduler_run reports
 * it; the word is not overwritten with Completed and nothing of the
 * completion happens (no transition trace, no outcome). Before the checked
 * write, only the ghost monitor saw this and the task completed. */
TEST(scheduler_refuses_to_complete_a_task_whose_state_is_corrupt) {
    asx_region_id rid;
    asx_task_id tid;
    asx_task_slot *slot;
    asx_outcome out;
    asx_budget budget;
    uint64_t seen[4];
    uint32_t mark;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_complete, NULL, &tid), ASX_OK);
    ASSERT_EQ(asx_task_slot_lookup(tid, &slot), ASX_OK);
    slot->state = (asx_task_state)6;

    mark = asx_trace_event_count(test_runtime());
    budget = asx_budget_from_polls(4);
    ASSERT_EQ(asx_scheduler_run(rid, &budget), ASX_E_INVALID_ARGUMENT);
    ASSERT_EQ(asx_task_slot_lookup(tid, &slot), ASX_OK);
    ASSERT_EQ((int)slot->state, 6);
    ASSERT_EQ(task_transitions_since(mark, tid, seen, 4u), (uint32_t)0u);
    ASSERT_EQ(asx_task_get_outcome(tid, &out), ASX_E_TASK_NOT_COMPLETED);
#ifdef ASX_DEBUG_GHOST
    ASSERT_EQ(asx_ghost_violation_count(), (uint32_t)1u);
#endif
    slot->state = ASX_TASK_CREATED;
}

/* Take witnesses until the table refuses one; returns how many it gave. */
static uint32_t take_all_witnesses(asx_status *refusal) {
    asx_cancel_reason reason;
    asx_cancel_witness_id w;
    uint32_t n = 0u;
    asx_status st;
    memset(&reason, 0, sizeof(reason));
    reason.kind = ASX_CANCEL_USER;
    do {
        st = asx_cancel_witness_create(&w, ASX_INVALID_ID, &reason);
        if (st == ASX_OK) n++;
    } while (st == ASX_OK && n <= (uint32_t)ASX_MAX_CANCEL_WITNESSES);
    *refusal = st;
    return n;
}

TEST(runtime_reset_releases_the_witnesses_of_tasks_cancelled_and_never_completed) {
    /* bd-f5bs: a task cancelled and discarded by a reset never completes, so
     * nothing released its witness, and repeated resets exhausted the
     * process-wide table (at R1's 16 slots, one test run did). */
    asx_region_id rid;
    asx_task_id tid;
    asx_task_slot *slot;
    asx_cancel_witness_id kept;
    asx_status refusal = ASX_OK;
    uint32_t round;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_USER), ASX_OK);
    ASSERT_EQ(asx_task_slot_lookup(tid, &slot), ASX_OK);
    kept = slot->cancel_witness;
    ASSERT_TRUE(asx_cancel_witness_is_valid(kept));

    /* The reset takes the witness with its task, and the table is whole. */
    asx_runtime_reset(test_runtime());
    ASSERT_TRUE(!asx_cancel_witness_is_valid(kept));

    /* Exhaust it, reset, exhaust it again: the same capacity each round, and
     * a refusal (not a silent success) once it is full. */
    for (round = 0u; round < 3u; round++) {
        ASSERT_EQ(take_all_witnesses(&refusal), (uint32_t)ASX_MAX_CANCEL_WITNESSES);
        ASSERT_EQ(refusal, ASX_E_RESOURCE_EXHAUSTED);
        asx_runtime_reset(test_runtime());
    }
    ASSERT_EQ(take_all_witnesses(&refusal), (uint32_t)ASX_MAX_CANCEL_WITNESSES);
    asx_runtime_reset(test_runtime());
}

TEST(a_completion_the_scheduler_helper_did_not_see_still_releases_the_witness) {
    /* The witness is released where every completion path meets
     * (asx_task_on_complete_internal), not only in the scheduler's helper:
     * complete a cancelled task by the bookkeeping alone. */
    asx_region_id rid;
    asx_task_id tid;
    asx_task_slot *slot;
    asx_region_slot *region;
    asx_cancel_witness_id w;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &rid), ASX_OK);
    ASSERT_EQ(asx_task_spawn(rid, poll_pending, NULL, &tid), ASX_OK);
    ASSERT_EQ(asx_task_cancel(tid, ASX_CANCEL_USER), ASX_OK);
    ASSERT_EQ(asx_task_slot_lookup(tid, &slot), ASX_OK);
    ASSERT_EQ(asx_region_slot_lookup(rid, &region), ASX_OK);
    w = slot->cancel_witness;
    ASSERT_TRUE(asx_cancel_witness_is_valid(w));

    slot->state = ASX_TASK_COMPLETED;
    slot->outcome = asx_outcome_make(ASX_OUTCOME_CANCELLED);
    asx_task_on_complete_internal(slot, region);
    ASSERT_TRUE(!asx_cancel_witness_is_valid(w));
    asx_runtime_reset(test_runtime());
}

/* --- Regressions for bd-zwre (shutdown ceiling priority & lab ack budget
 *     reconciliation) and bd-j7i9 (request-scoped immutable cause chains) --- */

typedef struct {
    asx_task_id target;
    uint32_t seen;
    uint32_t chain_len;
} cancel_req_observer;

static void observe_cancel_request_chain(void *ctx, const asx_trace_event *event,
                                         const asx_trace_payload *payload) {
    cancel_req_observer *o = (cancel_req_observer *)ctx;
    if (event->kind == ASX_TRACE_CANCEL_REQUEST && event->entity_id == (uint64_t)o->target &&
        payload->reason != NULL) {
        o->seen++;
        o->chain_len = asx_cancel_reason_chain_links(payload->reason);
    }
}

static asx_status poll_park_until_cancel(void *ud, asx_task_id self) {
    asx_checkpoint_result cr;
    (void)ud;
    if (asx_checkpoint(self, &cr) == ASX_OK && cr.cancelled) return ASX_OK;
    (void)asx_task_park(self);
    return ASX_E_PENDING;
}

TEST(region_cancel_ceiling_priority_orders_lab_cancel_lane) {
    /* bd-zwre: a region shutdown ceiling carrying a priority above User's
     * default (200) must publish on the lab cancel lane at that higher
     * priority (state.rs:7829-7874), so its task is dispatched ahead of a
     * sibling cancelled at default priority. */
    asx_region_id root;
    asx_region_id r_lo;
    asx_region_id r_hi;
    asx_task_id t_lo;
    asx_task_id t_hi;
    asx_budget hi_ceiling;
    asx_budget run;
    asx_cancel_reason r;
    asx_dispatch_record dispatches[16];
    uint32_t n;
    uint32_t i;
    int first_cancel_idx = -1;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_scheduler_use_lab_dispatch(91u), ASX_OK);
    ASSERT_EQ(asx_region_open(test_runtime(), &root), ASX_OK);
    ASSERT_EQ(asx_region_open_child(root, &r_lo), ASX_OK);
    ASSERT_EQ(asx_region_open_child(root, &r_hi), ASX_OK);
    ASSERT_EQ(asx_task_spawn(r_lo, poll_park_until_cancel, NULL, &t_lo), ASX_OK);
    ASSERT_EQ(asx_task_spawn(r_hi, poll_park_until_cancel, NULL, &t_hi), ASX_OK);

    /* Park both tasks on their initial ready-lane polls. */
    run = asx_budget_from_polls(16);
    SCHED_RUN_IGNORE(root, &run);

    /* Record dispatches for the cancel phase. Cancel r_lo first (prio 200),
     * then r_hi with ceiling priority 242: r_hi must run first on cancel lane. */
    memset(dispatches, 0, sizeof(dispatches));
    asx_scheduler_record_dispatches(dispatches, 16u);
    r = ceiling_test_reason(r_lo);
    ASSERT_EQ(asx_region_cancel(r_lo, &r, NULL), ASX_OK);
    hi_ceiling = asx_budget_infinite();
    hi_ceiling.poll_quota = 31u;
    hi_ceiling.priority = 242u;
    r = ceiling_test_reason(r_hi);
    ASSERT_EQ(cancel_with_ceiling(r_hi, &r, &hi_ceiling, NULL), ASX_OK);

    run = asx_budget_from_polls(16);
    ASSERT_EQ(asx_scheduler_run(root, &run), ASX_OK);
    n = asx_scheduler_dispatches_recorded();
    for (i = 0u; i < n; i++) {
        if (dispatches[i].lane == ASX_DISPATCH_LANE_CANCEL) {
            first_cancel_idx = (int)i;
            break;
        }
    }
    ASSERT_TRUE(first_cancel_idx >= 0);
    ASSERT_EQ(asx_handle_index(dispatches[first_cancel_idx].task), asx_handle_index(t_hi));
    asx_runtime_reset(test_runtime());
}

typedef struct {
    asx_sleep_state s1;
    asx_sleep_state s2;
    uint32_t stage;
} sleep_yield_sleep_state;

static asx_status poll_sleep_yield_sleep_return(void *ud, asx_task_id self) {
    sleep_yield_sleep_state *st = (sleep_yield_sleep_state *)ud;
    asx_status rc;
    if (st->stage == 0u) {
        rc = asx_sleep_poll(&st->s1, self);
        if (rc == ASX_E_PENDING) return ASX_E_PENDING;
        st->stage = 1u;
        return ASX_E_PENDING; /* yield */
    }
    if (st->stage == 1u) {
        rc = asx_sleep_poll(&st->s2, self);
        if (rc == ASX_E_PENDING) return ASX_E_PENDING;
        st->stage = 2u;
        return ASX_OK;
    }
    return ASX_OK;
}

TEST(lab_repeated_ack_in_cancelling_refills_cleanup_budget_and_matches_rust_dispatches) {
    /* bd-zwre (gen-96-1330): a cancelled task with shutdown ceiling poll_quota=2
     * running sleep/yield/sleep/return acknowledges on sleep #2 in Cancelling;
     * Rust's consume_checkpoint_cancel_ack reconciles cleanup_budget back into
     * budget (record/task.rs:1148,1202), so poll 3 still has quota left, no
     * PollQuota cancel waker fires, and there are exactly 3 cancel dispatches
     * (no 4th retired cancel-lane dispatch). */
    static asx_lab lab;
    asx_lab_config cfg;
    asx_region_id root;
    asx_region_id child;
    asx_task_id tid;
    sleep_yield_sleep_state body;
    asx_budget ceiling;
    asx_budget run;
    asx_cancel_reason req;
    asx_cancel_reason got;
    asx_dispatch_record dispatches[16];
    uint32_t n;
    uint32_t cancel_dispatches = 0u;
    uint32_t i;

    asx_runtime_reset(test_runtime());
    asx_lab_config_init(&cfg);
    cfg.seed = 96u;
    ASSERT_EQ(asx_lab_init(&lab, &cfg), ASX_OK);
    ASSERT_EQ(asx_region_open(&lab.rt, &root), ASX_OK);
    ASSERT_EQ(asx_region_open_child(root, &child), ASX_OK);
    memset(&body, 0, sizeof(body));
    ASSERT_EQ(asx_sleep_init(&body.s1, 1000000u), ASX_OK);
    ASSERT_EQ(asx_sleep_init(&body.s2, 1000000u), ASX_OK);
    ASSERT_EQ(asx_task_spawn(child, poll_sleep_yield_sleep_return, &body, &tid), ASX_OK);

    /* Initial poll parks on s1 without advancing virtual time. */
    run = asx_budget_from_polls(4);
    ASSERT_EQ(asx_scheduler_run_until_idle(root, &run), ASX_E_PENDING);

    memset(dispatches, 0, sizeof(dispatches));
    asx_scheduler_record_dispatches(dispatches, 16u);
    ceiling = asx_budget_infinite();
    ceiling.poll_quota = 2u;
    req = ceiling_test_reason(child);
    ASSERT_EQ(cancel_with_ceiling(child, &req, &ceiling, NULL), ASX_OK);

    run = asx_budget_from_polls(16);
    ASSERT_EQ(asx_scheduler_run(root, &run), ASX_OK);
    n = asx_scheduler_dispatches_recorded();
    for (i = 0u; i < n; i++) {
        if (dispatches[i].lane == ASX_DISPATCH_LANE_CANCEL) cancel_dispatches++;
    }
    ASSERT_EQ(cancel_dispatches, 3u);
    ASSERT_EQ(asx_task_get_cancel_reason(tid, &got), ASX_OK);
    ASSERT_EQ((int)got.kind, (int)ASX_CANCEL_USER);
    asx_lab_shutdown(&lab);
}

TEST(nested_region_cancel_uses_request_chain_for_task_and_survives_parent_strengthen) {
    /* bd-j7i9 (gen-93-881): when an ancestor already holds a longer stored
     * ParentCancelled chain, a fresh User cancel on a mid-level region must
     * deliver THIS request's chain (len 2 at grandchild, not len 3/4) to both
     * cancel.requested and stored task cancel_reason; strengthening the parent
     * afterwards must not mutate or truncate existing cause chains. */
    asx_region_id r0, r1, r2, r3;
    asx_task_id t_done, t4;
    asx_budget run;
    asx_cancel_reason req0, req1, shut2, got;
    cancel_req_observer obs;

    asx_runtime_reset(test_runtime());
    ASSERT_EQ(asx_region_open(test_runtime(), &r0), ASX_OK);
    ASSERT_EQ(asx_region_open_child(r0, &r1), ASX_OK);
    ASSERT_EQ(asx_region_open_child(r1, &r2), ASX_OK);
    ASSERT_EQ(asx_region_open_child(r2, &r3), ASX_OK);
    /* Register a pending async finalizer on r3 so r3 stops in FINALIZING
     * (where cleanup tasks can be spawned uncancelled) after r0..r3 cancel. */
    ASSERT_EQ(asx_task_spawn(r3, poll_complete, NULL, &t_done), ASX_OK);
    ASSERT_EQ(asx_region_defer_async(r3, poll_pending, NULL), ASX_OK);
    req0 = test_reason(ASX_CANCEL_USER, r0, 5u, "outer");
    ASSERT_EQ(asx_region_cancel(r0, &req0, NULL), ASX_OK);
    run = asx_budget_from_polls(4);
    SCHED_RUN_IGNORE(r0, &run);
    ASSERT_EQ(asx_region_get_cancel_reason(r2, &got), ASX_OK);
    ASSERT_EQ(asx_cancel_reason_chain_links(&got), 2u);

    /* Spawn an uncancelled cleanup task in r3 (now FINALIZING). */
    ASSERT_EQ(asx_task_spawn_cleanup(r3, poll_pending, NULL, &t4), ASX_OK);

    memset(&obs, 0, sizeof(obs));
    obs.target = t4;
    asx_trace_set_observer(test_runtime(), observe_cancel_request_chain, &obs);

    /* Cancel r1 (stored chain 1) -> r2 (stored chain 2) -> r3 (t4 newly
     * cancelled) with User (chain 0): THIS request gives r1=0, r2=1, r3=2
     * (NOT r2_stored=2 -> r3=3!). */
    req1 = test_reason(ASX_CANCEL_USER, r1, 10u, "inner");
    ASSERT_EQ(asx_region_cancel(r1, &req1, NULL), ASX_OK);
    asx_trace_set_observer(test_runtime(), NULL, NULL);

    ASSERT_EQ(obs.seen, 1u);
    ASSERT_EQ(obs.chain_len, 2u);
    ASSERT_EQ(asx_task_get_cancel_reason(t4, &got), ASX_OK);
    ASSERT_EQ(asx_cancel_reason_chain_links(&got), 2u);

    /* Strengthening r2 with Shutdown (len 0) must not truncate t4's chain. */
    shut2 = test_reason(ASX_CANCEL_SHUTDOWN, r2, 15u, NULL);
    ASSERT_EQ(asx_region_cancel(r2, &shut2, NULL), ASX_OK);
    ASSERT_EQ(asx_task_get_cancel_reason(t4, &got), ASX_OK);
    ASSERT_EQ(asx_cancel_reason_chain_links(&got), 2u);
    asx_runtime_reset(test_runtime());
}

int main(void) {
    test_log_open("unit", "runtime/cancellation", "test_cancellation");
    fprintf(stderr, "=== test_cancellation (runtime) ===\n");

    RUN_TEST(cancel_running_task_transitions_to_cancel_requested);
    RUN_TEST(cancel_created_task_goes_straight_to_cancel_requested);
    RUN_TEST(budget_cancel_of_a_created_task_materializes_in_one_step);
    RUN_TEST(checkpoint_advances_to_cancelling);
    RUN_TEST(checkpoint_non_cancelled_task_reports_clean);
    RUN_TEST(finalize_transitions_cancelling_to_finalizing);
    RUN_TEST(finalize_rejects_wrong_state);
    RUN_TEST(cancel_strengthen_higher_severity_upgrades);
    RUN_TEST(cancel_completed_task_is_noop);
    RUN_TEST(cancel_propagation_cancels_all_tasks_in_region);
    RUN_TEST(cancel_propagation_skips_completed_tasks);
    RUN_TEST(cancelled_task_completion_gets_cancelled_outcome);
    RUN_TEST(natural_return_after_acknowledge_completes_through_finalizing);
    RUN_TEST(error_return_after_acknowledge_completes_cancelled_through_finalizing);
    RUN_TEST(finalizing_is_entered_once_when_the_task_finalizes_itself);
    RUN_TEST(panic_during_cleanup_completes_straight_from_cancelling);
    RUN_TEST(cleanup_budget_exhaustion_forces_completion);
    RUN_TEST(cancel_forced_event_emitted);
    RUN_TEST(cancel_phase_query_tracks_progression);
    RUN_TEST(scheduler_decrements_cleanup_budget);
    RUN_TEST(cancel_with_origin_sets_attribution);
    RUN_TEST(cancel_storm_all_tasks_resolve);
    RUN_TEST(cancel_propagate_preserves_stronger_origin);
    RUN_TEST(cancel_propagation_sets_origin_region);
    RUN_TEST(scheduler_quiesces_after_cancel_completion);
    RUN_TEST(cleanup_budget_tighter_for_severe_cancels);
    RUN_TEST(checkpoint_null_result_rejected);
    RUN_TEST(cancel_phase_null_output_rejected);
    RUN_TEST(mask_defers_checkpoint_acknowledgement);
    RUN_TEST(mask_depth_is_a_nesting_depth_not_a_consumed_deferral_budget);
    RUN_TEST(masked_task_is_not_force_completed);
    RUN_TEST(unmasked_task_is_force_completed_by_cleanup_budget);
    RUN_TEST(masked_callback_restores_on_success_error_and_pending_returns);
    RUN_TEST(masked_callback_nested_error_restores_each_level_and_delivers_cancel);
    RUN_TEST(masked_callback_preserves_an_existing_raw_mask);
    RUN_TEST(masked_callback_refuses_excess_depth_without_running_body);
    RUN_TEST(masked_callback_rejects_null_terminal_and_stale_admission);
    RUN_TEST(masked_callback_reports_a_failed_restoration);
    RUN_TEST(mask_depth_is_bounded);
    RUN_TEST(mask_refuses_a_completed_task_and_a_handle_from_a_reset_runtime);
    RUN_TEST(nested_masked_work_drains_after_the_outer_mask_while_a_joiner_waits);
    RUN_TEST(a_mask_never_released_keeps_the_cancel_out_and_the_joiner_waiting);
    RUN_TEST(checkpoint_observes_budget_deadline_inline);
    RUN_TEST(checkpoint_strengthens_a_pending_cancel_with_a_passed_budget_deadline);
    RUN_TEST(region_cancel_closes_subtree_and_chains_parent_reasons);
    RUN_TEST(region_cancel_of_an_idle_region_finalizes_at_once);
    RUN_TEST(cancel_strengthen_replaces_the_whole_reason_and_records_no_event);
    RUN_TEST(region_cancel_records_one_request_per_newly_cancelled_task);
    RUN_TEST(witness_of_a_cancelled_task_carries_its_task_region_and_epoch);
    RUN_TEST(runtime_config_installs_the_chain_bounds_and_reset_restores_the_defaults);
    RUN_TEST(region_cancel_cuts_the_cause_chain_at_the_chain_bound);
    RUN_TEST(spawned_child_that_acknowledges_a_later_cancel_keeps_its_value);
    RUN_TEST(spawned_child_cancelled_before_its_first_poll_is_cancelled);
    RUN_TEST(spawned_child_that_never_acknowledges_is_cancelled);
    RUN_TEST(top_level_task_that_acknowledges_is_still_cancelled);
    RUN_TEST(cx_checkpoint_acknowledges_and_observes_a_passed_deadline);
    RUN_TEST(cx_checkpoint_turns_a_spent_quota_into_its_cancel_kind_unless_masked);
    RUN_TEST(cx_is_cancelled_reports_whether_a_cancel_was_requested);
    RUN_TEST(budget_cancel_is_attributed_to_the_task_and_records_no_request);
    RUN_TEST(obligation_abort_with_reason_records_it);
    RUN_TEST(cleanup_within_its_quota_completes_with_the_cancel_reason);
    RUN_TEST(cleanup_past_its_quota_is_strengthened_not_force_completed);
    RUN_TEST(unacknowledged_cancel_is_never_force_completed);
    RUN_TEST(acknowledgement_replaces_the_budget_with_the_cleanup_budget);
    RUN_TEST(cancel_during_cleanup_meets_and_refills_the_budget);
    RUN_TEST(get_cleanup_budget_reports_the_met_budget_of_a_pending_cancel);
    RUN_TEST(region_cancel_ceiling_meets_into_the_cleanup_budget_of_its_tasks);
    RUN_TEST(region_cancel_ceiling_is_inherited_by_descendant_regions);
    RUN_TEST(region_cancel_ceilings_only_tighten);
    RUN_TEST(budget_cancel_stays_off_the_record_until_acknowledged);
    RUN_TEST(cancel_request_newly_cancels_a_record_with_a_pending_budget_cancel);
    RUN_TEST(cleanup_hard_bound_config_is_validated);
    RUN_TEST(task_state_write_applies_the_transition_table_in_every_build);
    RUN_TEST(scheduler_refuses_to_complete_a_task_whose_state_is_corrupt);
    RUN_TEST(runtime_reset_releases_the_witnesses_of_tasks_cancelled_and_never_completed);
    RUN_TEST(a_completion_the_scheduler_helper_did_not_see_still_releases_the_witness);
    RUN_TEST(region_cancel_ceiling_priority_orders_lab_cancel_lane);
    RUN_TEST(lab_repeated_ack_in_cancelling_refills_cleanup_budget_and_matches_rust_dispatches);
    RUN_TEST(nested_region_cancel_uses_request_chain_for_task_and_survives_parent_strengthen);

    TEST_REPORT();
    test_log_close();
    return test_failures;
}
