/*
 * cancellation.c — cancellation propagation, checkpoints, and bounded cleanup
 *
 * Implements the cancellation protocol:
 *   Running → CancelRequested → Cancelling → Finalizing → Completed
 *
 * Tasks observe cancellation via asx_checkpoint(), which transitions
 * CancelRequested → Cancelling and applies the cleanup budget.
 * The scheduler enforces budget exhaustion and phase completion.
 *
 * SPDX-License-Identifier: MIT
 */

#include "runtime_internal.h"
#include <asx/asx.h>
#include <asx/core/cancel.h>
#include <asx/core/ghost.h>
#include <asx/core/transition.h>
#include <asx/runtime/runtime.h>

static uint64_t asx_trace_task_transition_aux(asx_task_state from, asx_task_state to) {
    return ((uint64_t)(uint32_t)from << 32) | (uint64_t)(uint32_t)to;
}

/* -------------------------------------------------------------------
 * Task cancel request
 * ------------------------------------------------------------------- */

/* The time a cancel reason is stamped with: the runtime clock, or the
 * virtual clock when no clock hook is installed, of the kernel `k` of the
 * entity cancelled (kernel 0 for a handle no runtime holds, which read the
 * clock before, too). */
asx_time asx_cancel_now_internal(const asx_kernel *k) {
    return asx_kernel_now_or_virtual_internal(k != NULL ? k : g_kernels[0]);
}

asx_cancel_reason asx_cancel_reason_default_internal(const asx_kernel *k, asx_cancel_kind kind,
                                                     const char *message) {
    asx_cancel_reason r;
    memset(&r, 0, sizeof(r)); /* no cause, not truncated */
    r.kind = kind;
    r.origin_region = k != NULL ? asx_region_handle_for_slot(k, 0u) : ASX_INVALID_ID;
    r.origin_task = ASX_INVALID_ID;
    r.timestamp = (asx_time)1000000000u;
    r.message = message;
    return r;
}

void asx_region_trace_cancel_of_gone_internal(asx_region_id region,
                                              const asx_cancel_reason *reason) {
    asx_trace_payload payload = {0};
    payload.text = NULL;
    payload.reason = reason;
    asx_trace_emit_payload_internal(asx_kernel_of(region), ASX_TRACE_REGION_CANCELLED, region,
                                    (uint64_t)reason->kind, &payload);
}

asx_cancel_reason asx_region_close_reason_internal(const asx_kernel *k) {
    static const char message[] = "owned child region body finished";
    return asx_cancel_reason_default_internal(k, ASX_CANCEL_USER, message);
}

static int reason_same(const asx_cancel_reason *a, const asx_cancel_reason *b) {
    return a->kind == b->kind && a->timestamp == b->timestamp &&
           a->origin_region == b->origin_region && a->origin_task == b->origin_task &&
           a->message == b->message && a->cause == b->cause && a->truncated == b->truncated;
}

static int budget_same(const asx_budget *a, const asx_budget *b) {
    return a->deadline == b->deadline && a->poll_quota == b->poll_quota &&
           a->cost_quota == b->cost_quota && a->priority == b->priority;
}

/* The cancel-lane priority a request publishes once it changed the record:
 * a region request's cleanup priority met with the region's shutdown ceiling
 * (cancel_request, state.rs:7829-7874; bd-zwre), even when a pending Cx reason
 * strengthened the record's; a direct request's own cleanup priority (the lab
 * driver's cancel_task); and a handle abort's record-met cleanup budget
 * priority (request_cancel_for_handle, record/task.rs:1025). */
static uint8_t request_lane_priority(const asx_task_slot *t, const asx_cancel_reason *requested,
                                     asx_cancel_source source) {
    if (source == ASX_CANCEL_SRC_HANDLE) return t->cleanup_budget.priority;
    return asx_cancel_cleanup_budget_for_internal(requested->kind, t, source).priority;
}

/* The reason the task's Cx sees: the record's, or one the Cx kept over it
 * (a stronger budget reason not yet reconciled into it, or the Cx's own
 * on a tie). */
static const asx_cancel_reason *task_cx_reason(const asx_task_slot *t) {
    return t->cx_reason_ahead ? &t->cx_cancel_reason : &t->cancel_reason;
}

void asx_task_reconcile_cx_reason_internal(asx_task_slot *t) {
    asx_budget cleanup;
    if (!t->cx_reason_ahead) return;
    /* reconcile_checkpoint_cancel (record/task.rs:1096-1153): the record's
     * reason strengthened by the Cx's, the cleanup budgets met (a task
     * already cleaning up takes the met budget). */
    cleanup = asx_cancel_cleanup_budget(t->cx_cancel_reason.kind);
    t->cancel_reason = asx_cancel_strengthen(&t->cancel_reason, &t->cx_cancel_reason);
    /* The Cx keeps its own reason: a tie leaves the record's, and the two
     * still differ. */
    t->cx_reason_ahead = (uint8_t)!reason_same(&t->cancel_reason, &t->cx_cancel_reason);
    t->cleanup_budget = asx_budget_meet(&t->cleanup_budget, &cleanup);
    if (t->cleanup_applied) t->budget = t->cleanup_budget;
    if (asx_budget_polls(&t->cleanup_budget) < t->cleanup_polls_remaining) {
        t->cleanup_polls_remaining = asx_budget_polls(&t->cleanup_budget);
    }
}

void asx_task_complete_cx_reason_internal(asx_task_slot *t) {
    /* The outcome carries the Cx's reason: the join result is classified
     * with the completion Cx, cancellation-dominant (run_state_task_to_
     * terminal, runtime/state.rs:94-116). The record is reconciled first;
     * then it takes the Cx's own reason, which a tie may have left
     * different (fuzz findings gen-145-163, gen-294-194). */
    asx_task_reconcile_cx_reason_internal(t);
    if (!t->cx_reason_ahead) return;
    t->cancel_reason = t->cx_cancel_reason;
    t->cx_reason_ahead = 0u;
}

asx_status asx_task_materialize_cancel_internal(asx_task_slot *t) {
    const asx_kernel *k = asx_kernel_of(t->region);
    asx_task_id id = asx_task_handle_for_slot(k, (uint32_t)(t - k->tasks));
    asx_task_reconcile_cx_reason_internal(t);
    if (!t->cancel_unmaterialized) return ASX_OK;
    /* Created or Running → CancelRequested in one step
     * (reconcile_checkpoint_cancel, record/task.rs:1104-1122). */
    if (t->state == ASX_TASK_CREATED || t->state == ASX_TASK_RUNNING) {
        asx_task_state from = t->state;
        asx_status st = asx_task_set_state_internal(t, id, ASX_TASK_CANCEL_REQUESTED);
        if (st != ASX_OK) return st;
        asx_trace_emit_internal(asx_kernel_of(id), ASX_TRACE_TASK_TRANSITION, (uint64_t)id,
                                asx_trace_task_transition_aux(from, ASX_TASK_CANCEL_REQUESTED));
    }
    t->cancel_unmaterialized = 0;
    t->cancel_epoch++;
    {
        asx_cancel_witness_id witness = ASX_INVALID_ID;
        asx_status w_st_ = asx_cancel_witness_create(&witness, id, &t->cancel_reason);
        (void)w_st_;
        t->cancel_witness = witness;
    }
    return ASX_OK;
}

asx_status asx_task_cancel_reason_internal(asx_task_id id, const asx_cancel_reason *reason,
                                           asx_cancel_source source) {
    asx_task_slot *t;
    asx_status st;
    asx_budget cleanup;
    asx_cancel_reason merged;
    asx_budget prior_cleanup = asx_budget_infinite();
    const asx_cancel_reason *requested = reason;
    int cx_reason_changed = 1; /* a first request newly cancels the Cx */

    if (reason == NULL) return ASX_E_INVALID_ARGUMENT;

    st = asx_task_slot_lookup(id, &t);
    if (st != ASX_OK) return st;

    /* Already cancelled or terminal — strengthen if in cancel phase */
    if (asx_task_is_terminal(t->state)) { return ASX_OK; /* no-op for completed tasks */ }

    /* A budget cancel the task raises itself stays off its record until a
     * checkpoint acknowledges it (Rust sets it on the Cx only; bd-mex3). */
    if (!t->cancel_pending && source == ASX_CANCEL_SRC_BUDGET &&
        (t->state == ASX_TASK_RUNNING || t->state == ASX_TASK_CREATED)) {
        t->cancel_pending = 1;
        t->cancel_unmaterialized = 1;
        /* Raised by the task itself: no cancel waker fires, so idle
         * handling must not wake it either. */
        t->cancel_polled = 1;
        t->cancel_reason = *reason;
        cleanup = asx_cancel_cleanup_budget(reason->kind);
        t->cleanup_budget = cleanup;
        t->cleanup_applied = 0;
        t->cleanup_polls_remaining = asx_budget_polls(&cleanup);
        return ASX_OK;
    }

    /* A request from outside meets such a cancel while the record is still
     * Running: it newly cancels the record, its reason strengthened by the
     * pending one, the cleanup budgets met (request_cancel_with_budget_and_
     * publication, record/task.rs:716-722). */
    if (t->cancel_pending && t->cancel_unmaterialized && source != ASX_CANCEL_SRC_BUDGET) {
        asx_cancel_reason cx_after;
        merged = asx_cancel_strengthen(reason, &t->cancel_reason);
        /* The Cx was already cancel-requested: it takes the record's new
         * reason only if that strengthens its own (record/task.rs:839-850),
         * and its cancel waker becomes due only then (:716-725, 840-866;
         * bd-yx6l). A tie (equal severity and timestamp, say the owner's
         * Deadline over the task's own) keeps the Cx's reason, which then
         * differs from the record's (fuzz finding gen-249-119). */
        cx_after = asx_cancel_strengthen(&t->cancel_reason, &merged);
        cx_reason_changed = !reason_same(&cx_after, &t->cancel_reason);
        if (!reason_same(&cx_after, &merged)) {
            t->cx_cancel_reason = cx_after;
            t->cx_reason_ahead = 1u;
        }
        prior_cleanup = t->cleanup_budget;
        reason = &merged;
        t->cancel_pending = 0;
        t->cancel_unmaterialized = 0;
    }

    /* A budget cancel the task raises once its record holds a request
     * strengthens its Cx's reason only (the lab's poll-quota check,
     * lab/runtime.rs:4661-4669, and a masked checkpoint write cx_inner);
     * the record keeps its reason and cleanup budget until a checkpoint
     * acknowledges it (asx_task_materialize_cancel_internal) or a request
     * is strengthened by it (fuzz findings gen-113-192, gen-125-92). */
    if (t->cancel_pending && !t->cancel_unmaterialized && source == ASX_CANCEL_SRC_BUDGET) {
        asx_cancel_reason cx = asx_cancel_strengthen(task_cx_reason(t), reason);
        t->cx_cancel_reason = cx;
        t->cx_reason_ahead = (uint8_t)!reason_same(&cx, &t->cancel_reason);
        return ASX_OK;
    }

    if (t->cancel_pending) {
        /* Strengthen: the winning reason replaces the current one whole
         * (Rust CancelReason::strengthen). Every request's cleanup budget
         * is met into the task's, whether or not the reason changes, and
         * a task already cleaning up takes the met budget as its budget,
         * its quota refilled (record/task.rs:735-800). Strengthening
         * records no trace event: Rust has no strengthen event
         * (state.rs:7794). The Cx's reason first strengthens the request,
         * its cleanup budget met in when it does (:716-722); the Cx then
         * takes the record's new reason only if that strengthens its own
         * (:839-850), so a tie leaves the two different. */
        asx_cancel_reason cx_before = *task_cx_reason(t);
        asx_cancel_reason request = *reason;
        asx_cancel_reason winner;
        asx_cancel_reason cx_after;
        asx_cancel_reason folded;
        asx_budget met;
        int reason_changed;
        int cx_changed;
        int budget_changed;
        cleanup = asx_cancel_cleanup_budget_for_internal(reason->kind, t, source);
        folded = asx_cancel_strengthen(reason, &cx_before);
        if (!reason_same(&folded, reason)) {
            asx_budget cx_cleanup = asx_cancel_cleanup_budget(cx_before.kind);
            cleanup = asx_budget_meet(&cleanup, &cx_cleanup);
            request = folded;
        }
        winner = asx_cancel_strengthen(&t->cancel_reason, &request);
        reason_changed = !reason_same(&winner, &t->cancel_reason);
        cx_after = asx_cancel_strengthen(&cx_before, &winner);
        cx_changed = !reason_same(&cx_after, &cx_before);
        t->cx_cancel_reason = cx_after;
        t->cx_reason_ahead = (uint8_t)!reason_same(&cx_after, &winner);
        met = asx_budget_meet(&t->cleanup_budget, &cleanup);
        budget_changed = !budget_same(&met, &t->cleanup_budget);
        t->cleanup_budget = met;
        if (t->cleanup_applied) t->budget = t->cleanup_budget;
        if (asx_budget_polls(&t->cleanup_budget) < t->cleanup_polls_remaining) {
            t->cleanup_polls_remaining = asx_budget_polls(&t->cleanup_budget);
        }
        t->cancel_reason = winner;
        /* The epoch stays: Rust bumps it on the first request only
         * (record/task.rs:803-809). A change schedules the task on the
         * cancel lane under lab dispatch (state.rs:3426-3448); a change of
         * the Cx's reason also reaches its cancel waker (record/task.rs:
         * 840-866), a plain wake outside it. */
        if (asx_lab_dispatch_active() && source != ASX_CANCEL_SRC_BUDGET) {
            if (reason_changed || budget_changed) {
                asx_lab_schedule_cancel(t, request_lane_priority(t, requested, source));
            }
            if (cx_changed || t->cancel_wakers_pending) {
                t->cancel_wakers_pending = 0u;
                asx_lab_cancel_wake(t);
            }
        } else if (!asx_lab_dispatch_active() && (cx_changed || t->cancel_wakers_pending)) {
            t->cancel_wakers_pending = 0u;
            asx_task_wake_slot_internal(t);
        }
        return ASX_OK;
    }

    /* First cancel signal: Created or Running → CancelRequested in one
     * step, a task not yet polled included (request_cancel*,
     * record/task.rs:803-816). */
    if (t->state != ASX_TASK_RUNNING && t->state != ASX_TASK_CREATED) {
        return ASX_E_INVALID_STATE;
    }

    {
        asx_task_state from = t->state;
        st = asx_task_set_state_internal(t, id, ASX_TASK_CANCEL_REQUESTED);
        if (st != ASX_OK) return st;
        asx_trace_emit_internal(asx_kernel_of(id), ASX_TRACE_TASK_TRANSITION, (uint64_t)id,
                                asx_trace_task_transition_aux(from, ASX_TASK_CANCEL_REQUESTED));
    }

    t->cancel_pending = 1;
    t->cancel_polled = 0;
    t->cancel_reason = *reason;
    t->cancel_epoch = 1;

    cleanup = asx_cancel_cleanup_budget_for_internal(reason->kind, t, source);
    /* Met with a merged pending budget cancel's (identity otherwise). */
    t->cleanup_budget = asx_budget_meet(&cleanup, &prior_cleanup);
    t->cleanup_applied = 0;
    t->cleanup_polls_remaining = asx_budget_polls(&t->cleanup_budget);

    /* Cancellation must be observed: a parked task becomes runnable so it
     * can reach a checkpoint and run its bounded cleanup. Under lab
     * dispatch the task goes to the cancel lane (request_lane_priority: a
     * region's or direct request's own cleanup priority even when a pending
     * budget cancel strengthened the record; fuzz finding gen-258-59),
     * then its cancel waker fires (Rust: the driver's or the region's
     * schedule_cancel, then the CancelTaskWaker); a budget cancel the task
     * raised itself schedules nothing. */
    if (asx_lab_dispatch_active()) {
        if (source != ASX_CANCEL_SRC_BUDGET) {
            asx_lab_schedule_cancel(t, request_lane_priority(t, requested, source));
            if (cx_reason_changed || t->cancel_wakers_pending) {
                t->cancel_wakers_pending = 0u;
                asx_lab_cancel_wake(t);
            }
        }
    } else {
        asx_sweep_cancel_woke_internal(asx_kernel_of(id), t);
    }

    /* Create a cancel witness to track this cancellation's lifecycle */
    {
        asx_cancel_witness_id witness = ASX_INVALID_ID;
        asx_status w_st_ = asx_cancel_witness_create(&witness, id, &t->cancel_reason);
        (void)w_st_;
        t->cancel_witness = witness;
    }

    /* A newly cancelled task (vocabulary cancel.requested). Rust records it
     * only where a region or policy cancels tasks (cancel_request,
     * state.rs:7864; cancel_sibling_tasks, :7502); a direct task cancel
     * (RuntimeState::cancel_task, :3429) or a handle abort records none.
     * The event carries the request's own reason, not the one a pending
     * budget cancel strengthened it to (state.rs:7861-7864; fuzz finding
     * gen-50-10). */
    if (source == ASX_CANCEL_SRC_REGION) {
        asx_trace_payload payload = {0};
        payload.text = NULL;
        payload.reason = requested;
        asx_trace_emit_payload_internal(asx_kernel_of(id), ASX_TRACE_CANCEL_REQUEST, (uint64_t)id,
                                        (uint64_t)requested->kind, &payload);
    }

    return ASX_OK;
}

asx_status asx_task_cancel(asx_task_id id, asx_cancel_kind kind) {
    asx_task_slot *t;
    asx_status st = asx_task_slot_lookup(id, &t);
    if (st != ASX_OK) return st;
    /* No requester given: the cancel originates at the task's own region. */
    return asx_task_cancel_with_origin(id, kind, t->region, ASX_INVALID_ID);
}

/* -------------------------------------------------------------------
 * Cancel with origin attribution (for propagation traceability)
 * ------------------------------------------------------------------- */

asx_status asx_task_cancel_with_origin(asx_task_id id, asx_cancel_kind kind,
                                       asx_region_id origin_region, asx_task_id origin_task) {
    asx_cancel_reason reason;
    reason.kind = kind;
    reason.origin_region = origin_region;
    reason.origin_task = origin_task;
    reason.timestamp = asx_cancel_now_internal(asx_kernel_of(id));
    reason.message = NULL;
    reason.cause = NULL;
    reason.truncated = 0;
    return asx_task_cancel_reason_internal(id, &reason, ASX_CANCEL_SRC_DIRECT);
}

asx_status asx_task_cancel_with_reason(asx_task_id id, const asx_cancel_reason *reason) {
    return asx_task_cancel_reason_internal(id, reason, ASX_CANCEL_SRC_DIRECT);
}

asx_status asx_task_abort_request(asx_task_id target, const asx_cancel_reason *reason) {
    asx_task_slot *t;
    asx_status st;
    if (reason == NULL) return ASX_E_INVALID_ARGUMENT;
    st = asx_task_slot_lookup(target, &t);
    if (st != ASX_OK) return st;
    if (asx_task_is_terminal(t->state)) {
        /* Rust strengthens the target Cx's reason at once
         * (apply_or_defer_cancel_reason, task_handle.rs:518-520): a task
         * that ended cancelled and is not joined yet reports the stronger
         * reason through its join (closed_reason, :1016). */
        if (asx_outcome_severity_of(&t->outcome) == ASX_OUTCOME_CANCELLED) {
            t->cancel_reason = asx_cancel_strengthen(&t->cancel_reason, reason);
        }
        return ASX_OK;
    }
    if (asx_lab_dispatch_active()) return asx_lab_handle_cancel_command(t, reason);
    return asx_task_cancel_reason_internal(target, reason, ASX_CANCEL_SRC_HANDLE);
}

asx_status asx_task_cancel_budget_internal(asx_task_id id, asx_cancel_kind kind, asx_time at) {
    asx_task_slot *t;
    asx_cancel_reason reason;
    asx_status st = asx_task_slot_lookup(id, &t);
    if (st != ASX_OK) return st;
    reason.kind = kind;
    reason.origin_region = t->region;
    reason.origin_task = id;
    reason.timestamp = at;
    reason.message = NULL;
    reason.cause = NULL;
    reason.truncated = 0;
    return asx_task_cancel_reason_internal(id, &reason, ASX_CANCEL_SRC_BUDGET);
}

/* -------------------------------------------------------------------
 * Region-wide propagation
 * ------------------------------------------------------------------- */

/* Region subtree scratch: parent-first slot order (see lifecycle.c), and
 * the reason each subtree region's tasks are cancelled with. */
static uint32_t g_propagate_slots[ASX_MAX_REGIONS];
static asx_cancel_reason g_propagate_reasons[ASX_MAX_REGIONS];
/* asx_region_cancel: immutable stored parent-cause pointer per subtree entry
 * (allocated on first descendant from k->cancel_causes so it outlives the
 * call and later strengthening), and each region's position in subtree order. */
static const asx_cancel_reason *g_propagate_stored[ASX_MAX_REGIONS];
static uint32_t g_propagate_pos[ASX_MAX_REGIONS];

/* Cancel every live task of the subtree (rooted at subtree entry 0) with
 * its region's reason from g_propagate_reasons. Under lab dispatch the
 * tasks' cancel wakes fire after all of them are cancelled, as Rust
 * dispatches a region cancel's wakes after the cancel (run.rs driver). */
/* Task slots of the live tasks in a region, in membership order. */
static uint32_t g_member_order[ASX_MAX_TASKS];

static uint32_t cancel_subtree_tasks(asx_kernel *k, uint32_t n) {
    uint32_t r;
    uint32_t i;
    uint32_t count = 0;
    asx_lab_cancel_batch_begin();
    for (r = 0; r < n; r++) {
        uint32_t key = asx_handle_index(asx_region_handle_for_slot(k, g_propagate_slots[r]));
        uint32_t m = 0;
        uint32_t mi;
        /* Rust visits a region's tasks in its Membership's insertion order
         * (record/region.rs:341-350, state.rs:7811-7830), not by slot. */
        for (i = 0; i < k->task_count; i++) {
            ASX_CHECKPOINT_WAIVER("kernel-propagation: single-pass cancel sweep bounded by "
                                  "k->task_count <= ASX_MAX_TASKS; O(1) per iteration");
            asx_task_slot *t = &k->tasks[i];
            uint32_t j;

            if (!t->alive) continue;
            if (asx_handle_index(t->region) != key) continue;
            if (asx_task_is_terminal(t->state)) continue;
            for (j = m; j > 0u && k->tasks[g_member_order[j - 1u]].member_seq > t->member_seq;
                 j--) {
                ASX_CHECKPOINT_WAIVER("bounded: insertion into <= ASX_MAX_TASKS entries");
                g_member_order[j] = g_member_order[j - 1u];
            }
            g_member_order[j] = i;
            m++;
        }
        for (mi = 0; mi < m; mi++) {
            ASX_CHECKPOINT_WAIVER("bounded: m <= ASX_MAX_TASKS");
            if (asx_task_cancel_reason_internal(asx_task_handle_for_slot(k, g_member_order[mi]),
                                                &g_propagate_reasons[r],
                                                ASX_CANCEL_SRC_REGION) == ASX_OK) {
                count++;
            }
        }
    }
    asx_lab_cancel_batch_end();
    return count;
}

/* A descendant's reason (state.rs:7737-7748): ParentCancelled, attributed
 * to its immediate parent, stamped with the request's time, caused by the
 * parent's reason under the chain bounds (with_cause_limited). */
static void parent_cancelled_reason(asx_cancel_reason *out, asx_region_id parent,
                                    const asx_cancel_reason *parent_reason, asx_time timestamp) {
    out->kind = ASX_CANCEL_PARENT;
    out->origin_region = parent;
    out->origin_task = ASX_INVALID_ID;
    out->timestamp = timestamp;
    out->message = NULL;
    out->truncated = 0;
    asx_cancel_reason_with_cause_limited(out, parent_reason);
}

uint32_t asx_cancel_propagate(asx_region_id region, asx_cancel_kind kind) {
    asx_kernel *k = asx_kernel_of(region);
    uint32_t r;
    uint32_t n;
    asx_time now = asx_cancel_now_internal(k);

    /* Task-only structured cancellation: the region's own tasks receive
     * `kind`, attributed to the region; tasks of each descendant region a
     * ParentCancelled reason caused by its parent's. Regions stay open (see
     * asx_region_cancel for the region-level cancel). Parent-first order
     * keeps attribution and trace order deterministic. */
    n = asx_region_subtree_internal(region, g_propagate_slots, ASX_MAX_REGIONS);
    for (r = 0; r < n; r++) {
        ASX_CHECKPOINT_WAIVER("bounded: n <= ASX_MAX_REGIONS");
        if (r == 0u) {
            g_propagate_reasons[0].kind = kind;
            g_propagate_reasons[0].origin_region = region;
            g_propagate_reasons[0].origin_task = ASX_INVALID_ID;
            g_propagate_reasons[0].timestamp = now;
            g_propagate_reasons[0].message = NULL;
            g_propagate_reasons[0].cause = NULL;
            g_propagate_reasons[0].truncated = 0;
        } else {
            /* No cause chain here: these reasons live in scratch storage
             * that the next propagation reuses. */
            parent_cancelled_reason(&g_propagate_reasons[r],
                                    k->regions[g_propagate_slots[r]].parent_id, NULL, now);
        }
    }
    return cancel_subtree_tasks(k, n);
}

asx_status asx_region_cancel(asx_region_id region, const asx_cancel_reason *reason,
                             uint32_t *out_cancelled) {
    asx_kernel *k = asx_kernel_of(region);
    asx_region_slot *root;
    uint32_t r;
    uint32_t n;
    uint32_t count;
    asx_region_id settle_regions[ASX_MAX_REGIONS];
    asx_status st;

    if (reason == NULL) return ASX_E_INVALID_ARGUMENT;
    st = k != NULL ? asx_region_slot_lookup(region, &root) : ASX_E_NOT_FOUND;
    if (st != ASX_OK) return st;

    /* Rust RuntimeState::cancel_request (state.rs:7625-7900). First pass,
     * parent-first: each region's reason, its region.cancelled event (every
     * call), the close transition or a strengthened reason, a parent's ceiling. */
    n = asx_region_subtree_internal(region, g_propagate_slots, ASX_MAX_REGIONS);
    for (r = 0; r < n; r++) {
        ASX_CHECKPOINT_WAIVER("bounded: n <= ASX_MAX_REGIONS");
        uint32_t slot = g_propagate_slots[r];
        asx_region_slot *rs = &k->regions[slot];
        asx_region_id rid = asx_region_handle_for_slot(k, slot);
        asx_trace_payload payload = {0};

        settle_regions[r] = rid;
        if (r != 0u) asx_region_ceiling_inherit_internal(k, rs);
        g_propagate_pos[slot] = r;
        g_propagate_stored[r] = NULL;
        if (r == 0u) {
            g_propagate_reasons[0] = *reason;
        } else {
            /* Rust's region_reasons map (state.rs:7692-7753, bd-j7i9): each
             * descendant chains from an immutable copy of its parent's reason
             * of THIS request (allocated in k->cancel_causes on first child so
             * later parent strengthening or reclaim never mutates it), used
             * for region.cancelled, region state, cancel.requested and tasks. */
            uint32_t pslot = asx_handle_slot(rs->parent_id);
            uint32_t ppos = g_propagate_pos[pslot];
            if (g_propagate_stored[ppos] == NULL) {
                g_propagate_stored[ppos] =
                    asx_cancel_cause_store_internal(k, &g_propagate_reasons[ppos],
                                                    &k->regions[pslot].cancel_reason);
            }
            parent_cancelled_reason(&g_propagate_reasons[r], rs->parent_id,
                                    g_propagate_stored[ppos], reason->timestamp);
        }
        payload.text = NULL;
        payload.reason = &g_propagate_reasons[r];
        asx_trace_emit_payload_internal(k, ASX_TRACE_REGION_CANCELLED, rid,
                                        (uint64_t)g_propagate_reasons[r].kind, &payload);

        if (rs->state == ASX_REGION_CLOSED) continue;
        if (!rs->cancel_requested) {
            rs->cancel_reason = g_propagate_reasons[r];
            rs->cancel_requested = 1;
        } else {
            rs->cancel_reason = asx_cancel_strengthen(&rs->cancel_reason, &g_propagate_reasons[r]);
        }
        if (rs->state == ASX_REGION_OPEN && !rs->poisoned) {
            (void)asx_ghost_check_region_transition(rid, rs->state, ASX_REGION_CLOSING);
            rs->state = ASX_REGION_CLOSING;
            asx_trace_emit_internal(k, ASX_TRACE_REGION_CLOSE, rid, 0);
        }
    }

    /* Second pass: every live task takes its region's reason. */
    count = cancel_subtree_tasks(k, n);

    /* Third pass: regions already without live work finalize now; the
     * others close as their last task completes. A finalizer may cancel
     * another tree, reusing propagation scratch, so use call-local handles
     * and validate them again in case a closed slot has been reclaimed. */
    for (r = 0; r < n; r++) {
        ASX_CHECKPOINT_WAIVER("bounded: n <= ASX_MAX_REGIONS");
        asx_region_slot *rs;
        if (asx_region_slot_lookup(settle_regions[r], &rs) != ASX_OK) continue;
        if (rs->task_count == 0u && rs->child_count == 0u) {
            asx_region_advance_internal(settle_regions[r]);
        }
    }

    if (out_cancelled != NULL) *out_cancelled = count;
    return ASX_OK;
}

asx_status asx_region_get_cancel_reason(asx_region_id region, asx_cancel_reason *out) {
    asx_region_slot *rs;
    asx_status st;
    if (out == NULL) return ASX_E_INVALID_ARGUMENT;
    st = asx_region_slot_lookup(region, &rs);
    if (st != ASX_OK) return st;
    if (!rs->cancel_requested) return ASX_E_NOT_FOUND;
    *out = rs->cancel_reason;
    return ASX_OK;
}

/* -------------------------------------------------------------------
 * Task checkpoint
 * ------------------------------------------------------------------- */

/* Cleanup polls left: the cleanup budget's quota until the acknowledgement
 * applies it, then what is left of the task's budget; under the opt-in
 * hard bound, the force-completion counter. */
static uint32_t cleanup_polls_left(const asx_task_slot *t) {
    if (asx_cleanup_hard_bound_internal(asx_kernel_of(t->region))) {
        return t->cleanup_polls_remaining;
    }
    return t->cleanup_applied ? t->budget.poll_quota : asx_budget_polls(&t->cleanup_budget);
}

asx_status asx_checkpoint(asx_task_id self, asx_checkpoint_result *out) {
    asx_task_slot *t;
    asx_status st;
    asx_cancel_reason before;
    int was_pending;
    int budget_cancel = 0;
    int reason_changed;

    if (out == NULL) return ASX_E_INVALID_ARGUMENT;

    st = asx_task_slot_lookup(self, &t);
    if (st != ASX_OK) return st;
    before = *task_cx_reason(t);
    was_pending = t->cancel_pending;

    /* Budget deadline observed inline, between scheduler polls, as Rust's
     * checkpoint does (checkpoint_budget_exhaustion, cx.rs:3112-3130): a
     * passed deadline is a DEADLINE candidate stamped now, strengthening a
     * cancel already pending. Only a first cancel of a task with a deadline
     * timer (not a cleanup task) is stamped with the deadline, as the timer. */
    if (t->budget.deadline != ASX_TIME_INFINITE && !asx_task_is_terminal(t->state)) {
        asx_time now = asx_cancel_now_internal(asx_kernel_of(self));
        if (now >= t->budget.deadline) {
            asx_time stamp = t->budget.deadline;
            if (asx_lab_dispatch_active() || t->cancel_pending || t->cleanup_only) stamp = now;
            st = asx_task_cancel_budget_internal(self, ASX_CANCEL_DEADLINE, stamp);
            (void)st;
            budget_cancel = 1;
        }
    }

    /* A quota already spent to zero (the current poll took the last unit:
     * the scheduler charges before polling, as Rust's lab does) or a spent
     * cost quota cancels the task, attributed to it and stamped now, even
     * inside a masked section, and strengthens a cancel already pending
     * (Rust Cx::checkpoint, cx.rs:2824-2836, checkpoint_budget_exhaustion,
     * :3112-3160; fuzz findings gen-1-16 and gen-1-73, bd-ij9w). */
    if (!asx_task_is_terminal(t->state)) {
        if (t->budget.poll_quota == 0u) {
            st = asx_task_cancel_budget_internal(self, ASX_CANCEL_POLL_QUOTA,
                                                 asx_cancel_now_internal(asx_kernel_of(self)));
            (void)st;
            budget_cancel = 1;
        } else if (t->budget.cost_quota == 0u) {
            st = asx_task_cancel_budget_internal(self, ASX_CANCEL_COST_BUDGET,
                                                 asx_cancel_now_internal(asx_kernel_of(self)));
            (void)st;
            budget_cancel = 1;
        }
    }
    /* A budget cancel that changed the reason leaves the task's cancel
     * waker due; it fires with the poll's acknowledgement, even when the
     * poll completes the task (cx.rs:2834-2840, record/task.rs:1227-1233,
     * lab/runtime.rs:5011). */
    reason_changed = !was_pending || !reason_same(&before, task_cx_reason(t));
    if (budget_cancel && t->cancel_pending && reason_changed) t->cancel_wakers_pending = 1u;

    out->masked = 0;

    /* Not cancelled — report clean status */
    if (!t->cancel_pending) {
        out->cancelled = 0;
        out->phase = ASX_CANCEL_PHASE_REQUESTED; /* unused when not cancelled */
        out->polls_remaining = 0;
        out->kind = ASX_CANCEL_USER;
        return ASX_OK;
    }

    /* Masked: the cancel stays pending and unacknowledged. */
    if (t->mask_depth > 0u) {
        out->cancelled = 0;
        out->masked = 1;
        out->phase = t->cancel_phase;
        out->polls_remaining = cleanup_polls_left(t);
        out->kind = task_cx_reason(t)->kind;
        return ASX_OK;
    }

    /* A budget cancel the record has not taken: acknowledging reconciles
     * it into the record first (Running → CancelRequested, no event; or a
     * Cx reason ahead of the record strengthens it). */
    st = asx_task_materialize_cancel_internal(t);
    if (st != ASX_OK) return st;

    /* Transition CancelRequested → Cancelling on first checkpoint */
    if (t->state == ASX_TASK_CANCEL_REQUESTED) {
        asx_task_state from = t->state;
        st = asx_task_set_state_internal(t, self, ASX_TASK_CANCELLING);
        if (st != ASX_OK) return st;
        t->cancel_phase = ASX_CANCEL_PHASE_CANCELLING;
        {
            asx_status w_st_ =
                asx_cancel_witness_advance(t->cancel_witness, ASX_CANCEL_PHASE_CANCELLING);
            (void)w_st_;
        }
        asx_trace_emit_internal(asx_kernel_of(self), ASX_TRACE_TASK_TRANSITION, (uint64_t)self,
                                asx_trace_task_transition_aux(from, ASX_TASK_CANCELLING));
    }

    out->cancelled = 1;
    out->phase = t->cancel_phase;
    out->polls_remaining = cleanup_polls_left(t);
    out->kind = t->cancel_reason.kind;
    /* Every unmasked observation acknowledges (Rust's checkpoint sets
     * cancel_acknowledged each time, cx.rs:2842-2844); the scheduler
     * consumes it after the poll. */
    if (t->in_poll) t->lab_ack_in_poll = 1u;

    /* The cleanup budget becomes the task's budget when this poll
     * returns (asx_task_apply_cleanup_budget_internal), as Rust applies
     * the acknowledgement after the poll. */

    return ASX_OK;
}

/* -------------------------------------------------------------------
 * Cancel masking (deferred acknowledgement for critical sections)
 * ------------------------------------------------------------------- */

asx_status asx_task_mask(asx_task_id self) {
    asx_task_slot *t;
    asx_status st = asx_task_slot_lookup(self, &t);
    if (st != ASX_OK) return st;
    if (asx_task_is_terminal(t->state)) return ASX_E_INVALID_STATE;
#ifndef ASX_MUTANT_MASK_ACCEPTS_EXCESS_DEPTH
    if (t->mask_depth >= ASX_MAX_MASK_DEPTH) return ASX_E_INVALID_STATE;
#endif
    t->mask_depth++;
    return ASX_OK;
}

asx_status asx_task_unmask(asx_task_id self) {
    asx_task_slot *t;
    asx_status st = asx_task_slot_lookup(self, &t);
    if (st != ASX_OK) return st;
    if (t->mask_depth == 0u) return ASX_E_INVALID_STATE;
    t->mask_depth--;
    return ASX_OK;
}

asx_status asx_task_masked(asx_task_id self, asx_task_poll_fn body, void *user_data) {
    asx_status st;
    asx_status body_status;

    if (body == NULL) return ASX_E_INVALID_ARGUMENT;
    st = asx_task_mask(self);
    if (st != ASX_OK) return st;
    body_status = body(user_data, self);
#ifndef ASX_MUTANT_MASKED_SKIP_UNMASK
    st = asx_task_unmask(self);
    if (st != ASX_OK) return st;
#endif
    return body_status;
}

asx_status asx_task_mask_depth(asx_task_id id, uint32_t *out_depth) {
    asx_task_slot *t;
    asx_status st;
    if (out_depth == NULL) return ASX_E_INVALID_ARGUMENT;
    st = asx_task_slot_lookup(id, &t);
    if (st != ASX_OK) return st;
    *out_depth = t->mask_depth;
    return ASX_OK;
}

/* -------------------------------------------------------------------
 * Task finalize (Cancelling → Finalizing)
 * ------------------------------------------------------------------- */

asx_status asx_task_finalize(asx_task_id id) {
    asx_task_slot *t;
    asx_status st;

    st = asx_task_slot_lookup(id, &t);
    if (st != ASX_OK) return st;

    if (t->state != ASX_TASK_CANCELLING) { return ASX_E_INVALID_STATE; }

    {
        asx_task_state from = t->state;
        st = asx_task_set_state_internal(t, id, ASX_TASK_FINALIZING);
        if (st != ASX_OK) return st;
        t->cancel_phase = ASX_CANCEL_PHASE_FINALIZING;
        {
            asx_status w_st_ =
                asx_cancel_witness_advance(t->cancel_witness, ASX_CANCEL_PHASE_FINALIZING);
            (void)w_st_;
        }
        asx_trace_emit_internal(asx_kernel_of(id), ASX_TRACE_TASK_TRANSITION, (uint64_t)id,
                                asx_trace_task_transition_aux(from, ASX_TASK_FINALIZING));
    }

    return ASX_OK;
}

/* -------------------------------------------------------------------
 * Cancel phase query
 * ------------------------------------------------------------------- */

asx_status asx_task_get_cancel_reason(asx_task_id id, asx_cancel_reason *out) {
    asx_task_slot *t;
    asx_status st;

    if (out == NULL) return ASX_E_INVALID_ARGUMENT;

    st = asx_task_slot_lookup(id, &t);
    if (st != ASX_OK) return st;

    if (!t->cancel_pending) return ASX_E_NOT_FOUND;
    *out = t->cancel_reason;
    return ASX_OK;
}

asx_status asx_task_get_cx_cancel_reason_internal(asx_task_id id, asx_cancel_reason *out) {
    asx_task_slot *t;
    asx_status st;
    if (out == NULL) return ASX_E_INVALID_ARGUMENT;
    st = asx_task_slot_lookup(id, &t);
    if (st != ASX_OK) return st;
    if (!t->cancel_pending) return ASX_E_NOT_FOUND;
    *out = *task_cx_reason(t);
    return ASX_OK;
}

asx_status asx_task_get_cancel_phase(asx_task_id id, asx_cancel_phase *out) {
    asx_task_slot *t;
    asx_status st;

    if (out == NULL) return ASX_E_INVALID_ARGUMENT;

    st = asx_task_slot_lookup(id, &t);
    if (st != ASX_OK) return st;

    *out = t->cancel_phase;
    return ASX_OK;
}

/* -------------------------------------------------------------------
 * Completion of a cancelled task
 * ------------------------------------------------------------------- */

/* An acknowledged cancel's task ends Cancelling -> Finalizing ->
 * Completed(Cancelled): Rust's cleanup_done then finalize_done, in the
 * step that sees the task return (lab/runtime.rs:4862-4888,
 * runtime/scheduler/worker.rs:686-696, three_lane.rs:9320-9326). The walk
 * follows the record's state, not the result the join reports: a spawned
 * child that keeps its value (classify_spawn_completion) still finalizes.
 * A panic ends through record.complete(), which Cancelling allows
 * directly; a task that finalized itself, or never acknowledged, is not
 * Cancelling and goes straight on. */
asx_status asx_task_complete_state_internal(asx_task_slot *t, asx_task_id tid,
                                            asx_task_state *out_from) {
    asx_status st;
#ifdef ASX_MUTANT_TASK_SKIP_FINALIZING
    if (0) { /* planted bug: an acknowledged task goes Cancelling -> Completed */
#else
    if (!t->panicked && t->state == ASX_TASK_CANCELLING) {
#endif
        st = asx_task_finalize(tid);
        if (st != ASX_OK) return st;
    }
    *out_from = t->state;
    return asx_task_set_state_internal(t, tid, ASX_TASK_COMPLETED);
}

asx_status asx_task_get_region(asx_task_id id, asx_region_id *out) {
    asx_task_slot *t;
    asx_status st;
    if (out == NULL) return ASX_E_INVALID_ARGUMENT;
    st = asx_task_slot_lookup(id, &t);
    if (st != ASX_OK) return st;
    *out = t->region;
    return ASX_OK;
}

asx_status asx_task_get_cancel_epoch(asx_task_id id, uint32_t *out) {
    asx_task_slot *t;
    asx_status st;
    if (out == NULL) return ASX_E_INVALID_ARGUMENT;
    st = asx_task_slot_lookup(id, &t);
    if (st != ASX_OK) return st;
    *out = t->cancel_epoch;
    return ASX_OK;
}

/* The outcome the TaskRecord completes with, which is what a task's monitors and links and its
 * region's close outcome take (finish_task_completion's close_outcome, state.rs:8203-8240 and
 * 8517-8521), and is not the join's (classify_spawn_completion, task_handle.rs:173-202):
 * - a record that holds a cancel request completes Cancelled whatever the body returned
 *   (TaskRecord::complete, record/task.rs:1260-1285), also a task spawned from a poll that
 *   acknowledged it, whose join keeps the value it returned;
 * - a cancel only the Cx holds (a budget deadline or quota no checkpoint acknowledged,
 *   cancel_unmaterialized) leaves the record Running, so the body's return completes it Ok
 *   (lab/runtime.rs:4853-4880), though the join, classified with the Cx, is Cancelled;
 * - a panic is the record's own, and a region's async finalizer keeps what its poll returned.
 * Called once the slot's join outcome is final, with its payload. */
asx_outcome asx_task_record_outcome_internal(const asx_task_slot *t) {
    asx_outcome record = t->outcome;
    if (t->finalizer || record.severity == ASX_OUTCOME_PANICKED) return record;
    if (t->cancel_pending && !t->cancel_unmaterialized) {
        record = asx_outcome_make(ASX_OUTCOME_CANCELLED);
        record.cancel_reason = t->cancel_reason;
    } else if (record.severity == ASX_OUTCOME_CANCELLED) {
        record = asx_outcome_make(ASX_OUTCOME_OK);
    }
    return record;
}

/* asx_region_cancel_request with a shutdown ceiling: Rust's CancelWithBudget
 * region command (child_region.rs:388), applied by the lab at the next step
 * and otherwise at once. Applying it tightens the region's stored ceiling
 * (record/region.rs:1214, state.rs:7662-7686) before the cancel publishes;
 * the cancel then carries it down the subtree and into each task's cleanup
 * budget (asx_cancel_cleanup_budget_for_internal). NULL: the plain request. */
asx_status asx_region_cancel_request_ceiling_internal(asx_region_id region,
                                                      const asx_cancel_reason *reason,
                                                      const asx_budget *ceiling) {
    asx_region_slot *rs;
    if (reason == NULL) return ASX_E_INVALID_ARGUMENT;
    if (asx_lab_dispatch_active()) return asx_lab_region_cancel_command(region, reason, ceiling);
    if (ceiling != NULL && asx_region_slot_lookup(region, &rs) == ASX_OK) {
        (void)asx_region_ceiling_tighten_internal(rs, ceiling);
    }
    return asx_region_cancel_request(region, reason);
}

asx_status asx_region_cancel_with_budget(asx_region_id region, const asx_cancel_reason *reason,
                                         const asx_budget *shutdown_budget) {
    if (reason == NULL || shutdown_budget == NULL) return ASX_E_INVALID_ARGUMENT;
    return asx_region_cancel_request_ceiling_internal(region, reason, shutdown_budget);
}
