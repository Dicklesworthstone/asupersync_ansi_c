/*
 * quiescence.c — close/finalize/quiescence driver (walking skeleton)
 *
 * Minimal implementation for bd-ix8.8: region drain and quiescence
 * assertion. Drives region through Close → Drain → Finalize → Closed.
 *
 * Extended obligation tracking, finalizer chains, and leak detection
 * tracked in bd-2cw.1. Semantics from QUIESCENCE_FINALIZATION_INVARIANTS.md.
 *
 * SPDX-License-Identifier: MIT
 */

#include "runtime_internal.h"
#include <asx/app/report.h>
#include <asx/asx.h>
#include <asx/core/cleanup.h>
#include <asx/core/ghost.h>
#include <asx/core/transition.h>
#include <asx/runtime/runtime.h>

static void asx_region_unlink_from_parent(asx_region_id id, asx_region_slot *r) {
    asx_region_slot *parent = NULL;
    asx_status st;
    uint32_t i;

    if (r->parent_id == ASX_INVALID_ID) return;

    st = asx_region_slot_lookup(r->parent_id, &parent);
    if (st == ASX_OK) {
        for (i = 0; i < parent->child_count; i++) {
            /* ASX_CHECKPOINT_WAIVER("bounded scan over parent's child array") */
            if (parent->children[i] != id) continue;

            /* Keep the siblings in insertion order, as Rust's Membership
             * remove does (record/region.rs:416-425): a cancel walks the
             * children in this order (asx_region_subtree_internal). */
            parent->child_count--;
            for (; i < parent->child_count; i++) {
                /* ASX_CHECKPOINT_WAIVER("bounded shift over parent's child array") */
                parent->children[i] = parent->children[i + 1u];
            }
            parent->children[parent->child_count] = ASX_INVALID_ID;
            break;
        }
    } else {
        (void)asx_runtime_log_write(ASX_LOG_WARN,
                                    "child region closed after parent slot became unavailable");
    }
    /* r->parent_id stays: a closed child still names its parent, so its
     * slot is not recycled while the parent lives (asx_region_open). */
}

static asx_status asx_region_obligations_resolved(asx_region_id id) {
    const asx_kernel *k = asx_kernel_of(id);
    uint32_t i;

    for (i = 0; i < k->obligation_count; i++) {
        ASX_CHECKPOINT_WAIVER("bounded: k->obligation_count <= MAX_OBLIGATIONS");
        if (!k->obligations[i].alive) continue;
        if (k->obligations[i].region != id) continue;
        if (k->obligations[i].state == ASX_OBLIGATION_RESERVED) {
            return ASX_E_OBLIGATIONS_UNRESOLVED;
        }
    }

    return ASX_OK;
}

/* Whether a live task of region `id` of kernel `k` has no cancel request yet. */
static int asx_region_has_uncancelled_tasks(const asx_kernel *k, asx_region_id id) {
    uint32_t i;

    for (i = 0; i < k->task_count; i++) {
        ASX_CHECKPOINT_WAIVER("bounded: k->task_count <= MAX_TASKS");
        const asx_task_slot *t = &k->tasks[i];
        if (!t->alive) continue;
        if (t->region != id) continue;
        if (asx_task_is_terminal(t->state)) continue;
        if (t->cleanup_only && k->regions[asx_handle_slot(id)].state == ASX_REGION_FINALIZING) {
            continue;
        }
        if (!t->cancel_pending) return 1;
    }

    return 0;
}

/* -------------------------------------------------------------------
 * Drain progress snapshot (bd-1eqo.5.2)
 * ------------------------------------------------------------------- */

static void fill_drain_progress(asx_region_id id, asx_region_slot *r, asx_drain_progress *out) {
    const asx_kernel *k = asx_kernel_of(id);
    uint32_t i;

    out->region_state = r->state;
    out->tasks_total = r->task_total;
    out->tasks_live = r->task_count;
    out->tasks_completed = r->task_total - r->task_count;
    out->poisoned = r->poisoned;
    out->cleanup_drained = (asx_cleanup_pending(&r->cleanup) == 0) ? 1 : 0;

    /* Count cancelled tasks */
    out->tasks_cancelled = 0;
    for (i = 0; i < k->task_count; i++) {
        ASX_CHECKPOINT_WAIVER("bounded: k->task_count <= MAX_TASKS");
        const asx_task_slot *t = &k->tasks[i];
        if (!t->alive) continue;
        if (t->region != id) continue;
        if (t->cancel_pending) out->tasks_cancelled++;
    }

    /* Count obligations */
    out->obligations_total = 0;
    out->obligations_reserved = 0;
    out->obligations_resolved = 0;
    for (i = 0; i < k->obligation_count; i++) {
        ASX_CHECKPOINT_WAIVER("bounded: k->obligation_count <= MAX_OBLIGATIONS");
        if (!k->obligations[i].alive) continue;
        if (k->obligations[i].region != id) continue;
        out->obligations_total++;
        if (k->obligations[i].state == ASX_OBLIGATION_RESERVED) {
            out->obligations_reserved++;
        } else {
            out->obligations_resolved++;
        }
    }
}

asx_status asx_region_drain_progress(asx_region_id id, asx_drain_progress *out) {
    asx_region_slot *r;
    asx_status st;

    if (out == NULL) return ASX_E_INVALID_ARGUMENT;

    st = asx_region_slot_lookup(id, &r);
    if (st != ASX_OK) return st;

    fill_drain_progress(id, r, out);
    return ASX_OK;
}

/* -------------------------------------------------------------------
 * Quiescence check
 * ------------------------------------------------------------------- */

asx_status asx_quiescence_check(asx_region_id id) {
    asx_region_slot *r;
    asx_status st;

    st = asx_region_slot_lookup(id, &r);
    if (st != ASX_OK) return st;

    /* Quiescent iff region is CLOSED and no live tasks remain */
    if (r->state != ASX_REGION_CLOSED) { return ASX_E_QUIESCENCE_NOT_REACHED; }
    if (r->task_count > 0) { return ASX_E_QUIESCENCE_TASKS_LIVE; }
    if (asx_cleanup_pending(&r->cleanup) != 0u) { return ASX_E_QUIESCENCE_NOT_REACHED; }

    return asx_region_obligations_resolved(id);
}

int asx_region_is_quiescent(asx_region_id id) {
    asx_quiescence_report report;

    if (asx_quiescence_check_detailed(id, &report) != ASX_OK) return 0;
    return report.quiescent;
}

/* -------------------------------------------------------------------
 * Detailed quiescence check with Q1-Q4 decomposition (bd-1eqo.5.2)
 * ------------------------------------------------------------------- */

asx_status asx_quiescence_check_detailed(asx_region_id id, asx_quiescence_report *out) {
    asx_region_slot *r;
    asx_status st;

    if (out == NULL) return ASX_E_INVALID_ARGUMENT;

    st = asx_region_slot_lookup(id, &r);
    if (st != ASX_OK) return st;

    fill_drain_progress(id, r, &out->progress);
    out->region_state = r->state;

    /* Q1: all tasks complete (no live tasks) */
    out->q1_tasks_complete = (r->task_count == 0) ? 1 : 0;

    /* Q2: all child regions closed */
    out->q2_children_closed = (r->child_count == 0u) ? 1 : 0;

    /* Q3: all obligations resolved (no RESERVED obligations) */
    out->q3_obligations_resolved = (out->progress.obligations_reserved == 0) ? 1 : 0;

    /* Q4: cleanup stack fully drained */
    out->q4_cleanup_drained = out->progress.cleanup_drained;

    /* Overall: quiescent iff region is CLOSED and Q1-Q4 all hold */
    out->quiescent =
        (r->state == ASX_REGION_CLOSED && out->q1_tasks_complete && out->q2_children_closed &&
         out->q3_obligations_resolved && out->q4_cleanup_drained)
            ? 1
            : 0;

    return ASX_OK;
}

/* -------------------------------------------------------------------
 * Region drain: structured shutdown of a region subtree
 *
 * Drives the region and every descendant through the shutdown sequence:
 *   1. Close: every OPEN region in the subtree → CLOSING (parent-first)
 *   2. Cancel: PARENT cancel reaches every live task in the subtree;
 *      tasks observe it via asx_checkpoint() and get bounded cleanup
 *   3. Run the scheduler over the subtree until all tasks complete
 *   4. Finalize bottom-up (deepest regions first): Closing → [Draining]
 *      → Finalizing → Closed, draining cleanup stacks in LIFO order and
 *      unlinking each region from its parent
 *
 * A parent therefore never closes before its children: structured
 * concurrency by construction. The call is resumable — after a budget
 * exhaustion, call it again to continue.
 * ------------------------------------------------------------------- */

static asx_status asx_region_set_state(asx_region_id id, asx_region_slot *r, asx_region_state to) {
    asx_status st;
    (void)asx_ghost_check_region_transition(id, r->state, to);
    st = asx_region_transition_check(r->state, to);
    if (st != ASX_OK) return st;
    r->state = to;
    return ASX_OK;
}

/* Finalize one region whose tasks have all completed. */
static asx_status asx_region_finalize_one(asx_region_id id, asx_region_slot *r) {
    asx_status st;

    if (r->state == ASX_REGION_CLOSED) return ASX_OK;

    if (r->state == ASX_REGION_CLOSING || r->state == ASX_REGION_DRAINING) {
        if (r->child_count > 0u) {
            /* Children still closing: the region waits in DRAINING. */
            if (r->state == ASX_REGION_CLOSING) {
                st = asx_region_set_state(id, r, ASX_REGION_DRAINING);
                if (st != ASX_OK) return st;
            }
            return ASX_E_PENDING;
        }
        st = asx_region_set_state(id, r, ASX_REGION_FINALIZING);
        if (st != ASX_OK) return st;
        asx_region_finalizing_enter_internal(id);
    }

    if (r->state == ASX_REGION_FINALIZING) {
        /* A poisoned region cannot spawn cleanup tasks: report explicit
         * irrecoverable failure rather than stalling in PENDING or falsely
         * transitioning to CLOSED while cleanup or obligations remain. */
        if (r->poisoned && asx_region_finalizer_outstanding_internal(r)) {
            r->finalization.disposition = ASX_FINALIZE_POISONED;
            r->finalization.last_status = ASX_E_REGION_POISONED;
            return ASX_E_REGION_POISONED;
        }
        /* Every finalizer, sync or async, runs as a task of the region
         * that the next lab step spawns (the admission), one at a time as
         * Rust does (drain_ready_async_finalizers_in promotes a sync one,
         * state.rs:8612). The running one is the LIFO barrier: nothing
         * beneath it runs before it retires, and a callback that resolves
         * an obligation recursively advances this region only to find it.
         * The region closes once the stack is empty and its tasks, the
         * finalizers' own and the cleanup tasks they spawn, are done. */
        if (r->finalizer.active) return ASX_E_QUIESCENCE_TASKS_LIVE;
        if (asx_cleanup_pending(&r->cleanup) > 0u) return ASX_E_PENDING;
        if (r->task_count > 0u) return ASX_E_QUIESCENCE_TASKS_LIVE;
        if (r->poisoned && asx_region_obligations_resolved(id) != ASX_OK) {
            r->finalization.disposition = ASX_FINALIZE_POISONED;
            r->finalization.last_status = ASX_E_REGION_POISONED;
            return ASX_E_REGION_POISONED;
        }

        /* Audit only after finalizers and their cleanup tasks have finished,
         * so they can resolve obligations before the leak policy applies. */
        (void)asx_ghost_check_obligation_leaks(id);
        st = asx_region_audit_leaks_internal(id);
        if (st != ASX_OK) {
            r->finalization.disposition = ASX_FINALIZE_UNRESOLVED_OBLIGATIONS;
            r->finalization.last_status = st;
            return st;
        }
        st = asx_region_set_state(id, r, ASX_REGION_CLOSED);
        if (st != ASX_OK) return st;
        if (r->finalization.finalizers_exhausted == 0u) {
            r->finalization.disposition = ASX_FINALIZE_COMPLETE;
            r->finalization.last_status = ASX_OK;
        }
        asx_region_finalizing_leave_internal(id);
        asx_region_unlink_from_parent(id, r);
        asx_trace_emit_internal(asx_kernel_of(id), ASX_TRACE_REGION_CLOSED, id, 0);
        asx_region_wake_close_waiters_internal(id);
    }

    return ASX_OK;
}

void asx_region_advance_internal(asx_region_id id) {
    uint32_t depth;
    /* Rust advance_region_state: a closing region whose live work is gone
     * finalizes without anyone draining it, and its closing parent may then
     * finalize too. An Open region is never advanced here: only a close or
     * a cancel starts closing. Bounded by the region tree's height. */
    for (depth = 0; depth < ASX_MAX_REGIONS && id != ASX_INVALID_ID; depth++) {
        asx_region_slot *r;
        asx_region_id parent;
        if (asx_region_slot_lookup(id, &r) != ASX_OK) return;
        if (r->state == ASX_REGION_OPEN || r->state == ASX_REGION_CLOSED) return;
        /* A closing region with child regions waits in DRAINING whether or
         * not its own tasks are done (Rust advance_region_state calls
         * begin_drain whenever child_count > 0; bd-kovo). */
        if (r->state == ASX_REGION_CLOSING && r->child_count > 0u &&
            asx_region_set_state(id, r, ASX_REGION_DRAINING) != ASX_OK) {
            return;
        }
        if (r->poisoned || r->task_count > 0u) return;
        parent = r->parent_id;
        if (asx_region_finalize_one(id, r) != ASX_OK) return; /* children remain, or PANIC leaks */
        if (r->state != ASX_REGION_CLOSED) return;
        id = parent;
    }
}

/* One pass of the shared execution/finalization machinery. The caller has
 * already chosen whether to cancel; retries here never request or strengthen
 * cancellation. force_run runs the scheduler even with no live task, for the
 * async finalizers that finalization found. A region whose async finalizer
 * is outstanding is no error when `retry` is given: *retry is set and the
 * caller makes another pass, which runs the finalizers. */
static asx_status asx_region_close_pass(asx_region_id id, asx_budget *budget,
                                        const asx_region_id *drain_regions, uint32_t n,
                                        int force_run, int *retry) {
    asx_status st;
    uint32_t i;
    uint32_t live;

    /* Step 3: run the scheduler over the subtree. */
    live = 0;
    for (i = 0; i < n; i++) {
        ASX_CHECKPOINT_WAIVER("bounded: n <= ASX_MAX_REGIONS");
        asx_region_slot *rs;
        if (asx_region_slot_lookup(drain_regions[i], &rs) == ASX_OK) live += rs->task_count;
    }
    if (live > 0u || force_run) {
        st = asx_scheduler_run(id, budget);
        if (st != ASX_OK) return st;
        for (i = 0; i < n; i++) {
            ASX_CHECKPOINT_WAIVER("bounded: n <= ASX_MAX_REGIONS");
            asx_region_slot *rs;
            if (asx_region_slot_lookup(drain_regions[i], &rs) == ASX_OK && rs->task_count > 0u) {
                return ASX_E_QUIESCENCE_TASKS_LIVE;
            }
        }
    }

    /* Step 4: finalize bottom-up so children close before parents. Validate
     * the original handles: callbacks may recycle a closed sibling's slot. */
    for (i = n; i > 0u; i--) {
        ASX_CHECKPOINT_WAIVER("bounded: n <= ASX_MAX_REGIONS");
        asx_region_slot *rs;
        if (asx_region_slot_lookup(drain_regions[i - 1u], &rs) != ASX_OK) continue;
        st = asx_region_finalize_one(drain_regions[i - 1u], rs);
        if (st != ASX_OK) {
            if (rs->poisoned && st == ASX_E_REGION_POISONED) return st;
            /* An ancestor of a region with a finalizer outstanding waits
             * for it in DRAINING (PENDING): it too is for the next pass. */
            if (retry != NULL && (asx_region_finalizer_outstanding_internal(rs) ||
                                  (*retry && st == ASX_E_PENDING))) {
                *retry = 1;
                continue;
            }
            if (retry == NULL && st == ASX_E_PENDING &&
                rs->finalization.disposition == ASX_FINALIZE_SLOT_DENIED &&
                rs->finalization.last_status != ASX_OK) {
                return rs->finalization.last_status;
            }
            return st;
        }
    }

    return ASX_OK;
}

/* Shared execution/finalization machinery: a pass, and a second one when
 * finalization left async finalizers to run. The scheduler spawns and runs
 * every finalizer of the subtree in its own run, so two passes always
 * suffice (a finalizer cannot register another: its region is not Open). */
static asx_status asx_region_run_to_closed(asx_region_id id, asx_budget *budget,
                                           const asx_region_id *drain_regions, uint32_t n) {
    int retry = 0;
    asx_status st = asx_region_close_pass(id, budget, drain_regions, n, 0, &retry);
    if (st != ASX_OK || !retry) return st;
    return asx_region_close_pass(id, budget, drain_regions, n, 1, NULL);
}

asx_status asx_region_wait_closed(asx_region_id id, asx_budget *budget) {
    asx_kernel *k = asx_kernel_of(id);
    asx_region_slot *r;
    asx_status st;
    uint32_t slots[ASX_MAX_REGIONS];
    asx_region_id regions[ASX_MAX_REGIONS] = {0};
    uint32_t n;
    uint32_t i;

    if (budget == NULL) return ASX_E_INVALID_ARGUMENT;
    st = asx_region_slot_lookup(id, &r);
    if (st != ASX_OK) return st;
    if (r->poisoned) return ASX_E_REGION_POISONED;
    if (asx_task_current() != ASX_INVALID_ID || r->state == ASX_REGION_OPEN) {
        return ASX_E_INVALID_STATE;
    }
    if (r->state == ASX_REGION_CLOSED) return ASX_OK;
    /* The finalizers are tasks: the scheduler runs below spawn and run them. */
    n = asx_region_subtree_internal(id, slots, ASX_MAX_REGIONS);
    for (i = 0; i < n; i++) {
        ASX_CHECKPOINT_WAIVER("bounded: n <= ASX_MAX_REGIONS");
        regions[i] = asx_region_handle_for_slot(k, slots[i]);
    }
    st = asx_region_run_to_closed(id, budget, regions, n);
    if (st != ASX_OK) return st;
    st = asx_region_slot_lookup(id, &r);
    if (st == ASX_E_STALE_HANDLE) return ASX_OK;
    if (st != ASX_OK) return st;
    return r->state == ASX_REGION_CLOSED ? ASX_OK : ASX_E_PENDING;
}

asx_status asx_region_drain(asx_region_id id, asx_budget *budget) {
    asx_kernel *k = asx_kernel_of(id);
    asx_region_slot *r;
    asx_status st;
    uint32_t n;
    uint32_t i;
    int need_cancel = 0;
    uint32_t drain_slots[ASX_MAX_REGIONS];
    asx_region_id drain_regions[ASX_MAX_REGIONS];

    if (budget == NULL) return ASX_E_INVALID_ARGUMENT;
    st = k != NULL ? asx_region_slot_lookup(id, &r) : ASX_E_NOT_FOUND;
    if (st != ASX_OK) return st;
    if (r->state == ASX_REGION_CLOSED) return ASX_OK;
    if (asx_task_current() != ASX_INVALID_ID) return ASX_E_INVALID_STATE; /* host only */
    n = asx_region_subtree_internal(id, drain_slots, ASX_MAX_REGIONS);
    for (i = 0; i < n; i++) {
        ASX_CHECKPOINT_WAIVER("bounded: n <= ASX_MAX_REGIONS");
        asx_region_slot *rs = &k->regions[drain_slots[i]];
        drain_regions[i] = asx_region_handle_for_slot(k, drain_slots[i]);
        if (rs->state == ASX_REGION_OPEN) {
            st = asx_region_set_state(drain_regions[i], rs, ASX_REGION_CLOSING);
            if (st != ASX_OK) return st;
            need_cancel = 1;
        }
        if (rs->task_count > 0u && asx_region_has_uncancelled_tasks(k, drain_regions[i])) {
            need_cancel = 1;
        }
    }
    if (need_cancel) (void)asx_cancel_propagate(id, ASX_CANCEL_PARENT);
    return asx_region_run_to_closed(id, budget, drain_regions, n);
}

/* -------------------------------------------------------------------
 * Region finalizers: Rust's Scope::defer_sync
 * (RuntimeState::register_sync_finalizer, runtime/state.rs:9046-9065).
 * A finalizer is an entry of the region's cleanup stack, drained LIFO by
 * asx_region_finalize_one before the leak audit.
 * ------------------------------------------------------------------- */

/* The checks both registrations (defer_sync, defer_async) share. Rust's
 * Scope::defer_sync takes the region's own Scope and the runtime state, so
 * only code that holds the region can register a finalizer on it: here the
 * host (no task is polling) or a task of that region. Then the region must
 * be neither poisoned nor closing (register_sync_finalizer returns false
 * for a closing or terminal region, state.rs:9056-9062). */
static asx_status asx_region_finalizer_target(asx_region_id region, asx_region_slot **out) {
    asx_region_slot *r;
    asx_task_slot *caller;
    asx_task_id cur = asx_task_current();
    asx_status st = asx_region_slot_lookup(region, &r);

    if (st != ASX_OK) return st;
    if (cur != ASX_INVALID_ID && asx_task_slot_lookup(cur, &caller) == ASX_OK &&
        asx_handle_index(caller->region) != asx_handle_index(region)) {
        return ASX_E_PERMISSION_DENIED;
    }
    if (r->poisoned) return ASX_E_REGION_POISONED;
    if (r->state != ASX_REGION_OPEN) return ASX_E_REGION_CLOSED;
    *out = r;
    return ASX_OK;
}

asx_status asx_region_defer_sync(asx_region_id region, asx_region_finalizer_fn fn,
                                 void *user_data) {
    asx_region_slot *r;
    asx_cleanup_handle h;
    asx_status st;

    if (fn == NULL) return ASX_E_INVALID_ARGUMENT;
    st = asx_region_finalizer_target(region, &r);
    if (st != ASX_OK) return st;
    return asx_cleanup_push(&r->cleanup, fn, user_data, &h);
}

asx_status asx_region_get_close_outcome(asx_region_id region, asx_outcome *out) {
    asx_region_slot *r;
    asx_status st;

    if (out == NULL) return ASX_E_INVALID_ARGUMENT;
    st = asx_region_slot_lookup(region, &r);
    if (st != ASX_OK) return st;
    if (r->has_close_outcome) {
        *out = r->close_outcome;
        return ASX_OK;
    }
    if (r->state != ASX_REGION_CLOSED) return ASX_E_NOT_FOUND;
    /* complete_close's default, fixed once the region is Closed (its
     * cancel state can no longer change): Cancelled with the region's own
     * reason when it was cancelled (record/region.rs:1810-1823). */
    if (r->cancel_requested) {
        *out = asx_outcome_cancelled(&r->cancel_reason);
    } else {
        *out = asx_outcome_make(ASX_OUTCOME_OK);
    }
    return ASX_OK;
}

/* -------------------------------------------------------------------
 * Async finalizers: Rust's Scope::defer_async
 * (RuntimeState::register_async_finalizer, runtime/state.rs:9101) and the
 * lab's schedule_async_finalizers (drain_ready_async_finalizers,
 * state.rs:8540).
 *
 * A finalizer, sync (asx_region_defer_sync) or async, is an entry of the
 * region's cleanup stack. Once the region is FINALIZING, the next lab step
 * spawns the top entry as the region's cleanup task
 * (asx_region_admit_finalizers_internal): masked, with the finalizer
 * budget, and at most one per region (region->finalizer.active, Rust's
 * active_async_finalizers barrier). A sync entry is the task's one call,
 * as Rust wraps it (`async move { f() }`, state.rs:8612). When it
 * completes, finalization goes on with the entries beneath it, and the
 * region closes once the stack is empty.
 * ------------------------------------------------------------------- */

/* Rust's finalizing_regions (state.rs:2101) is the kernel's `finalizing`:
 * the regions in FINALIZING, as region slots, in the order they entered it
 * (push, :10241); a close swap-removes its entry (:10340). The finalizer
 * budget and escalation of asx_runtime_config are the kernel's too; the
 * defaults are Rust's constants (FINALIZER_POLL_BUDGET and
 * FINALIZER_TIME_BUDGET_NANOS, record/finalizer.rs:42-45). */

#define FINALIZER_DEFAULT_POLL_BUDGET 100u
#define FINALIZER_DEFAULT_TIME_BUDGET_NS 5000000000u

static uint32_t finalizer_poll_budget_of(const asx_kernel *k) {
    return k->finalizer_configured ? k->finalizer_poll_budget : FINALIZER_DEFAULT_POLL_BUDGET;
}

static uint64_t finalizer_time_budget_ns_of(const asx_kernel *k) {
    return k->finalizer_configured ? k->finalizer_time_budget_ns : FINALIZER_DEFAULT_TIME_BUDGET_NS;
}

static asx_finalizer_escalation finalizer_escalation_of(const asx_kernel *k) {
    return k->finalizer_configured ? k->finalizer_escalation : ASX_FINALIZER_BOUNDED_LOG;
}

void asx_region_finalizers_reset_internal(asx_kernel *k) {
    k->finalizing_count = 0u;
    k->finalizer_configured = 0;
}

void asx_region_finalizer_config_set_internal(asx_kernel *k, uint32_t poll_budget,
                                              uint64_t time_budget_ns,
                                              asx_finalizer_escalation escalation) {
    k->finalizer_configured = 1;
    k->finalizer_poll_budget = poll_budget;
    k->finalizer_time_budget_ns = time_budget_ns;
    k->finalizer_escalation = escalation;
}

void asx_region_finalizing_enter_internal(asx_region_id id) {
    asx_kernel *k = asx_kernel_of(id);
    if (k != NULL && k->finalizing_count < ASX_MAX_REGIONS) {
        k->finalizing[k->finalizing_count++] = (uint32_t)asx_handle_slot(id);
    }
}

void asx_region_finalizing_leave_internal(asx_region_id id) {
    asx_kernel *k = asx_kernel_of(id);
    uint32_t i;
    if (k == NULL) return;
    for (i = 0; i < k->finalizing_count; i++) {
        ASX_CHECKPOINT_WAIVER("bounded: k->finalizing_count <= ASX_MAX_REGIONS");
        if (k->finalizing[i] != (uint32_t)asx_handle_slot(id)) continue;
        k->finalizing[i] = k->finalizing[--k->finalizing_count];
        return;
    }
}

int asx_region_finalizer_outstanding_internal(const asx_region_slot *r) {
    return r->finalizer.active || asx_cleanup_pending(&r->cleanup) > 0u;
}

int asx_region_finalizers_pending_internal(const asx_kernel *k) {
    uint32_t i;
    for (i = 0; i < k->finalizing_count; i++) {
        ASX_CHECKPOINT_WAIVER("bounded: k->finalizing_count <= ASX_MAX_REGIONS");
        const asx_region_slot *r = &k->regions[k->finalizing[i]];
        if (r->alive && !r->poisoned && r->state == ASX_REGION_FINALIZING &&
            asx_region_finalizer_outstanding_internal(r)) {
            return 1;
        }
    }
    return 0;
}

void asx_region_finalizer_task_done_internal(asx_region_slot *r, const asx_task_slot *task) {
    const asx_kernel *k = asx_kernel_of(task->region);
    if (r->finalizer.active && r->finalizer.task_slot == (uint32_t)(task - k->tasks)) {
        r->finalizer.active = 0;
    }
}

/* The finalizer task's poll function: the finalizer's own, counted against
 * its budget. user_data is the region slot, which outlives the task: the
 * region cannot close before its finalizer task completes.
 *
 * The budget is advisory in Rust: the task's Cx sees it spent, but the
 * finalizer is masked and runs on (its region shutdown ceiling is the only
 * enforcement, BudgetedFinalizer, record/finalizer.rs:423-640, set by a
 * close with a budget that this runtime has no counterpart of). The
 * escalation is read the same way: ASX_FINALIZER_BOUNDED_LOG notes the
 * first poll past the budget in the log, SOFT stays silent, and the opt-in
 * BOUNDED_PANIC completes the finalizer PANICKED at that poll instead. */
static asx_status finalizer_enforce_ceiling(const asx_kernel *k, asx_region_slot *r,
                                            asx_region_finalizer *f, int post_poll) {
    const asx_budget *live_ceiling;
    asx_time now;
    int quota_exceeded;

    live_ceiling = asx_region_ceiling_internal(r);
    if (live_ceiling != NULL) {
        f->ceiling = f->has_ceiling ? asx_budget_meet(&f->ceiling, live_ceiling) : *live_ceiling;
        f->has_ceiling = 1;
    }
    if (!f->has_ceiling) return ASX_OK;

    /* Rust BudgetedFinalizer::poll_inner (record/finalizer.rs:484-530):
     * deadline checks precede poll quota checks, both before and after poll. */
    now = asx_cancel_now_internal(k);
    if (asx_budget_is_past_deadline(&f->ceiling, now)) {
        if (!f->exhausted) {
            f->exhausted = 1;
            if (finalizer_escalation_of(k) != ASX_FINALIZER_SOFT) {
                (void)asx_runtime_log_write(ASX_LOG_WARN,
                                            "async finalizer exceeded region shutdown deadline");
            }
        }
        r->finalization.finalizers_exhausted++;
        r->finalization.disposition = ASX_FINALIZE_CEILING_EXHAUSTED;
        r->finalization.last_status = ASX_E_TIMED_OUT;
        return ASX_E_TIMED_OUT;
    }

    quota_exceeded =
        post_poll ? (f->polls > f->ceiling.poll_quota) : (f->polls >= f->ceiling.poll_quota);
    if (quota_exceeded) {
        if (!f->exhausted) {
            f->exhausted = 1;
            if (finalizer_escalation_of(k) != ASX_FINALIZER_SOFT) {
                (void)asx_runtime_log_write(
                    ASX_LOG_WARN, "async finalizer exceeded region shutdown poll ceiling");
            }
        }
        r->finalization.finalizers_exhausted++;
        r->finalization.disposition = ASX_FINALIZE_CEILING_EXHAUSTED;
        r->finalization.last_status = ASX_E_POLL_BUDGET_EXHAUSTED;
        return ASX_E_POLL_BUDGET_EXHAUSTED;
    }

    return ASX_OK;
}

static asx_status asx_finalizer_task_poll(void *user_data, asx_task_id self) {
    const asx_kernel *k = asx_kernel_of(self);
    asx_region_slot *r = (asx_region_slot *)user_data;
    asx_region_finalizer *f = &r->finalizer;
    asx_status ceiling_st;
    asx_status poll_st;
    int spent;

    if (k == NULL) return ASX_E_INVALID_STATE; /* the scheduler polls a task of its own kernel */

    ceiling_st = finalizer_enforce_ceiling(k, r, f, 0);
    if (ceiling_st != ASX_OK) return ceiling_st;

    if (f->sync) {
        /* One call that cannot suspend: charge poll, run, then recheck ceiling. */
        f->polls++;
        r->finalization.polls_charged++;
        f->run.fn(f->data);
        ceiling_st = finalizer_enforce_ceiling(k, r, f, 1);
        if (ceiling_st != ASX_OK) return ceiling_st;
        r->finalization.finalizers_completed++;
        return ASX_OK;
    }

    spent = f->polls >= f->poll_budget || asx_cancel_now_internal(k) >= f->deadline;
    if (spent && !f->exhausted) {
        f->exhausted = 1;
        if (finalizer_escalation_of(k) != ASX_FINALIZER_SOFT) {
            (void)asx_runtime_log_write(ASX_LOG_WARN, "async finalizer ran past its budget");
        }
    }
    if (spent && finalizer_escalation_of(k) == ASX_FINALIZER_BOUNDED_PANIC) {
        r->finalization.finalizers_exhausted++;
        r->finalization.disposition = ASX_FINALIZE_CEILING_EXHAUSTED;
        r->finalization.last_status = ASX_E_POLL_BUDGET_EXHAUSTED;
        return asx_task_panic(self, "async finalizer exceeded its budget");
    }

    f->polls++;
    r->finalization.polls_charged++;
    poll_st = f->run.poll(f->data, self);

    ceiling_st = finalizer_enforce_ceiling(k, r, f, 1);
    if (ceiling_st != ASX_OK) return ceiling_st;

    if (poll_st == ASX_OK) { r->finalization.finalizers_completed++; }
    return poll_st;
}

static uint32_t asx_region_admit_finalizer_slot_internal(asx_kernel *k, uint32_t slot_idx) {
    asx_region_slot *r;
    asx_cleanup_fn fn = NULL;
    asx_cleanup_poll_fn poll = NULL;
    void *data = NULL;
    const asx_budget *ceiling;
    asx_budget budget;
    asx_task_id tid;
    asx_status st;
    asx_time now;

    if (k == NULL || slot_idx >= ASX_MAX_REGIONS) return 0u;
    r = &k->regions[slot_idx];
    if (!r->alive || r->state != ASX_REGION_FINALIZING) return 0u;
    if (r->poisoned) {
        if (asx_region_finalizer_outstanding_internal(r)) {
            r->finalization.disposition = ASX_FINALIZE_POISONED;
            r->finalization.last_status = ASX_E_REGION_POISONED;
        }
        return 0u;
    }
    if (r->finalizer.active) return 0u;
    if (asx_cleanup_take(&r->cleanup, &fn, &poll, &data) != ASX_OK) return 0u;

    /* finalizer_budget().with_deadline(now + FINALIZER_TIME_BUDGET_NANOS)
     * (state.rs:8878-8881) met with any region shutdown ceiling
     * (record/finalizer.rs BudgetedFinalizer, state.rs:8615). */
    now = asx_cancel_now_internal(k);
    budget = asx_budget_from_polls(finalizer_poll_budget_of(k));
    budget.deadline = finalizer_time_budget_ns_of(k) > UINT64_MAX - now
                          ? UINT64_MAX
                          : now + finalizer_time_budget_ns_of(k);
    ceiling = asx_region_ceiling_internal(r);
    if (ceiling != NULL) { budget = asx_budget_meet(&budget, ceiling); }

    r->finalizer.active = 1;
    r->finalizer.sync = fn != NULL;
    if (fn != NULL) {
        r->finalizer.run.fn = fn;
    } else {
        r->finalizer.run.poll = poll;
    }
    r->finalizer.data = data;
    r->finalizer.polls = 0u;
    r->finalizer.poll_budget = finalizer_poll_budget_of(k);
    r->finalizer.deadline = finalizer_time_budget_ns_of(k) > UINT64_MAX - now
                                ? UINT64_MAX
                                : now + finalizer_time_budget_ns_of(k);
    r->finalizer.has_ceiling = ceiling != NULL ? 1 : 0;
    r->finalizer.ceiling = ceiling != NULL ? *ceiling : asx_budget_infinite();
    r->finalizer.exhausted = 0;

    st = asx_task_spawn_finalizer_internal(asx_region_handle_for_slot(k, slot_idx),
                                           asx_finalizer_task_poll, r, &budget, &tid);
    if (st != ASX_OK) {
        /* Preserve LIFO order by restoring the entry on the cleanup stack, and
         * record an explicit slot-denial / poison disposition so callers see why
         * cleanup could not start. */
        asx_cleanup_handle h;
        asx_status push_st;
        r->finalizer.active = 0;
        push_st = fn != NULL ? asx_cleanup_push(&r->cleanup, fn, data, &h)
                             : asx_cleanup_push_async(&r->cleanup, poll, data, &h);
        (void)push_st;
        r->finalization.finalizers_denied_slot++;
        r->finalization.last_status = st;
        r->finalization.disposition =
            (st == ASX_E_REGION_POISONED) ? ASX_FINALIZE_POISONED : ASX_FINALIZE_SLOT_DENIED;
        return 0u;
    }

    r->finalizer.task_slot = (uint32_t)asx_handle_slot(tid);
    if (r->finalization.disposition == ASX_FINALIZE_NONE ||
        r->finalization.disposition == ASX_FINALIZE_SLOT_DENIED) {
        r->finalization.disposition = ASX_FINALIZE_PENDING;
        r->finalization.last_status = ASX_OK;
    }
    return 1u;
}

uint32_t asx_region_admit_finalizer_for_internal(asx_kernel *k, asx_region_id region) {
    asx_region_slot *r;
    if (k == NULL) return 0u;
    if (asx_region_slot_lookup(region, &r) != ASX_OK) return 0u;
    if (asx_kernel_of(region) != k) return 0u;
    return asx_region_admit_finalizer_slot_internal(k, (uint32_t)asx_handle_slot(region));
}

static int region_slot_in_subtree(const asx_kernel *k, uint32_t slot_idx, asx_region_id root) {
    asx_region_id cur;
    uint32_t depth;

    if (k == NULL || slot_idx >= k->region_count || !k->regions[slot_idx].alive) return 0;
    cur = asx_region_handle_for_slot(k, slot_idx);
    for (depth = 0u; depth < ASX_MAX_REGIONS && cur != ASX_INVALID_ID; depth++) {
        asx_region_slot *r;
        ASX_CHECKPOINT_WAIVER("bounded: depth < ASX_MAX_REGIONS");
        if (cur == root) return 1;
        if (asx_region_slot_lookup(cur, &r) != ASX_OK) return 0;
        cur = r->parent_id;
    }
    return 0;
}

uint32_t asx_region_admit_finalizers_subtree_internal(asx_kernel *k, asx_region_id region) {
    uint32_t admitted = 0u;
    uint32_t i;

    if (k == NULL) return 0u;
    for (i = 0; i < k->finalizing_count; i++) {
        ASX_CHECKPOINT_WAIVER("bounded: k->finalizing_count <= ASX_MAX_REGIONS");
        if (!region_slot_in_subtree(k, k->finalizing[i], region)) continue;
        admitted += asx_region_admit_finalizer_slot_internal(k, k->finalizing[i]);
    }
    return admitted;
}

uint32_t asx_region_admit_finalizers_internal(asx_kernel *k) {
    uint32_t admitted = 0u;
    uint32_t i;

    for (i = 0; i < k->finalizing_count; i++) {
        ASX_CHECKPOINT_WAIVER("bounded: k->finalizing_count <= ASX_MAX_REGIONS");
        admitted += asx_region_admit_finalizer_slot_internal(k, k->finalizing[i]);
    }
    return admitted;
}

void asx_region_fill_finalization_report_internal(asx_region_id region, const asx_region_slot *r,
                                                  asx_finalization_report *out) {
    const asx_kernel *k = asx_kernel_of(region);
    uint32_t i;
    uint32_t unresolved = 0u;
    uint32_t pending;

    memset(out, 0, sizeof(*out));
    out->region_state = r->state;
    out->poisoned = r->poisoned;
    out->has_shutdown_ceiling = r->has_shutdown_budget;
    out->finalizers_completed = r->finalization.finalizers_completed;
    out->finalizers_exhausted = r->finalization.finalizers_exhausted;
    out->finalizers_denied_slot = r->finalization.finalizers_denied_slot;
    out->polls_charged = r->finalization.polls_charged;
    pending = asx_cleanup_pending(&r->cleanup) + (r->finalizer.active ? 1u : 0u);
    out->finalizers_pending = pending;
    out->last_status = r->finalization.last_status;
    out->disposition = r->finalization.disposition;

    if (k != NULL) {
        for (i = 0; i < k->obligation_count; i++) {
            ASX_CHECKPOINT_WAIVER("bounded: k->obligation_count <= MAX_OBLIGATIONS");
            if (!k->obligations[i].alive) continue;
            if (k->obligations[i].region != region) continue;
            if (k->obligations[i].state == ASX_OBLIGATION_RESERVED) unresolved++;
        }
    }
    out->unresolved_obligations = unresolved;

    if (r->has_close_outcome) {
        out->has_close_outcome = 1;
        out->close_outcome = r->close_outcome;
    } else if (r->state == ASX_REGION_CLOSED) {
        out->has_close_outcome = 1;
        out->close_outcome = r->cancel_requested ? asx_outcome_cancelled(&r->cancel_reason)
                                                 : asx_outcome_make(ASX_OUTCOME_OK);
    }

    if (out->disposition == ASX_FINALIZE_NONE) {
        if (r->poisoned && (pending > 0u || unresolved > 0u)) {
            out->disposition = ASX_FINALIZE_POISONED;
            if (out->last_status == ASX_OK) out->last_status = ASX_E_REGION_POISONED;
        } else if (pending > 0u) {
            out->disposition = ASX_FINALIZE_PENDING;
        } else if (unresolved > 0u && r->state != ASX_REGION_OPEN) {
            out->disposition = ASX_FINALIZE_UNRESOLVED_OBLIGATIONS;
        } else if (r->state == ASX_REGION_CLOSED) {
            out->disposition = ASX_FINALIZE_COMPLETE;
        }
    }
}

asx_status asx_region_get_finalization_report(asx_region_id region, asx_finalization_report *out) {
    asx_region_slot *r;
    asx_status st;

    if (out == NULL) return ASX_E_INVALID_ARGUMENT;
    st = asx_region_slot_lookup(region, &r);
    if (st != ASX_OK) return st;
    asx_region_fill_finalization_report_internal(region, r, out);
    return ASX_OK;
}

asx_status asx_region_defer_async(asx_region_id region, asx_task_poll_fn poll_fn, void *user_data) {
    asx_region_slot *r;
    asx_cleanup_handle h;
    asx_status st;

    if (poll_fn == NULL) return ASX_E_INVALID_ARGUMENT;
    st = asx_region_finalizer_target(region, &r);
    if (st != ASX_OK) return st;
    return asx_cleanup_push_async(&r->cleanup, poll_fn, user_data, &h);
}
