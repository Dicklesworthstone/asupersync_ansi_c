/*
 * runtime/runtime.h — minimal walking-skeleton runtime API (bd-ix8.8)
 *
 * This header provides the initial public API for region/task lifecycle,
 * scheduling, and quiescence. The implementation is intentionally minimal
 * and explicitly non-final — it exists to prove layer wiring and provide
 * a baseline safety net for Phase 3 expansion.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef ASX_RUNTIME_H
#define ASX_RUNTIME_H

#include <asx/asx_config.h>
#include <asx/asx_export.h>
#include <asx/asx_ids.h>
#include <asx/asx_status.h>
#include <asx/core/budget.h>
#include <asx/core/cancel.h>
#include <asx/core/cleanup.h>
#include <asx/core/outcome.h>

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------
 * Arena capacity (fixed-size static arenas).
 *
 * Capacities are compile-time resource-plane knobs: override them with
 * -DASX_MAX_TASKS=4096 (etc.) to size the arenas for a deployment.
 * They bound how many records may be *resident at once*, not how many
 * may be created over the runtime's lifetime: slots are reclaimed with a
 * generation bump (see "Slot reclamation" below), so stale handles fail
 * closed with ASX_E_STALE_HANDLE instead of aliasing new records.
 *
 * Slot indices are 16-bit inside handles, so each arena is capped at
 * 65535 slots.
 * ------------------------------------------------------------------- */

/* A build-time resource class (ASX_RESOURCE_CLASS, asx_config.h) sizes
 * the arenas it does not find set explicitly. */
#if (ASX_MAX_REGIONS) < 1 || (ASX_MAX_REGIONS) > 65535
#error "ASX_MAX_REGIONS must be in [1, 65535]"
#endif
#if (ASX_MAX_TASKS) < 1 || (ASX_MAX_TASKS) > 65535
#error "ASX_MAX_TASKS must be in [1, 65535]"
#endif
#if (ASX_MAX_OBLIGATIONS) < 1 || (ASX_MAX_OBLIGATIONS) > 65535
#error "ASX_MAX_OBLIGATIONS must be in [1, 65535]"
#endif

/* -------------------------------------------------------------------
 * Task poll function signature
 *
 * A task's poll function is called by the scheduler. It returns:
 *   ASX_OK         — task completed successfully
 *   ASX_E_PENDING  — task needs more polls (not yet ready)
 *   any error      — task failed
 * ------------------------------------------------------------------- */

typedef asx_status (*asx_task_poll_fn)(void *user_data, asx_task_id self);

/* Optional destructor for region-owned captured task state. */
typedef void (*asx_task_state_dtor_fn)(void *state, uint32_t state_size);

/* Coroutine resume token embedded in captured task state structs. */
typedef struct asx_co_state {
    uint32_t line;
} asx_co_state;

#define ASX_CO_STATE_INIT {0u}

/* Protothread helpers:
 *  - ASX_CO_BEGIN must be paired with ASX_CO_END in the same function.
 *  - ASX_CO_YIELD returns ASX_E_PENDING and resumes at the next call.
 *  - State must live in region-owned captured task memory. */
#define ASX_CO_BEGIN(CO_STATE_PTR)                                                                 \
    switch ((CO_STATE_PTR)->line) {                                                                \
    case 0u:

#define ASX_CO_YIELD(CO_STATE_PTR)                                                                 \
    do {                                                                                           \
        (CO_STATE_PTR)->line = (uint32_t)__LINE__;                                                 \
        return ASX_E_PENDING;                                                                      \
    case __LINE__:;                                                                                \
    } while (0)

#define ASX_CO_END(CO_STATE_PTR)                                                                   \
    }                                                                                              \
    (CO_STATE_PTR)->line = 0u;                                                                     \
    return ASX_OK

/* -------------------------------------------------------------------
 * Region lifecycle
 * ------------------------------------------------------------------- */

/* Open a new region in a runtime.
 *
 * Preconditions: rt (initialized, or zeroed for the static kernel, tag 0), out_id non-NULL.
 * Postconditions: on success, *out_id holds a valid region handle in OPEN state.
 * Returns ASX_OK on success, ASX_E_INVALID_ARGUMENT if rt or out_id is NULL,
 *   ASX_E_INVALID_STATE if no runtime holds rt's tag (reset), ASX_E_RESOURCE_EXHAUSTED if full.
 * Slots: a CLOSED region's slot is reused (its handle then goes stale) once
 *   no task record of it remains: a completed task whose outcome has not been
 *   joined keeps the slot, so its join still works after the region closed.
 * Ownership: caller owns the returned handle; must close via asx_region_close
 *   or asx_region_drain.
 * Thread-safety: not thread-safe; single-threaded mode only.
 * See: API_MISUSE_CATALOG.md § Region Lifecycle. */
ASX_API ASX_MUST_USE asx_status asx_region_open(const asx_runtime *rt, asx_region_id *out_id);

/* Open a child region under an existing OPEN parent region.
 *
 * Preconditions: parent must be a valid OPEN, unpoisoned region handle;
 *   out_child must not be NULL.
 * Postconditions: on success, *out_child holds a valid OPEN child region.
 *   The child's parent_id is set to parent and the child is appended to the
 *   parent's bounded children[] list.
 * Returns ASX_OK on success, ASX_E_INVALID_ARGUMENT if out_child is NULL,
 *   ASX_E_NOT_FOUND if parent is invalid, ASX_E_STALE_HANDLE if generation
 *   mismatch, ASX_E_REGION_CLOSED if parent is not OPEN (closing or closed),
 *   ASX_E_REGION_POISONED if parent is poisoned, or
 *   ASX_E_RESOURCE_EXHAUSTED if the parent's child list or region arena is full.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_region_open_child(asx_region_id parent,
                                                      asx_region_id *out_child);

/* Initiate region close. Transitions: Open → Closing → Closed.
 *
 * Preconditions: id must be a valid region handle for an OPEN region.
 * Postconditions: region transitions toward CLOSED; tasks are drained.
 * Returns ASX_OK on success, ASX_E_NOT_FOUND if id is invalid,
 *   ASX_E_STALE_HANDLE if generation mismatch, ASX_E_REGION_POISONED
 *   if the region is poisoned, ASX_E_INVALID_TRANSITION if already closed.
 * Thread-safety: not thread-safe; single-threaded mode only.
 * See: API_MISUSE_CATALOG.md § Region Lifecycle. */
ASX_API ASX_MUST_USE asx_status asx_region_close(asx_region_id id);

/* Query the current state of a region.
 *
 * Preconditions: out_state must not be NULL; id must be a valid handle.
 * Postconditions: on success, *out_state holds the current region state.
 * Returns ASX_OK on success, ASX_E_INVALID_ARGUMENT if out_state is NULL,
 *   ASX_E_NOT_FOUND if id is invalid or wrong type tag,
 *   ASX_E_STALE_HANDLE if generation mismatch.
 * Thread-safety: not thread-safe; single-threaded mode only.
 * See: API_MISUSE_CATALOG.md § Region Lifecycle. */
ASX_API ASX_MUST_USE asx_status asx_region_get_state(asx_region_id id, asx_region_state *out_state);

/* -------------------------------------------------------------------
 * Region poison / containment
 *
 * When a region is poisoned, all mutating operations (spawn, close,
 * schedule) return ASX_E_REGION_POISONED. Read-only queries (get_state,
 * is_poisoned) remain available for diagnostics. Poisoning is
 * irreversible within a region lifetime — the region must be drained
 * or abandoned. This provides deterministic containment after
 * invariant violations without undefined behavior.
 * ------------------------------------------------------------------- */

/* Poison a region, preventing further mutating operations.
 *
 * Preconditions: id must be a valid region handle.
 * Postconditions: region is permanently poisoned; mutating APIs return
 *   ASX_E_REGION_POISONED; queries (get_state, is_poisoned) still work.
 * Returns ASX_OK on success or if already poisoned (idempotent),
 *   ASX_E_NOT_FOUND if id is invalid.
 * Thread-safety: not thread-safe; single-threaded mode only.
 * See: API_MISUSE_CATALOG.md § Region Lifecycle. */
ASX_API ASX_MUST_USE asx_status asx_region_poison(asx_region_id id);

/* Query whether a region is poisoned. Sets *out to 1 if poisoned, 0 if not.
 *
 * Preconditions: out must not be NULL; id must be a valid handle.
 * Postconditions: *out is set to 1 (poisoned) or 0 (not poisoned).
 * Returns ASX_OK on success, ASX_E_INVALID_ARGUMENT if out is NULL,
 *   ASX_E_NOT_FOUND if id is invalid.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_region_is_poisoned(asx_region_id id, int *out);

/* Apply the active containment policy to a region after a fault.
 *
 * Behavior depends on the active safety profile:
 *   FAIL_FAST: returns the fault status (caller should abort).
 *   POISON_REGION: poisons the region and returns the fault.
 *   ERROR_ONLY: returns the fault status without side effects.
 *
 * Preconditions: id must be a valid region handle; fault should be an error.
 * Postconditions: policy-dependent; region may be poisoned.
 * Returns the fault status (always non-OK).
 * Thread-safety: not thread-safe; single-threaded mode only.
 * See: API_MISUSE_CATALOG.md § Containment After Misuse. */
ASX_API ASX_MUST_USE asx_status asx_region_contain_fault(asx_region_id id, asx_status fault);

/* -------------------------------------------------------------------
 * Task lifecycle
 * ------------------------------------------------------------------- */

/* Spawn a task within a region. The poll_fn will be called by the
 * scheduler until it returns ASX_OK or an error.
 *
 * Preconditions: region must be OPEN and not poisoned; poll_fn must
 *   not be NULL; out_id must not be NULL.
 * Postconditions: on success, *out_id holds a valid task handle in
 *   CREATED state; task is queued for scheduling.
 * Returns ASX_OK on success, ASX_E_INVALID_ARGUMENT if poll_fn or
 *   out_id is NULL, ASX_E_NOT_FOUND if region is invalid,
 *   ASX_E_STALE_HANDLE if generation mismatch,
 *   ASX_E_REGION_CLOSED if region is closing or closed,
 *   ASX_E_REGION_POISONED if region is poisoned,
 *   ASX_E_RESOURCE_EXHAUSTED if the task arena is full.
 * Ownership: user_data is borrowed (caller retains ownership).
 * Thread-safety: not thread-safe; single-threaded mode only.
 * See: API_MISUSE_CATALOG.md § Task Lifecycle. */
ASX_API ASX_MUST_USE asx_status asx_task_spawn(asx_region_id region, asx_task_poll_fn poll_fn,
                                               void *user_data, asx_task_id *out_id);

/* Spawn required cleanup work. Unlike ordinary spawn, accepts OPEN or
 * FINALIZING regions. Only FINALIZING cleanup bypasses the region's
 * max_tasks limit; the physical task arena limit still applies.
 * Other errors and borrowed user_data ownership match asx_task_spawn.
 * Work spawned by a task in cancellation cleanup inherits its deadline,
 * cost quota and priority, with an unbounded poll quota: the parent's
 * cleanup poll quota bounds only the parent's own drain.
 * Region drain waits for these tasks and does not re-cancel work admitted
 * during FINALIZING. Explicit task cancellation still applies normally. */
ASX_API ASX_MUST_USE asx_status asx_task_spawn_cleanup(asx_region_id region,
                                                       asx_task_poll_fn poll_fn, void *user_data,
                                                       asx_task_id *out_id);

/* Spawn a task with captured state allocated from the region arena.
 * The returned state pointer is stable for the task lifetime and is
 * automatically passed as user_data to poll_fn.
 *
 * Preconditions: region must be OPEN and not poisoned; poll_fn and
 *   out_id must not be NULL; state_size must be > 0 if out_state != NULL.
 * Postconditions: on success, *out_id holds a task handle; *out_state
 *   (if non-NULL) points to region-owned memory of state_size bytes.
 * Returns ASX_OK on success, ASX_E_INVALID_ARGUMENT if poll_fn or
 *   out_id is NULL, ASX_E_NOT_FOUND if region is invalid,
 *   ASX_E_REGION_CLOSED if region is closing or closed,
 *   ASX_E_REGION_POISONED if poisoned,
 *   ASX_E_RESOURCE_EXHAUSTED if task or capture arena is full.
 * Ownership: state memory is region-owned; freed on region drain.
 *   state_dtor (if non-NULL) is called before deallocation.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_task_spawn_captured(asx_region_id region,
                                                        asx_task_poll_fn poll_fn,
                                                        uint32_t state_size,
                                                        asx_task_state_dtor_fn state_dtor,
                                                        asx_task_id *out_id, void **out_state);

/* Region-owned captured state for cleanup-only work. Admission matches
 * asx_task_spawn_cleanup; capture/destructor ownership and failure atomicity
 * match asx_task_spawn_captured. Both output pointers are required. */
ASX_API ASX_MUST_USE asx_status asx_task_spawn_cleanup_captured(
    asx_region_id region, asx_task_poll_fn poll_fn, uint32_t state_size,
    asx_task_state_dtor_fn state_dtor, asx_task_id *out_id, void **out_state);

/* -------------------------------------------------------------------
 * Budgets (deadlines, poll quotas, cost quotas)
 *
 * Every region carries a budget, inherited by its tasks and narrowed for
 * child regions with asx_budget_meet(). A task's budget is enforced by the
 * scheduler before each poll:
 *   - deadline reached     -> cancel with ASX_CANCEL_DEADLINE (a parked
 *                             task is woken by a timer at the deadline);
 *   - poll quota used up   -> cancel with ASX_CANCEL_POLL_QUOTA;
 *   - cost quota spent     -> a checkpoint that finds it exactly 0
 *                             cancels with ASX_CANCEL_COST_BUDGET.
 * Cancelled tasks then run their bounded cleanup as usual. Deadlines use
 * the runtime clock (virtual time in deterministic builds). The default
 * budget is asx_budget_infinite(): nothing is enforced.
 * ------------------------------------------------------------------- */

/* Spawn a task whose budget is meet(region budget, *budget).
 * Same contract and errors as asx_task_spawn; budget may be NULL
 * (unconstrained). Called by the host, the task's budget is exactly
 * `budget`, as Rust's RuntimeState::create_task; called from a task, its
 * deadline and quotas are met with that task's budget (its own region) or
 * the region's (a region the task opened), and its priority is `budget`'s,
 * as cx.spawn_in(&cx.scope_with_budget(budget)). */
ASX_API ASX_MUST_USE asx_status asx_task_spawn_with_budget(asx_region_id region,
                                                           asx_task_poll_fn poll_fn,
                                                           void *user_data,
                                                           const asx_budget *budget,
                                                           asx_task_id *out_id);

/* Open a child region whose budget is meet(parent budget, *budget). Its
 * child regions meet it, and a task spawns into it with it from another
 * region (child.cx().spawn); a host-spawned task takes only its own budget
 * (asx_task_spawn_with_budget). Same contract and errors as
 * asx_region_open_child; budget may be NULL. */
ASX_API ASX_MUST_USE asx_status asx_region_open_child_with_budget(asx_region_id parent,
                                                                  const asx_budget *budget,
                                                                  asx_region_id *out_child);

/* Open a child region from inside task `self`'s poll, as Rust's
 * Cx::open_child_region does: under lab dispatch the open is a command the
 * scheduler applies at the start of its next step, after spawn admissions.
 * The first call queues it, parks the task and returns ASX_E_PENDING; the
 * task is woken once it is applied, and the next call returns the open's
 * status (that of asx_region_open_child_with_budget) and the region.
 * Without lab dispatch the open is applied at once. The child's budget is
 * the meet of `self`'s current budget (unbounded poll quota once it is in
 * cleanup), `budget` (may be NULL) and the parent region's, as Rust starts
 * from the opener's Cx::inherited_budget. A task awaits one region command
 * at a time (ASX_E_INVALID_STATE while it awaits a close).
 * ASX_E_RESOURCE_EXHAUSTED: the command queue is full; nothing changed. */
ASX_API ASX_MUST_USE asx_status asx_region_open_child_poll(asx_task_id self, asx_region_id parent,
                                                           const asx_budget *budget,
                                                           asx_region_id *out_child);

/* Cancel a child region from inside a task, as Rust's ChildRegion::cancel
 * does: under lab dispatch a command applied at the start of the next
 * step, after spawn admissions (the region's tasks are cancelled then);
 * without it, asx_region_cancel at once. The reason is copied; its message
 * and cause must stay valid, as for asx_region_cancel. A region that has
 * closed and whose slot was reused (stale handle) only gets the
 * ASX_TRACE_REGION_CANCELLED event, as Rust records region.cancelled for a
 * region whose record is gone; the call returns ASX_OK.
 * ASX_E_RESOURCE_EXHAUSTED: the command queue is full; nothing changed. */
ASX_API ASX_MUST_USE asx_status asx_region_cancel_request(asx_region_id region,
                                                          const asx_cancel_reason *reason);

/* Request the close of a child region without waiting (Rust's ChildRegion
 * Close command, also its drop backstop): asx_region_cancel_request with
 * the reason Rust closes with, a User cancel "owned child region body
 * finished" with CancelReason::user's default attribution (the region in
 * slot 0, the first one opened; no task; 1 s). Its remaining tasks are
 * cancelled and it closes when they end. */
ASX_API ASX_MUST_USE asx_status asx_region_close_request(asx_region_id region);

/* Close a child region from inside task `self`'s poll and wait until it is
 * CLOSED (Rust ChildRegion::close): the first call requests the close as
 * asx_region_close_request does; while the region is not CLOSED the task
 * parks and the call returns ASX_E_PENDING; the region's CLOSED transition
 * wakes it, and the next call returns ASX_OK. */
ASX_API ASX_MUST_USE asx_status asx_region_close_poll(asx_task_id self, asx_region_id region);

/* Read a region's budget. Returns ASX_OK, ASX_E_INVALID_ARGUMENT if out is
 * NULL, ASX_E_NOT_FOUND / ASX_E_STALE_HANDLE for invalid handles. */
ASX_API ASX_MUST_USE asx_status asx_region_get_budget(asx_region_id id, asx_budget *out);

/* Read a region's parent (ASX_INVALID_ID for a root region). Returns
 * ASX_OK, ASX_E_INVALID_ARGUMENT if out is NULL, ASX_E_NOT_FOUND /
 * ASX_E_STALE_HANDLE for invalid handles. */
ASX_API ASX_MUST_USE asx_status asx_region_get_parent(asx_region_id id, asx_region_id *out);

/* Region admission limits (Rust RegionLimits, record/region.rs:208): each
 * caps the region's live work, and ASX_REGION_UNLIMITED (every field of a
 * new region) means no cap. An admission that would exceed one is refused
 * with ASX_E_ADMISSION_LIMIT and changes nothing:
 *   max_tasks        tasks spawned into the region that have not completed
 *                    (a spawn while the region is Finalizing, cleanup
 *                    work, is exempt, as in Rust);
 *   max_children     child regions that have not closed;
 *   max_obligations  obligations reserved in the region and not resolved.
 * A refused spawn from a poll under lab dispatch is delivered like a
 * closed-region refusal (asx_scheduler_last_spawn_refusal). */
#define ASX_REGION_UNLIMITED UINT32_MAX

typedef struct {
    uint32_t max_tasks;
    uint32_t max_children;
    uint32_t max_obligations;
} asx_region_limits;

/* Replace a region's admission limits (Rust set_region_limits). Lowering a
 * limit below the current count refuses new admissions only. Returns
 * ASX_E_INVALID_ARGUMENT if limits is NULL, ASX_E_NOT_FOUND /
 * ASX_E_STALE_HANDLE for invalid handles. */
ASX_API ASX_MUST_USE asx_status asx_region_set_limits(asx_region_id id,
                                                      const asx_region_limits *limits);

/* Read a region's admission limits. Same errors as asx_region_set_limits. */
ASX_API ASX_MUST_USE asx_status asx_region_get_limits(asx_region_id id, asx_region_limits *out);

/* Read a task's remaining budget. Same errors as asx_region_get_budget. */
ASX_API ASX_MUST_USE asx_status asx_task_get_budget(asx_task_id id, asx_budget *out);

/* Read the cleanup budget a cancelled task carries: its cancel's cleanup
 * budget, met with every later request's (it becomes the task's budget
 * once the task acknowledges the cancel).
 * Returns ASX_OK, ASX_E_INVALID_STATE if the task has no pending cancel or
 * has completed, ASX_E_INVALID_ARGUMENT if out is NULL, ASX_E_NOT_FOUND /
 * ASX_E_STALE_HANDLE for invalid handles.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_task_get_cleanup_budget(asx_task_id id, asx_budget *out);

/* Charge `cost` units against the task's cost quota, as Rust's
 * Budget::consume_cost. When the quota cannot cover it, the charge is
 * refused: ASX_E_COST_QUOTA_EXHAUSTED, the quota untouched, no cancel. A
 * quota spent to exactly 0 cancels the task with ASX_CANCEL_COST_BUDGET at
 * its next checkpoint. Returns ASX_OK when charged, ASX_E_NOT_FOUND /
 * ASX_E_STALE_HANDLE for invalid handles. */
ASX_API ASX_MUST_USE asx_status asx_task_consume_cost(asx_task_id self, uint64_t cost);

/* Query the current state of a task.
 *
 * Preconditions: out_state must not be NULL; id must be a valid handle.
 * Postconditions: on success, *out_state holds the current task state.
 * Returns ASX_OK on success, ASX_E_INVALID_ARGUMENT if out_state is NULL,
 *   ASX_E_NOT_FOUND if id is invalid or wrong type tag.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_task_get_state(asx_task_id id, asx_task_state *out_state);

/* Query the outcome of a completed task.
 *
 * Preconditions: out_outcome must not be NULL; task must be COMPLETED.
 * Postconditions: on success, *out_outcome holds the task's final outcome.
 * Returns ASX_OK on success, ASX_E_INVALID_ARGUMENT if out_outcome is NULL,
 *   ASX_E_NOT_FOUND if id is invalid,
 *   ASX_E_TASK_NOT_COMPLETED if the task has not finished.
 * Thread-safety: not thread-safe; single-threaded mode only.
 * See: API_MISUSE_CATALOG.md § Task Lifecycle. */
ASX_API ASX_MUST_USE asx_status asx_task_get_outcome(asx_task_id id, asx_outcome *out_outcome);

/* -------------------------------------------------------------------
 * Slot reclamation: join / detach
 *
 * A completed task keeps its arena slot (and therefore its outcome)
 * until one of the following releases it:
 *   - asx_task_join() consumes the outcome and frees the slot;
 *   - asx_task_detach() marks the task so its slot is freed the moment
 *     it completes (or immediately if it already has);
 *   - its region reaches CLOSED and the arena later needs the capacity
 *     (allocation-pressure reclamation, lowest slot index first), or the
 *     CLOSED region slot itself is recycled.
 *
 * Reuse order is deterministic for identical spawn/release sequences.
 * After release, every old handle reports ASX_E_STALE_HANDLE or
 * ASX_E_NOT_FOUND; it never observes the slot's next occupant.
 *
 * Long-lived regions that keep spawning work (servers, supervisors)
 * must join or detach their tasks, exactly as a Rust JoinHandle must be
 * awaited or dropped.
 * ------------------------------------------------------------------- */

/* Consume a completed task's outcome and release its slot.
 *
 * Preconditions: id must be a valid task handle.
 * Postconditions: on success, *out_outcome (if non-NULL) holds the final
 *   outcome and the handle is invalidated.
 * Returns ASX_OK on success, ASX_E_NOT_FOUND / ASX_E_STALE_HANDLE for
 *   invalid handles, ASX_E_TASK_NOT_COMPLETED if the task is still live
 *   (the slot is left untouched).
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_task_join(asx_task_id id, asx_outcome *out_outcome);

/* Detach a task: its slot is released as soon as it completes.
 * Detaching an already-completed task releases it immediately.
 * Detaching twice is a no-op while the task is live.
 *
 * Returns ASX_OK on success, ASX_E_NOT_FOUND / ASX_E_STALE_HANDLE for
 *   invalid handles.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_task_detach(asx_task_id id);

/* -------------------------------------------------------------------
 * Cancellation (bd-2cw.3)
 *
 * Tasks can be cancelled through explicit request or propagation
 * from parent regions. Cancellation follows a strict phase protocol:
 *   Running → CancelRequested → Cancelling → Finalizing → Completed
 *
 * The checkpoint API allows tasks to observe and acknowledge
 * cancellation, applying cleanup budgets for bounded completion.
 * ------------------------------------------------------------------- */

/* Result from asx_checkpoint(): tells the task its cancel status. */
typedef struct {
    asx_cancel_phase phase;   /* current phase (or 0 if not cancelled) */
    int cancelled;            /* nonzero if cancel is active */
    uint32_t polls_remaining; /* cleanup budget left */
    asx_cancel_kind kind;     /* cancel kind (if cancelled or masked) */
    int masked;               /* cancel pending but deferred by asx_task_mask() */
} asx_checkpoint_result;

/* Maximum nesting of asx_task_mask() sections (INV-MASK-BOUNDED):
 * ASX_MAX_MASK_DEPTH, fixed at asupersync's 64 by asx_config.h. */

/* Request cancellation of a task. Transitions Running → CancelRequested.
 * No-op if already in cancel or terminal state.
 *
 * Preconditions: id must be a valid task handle.
 * Postconditions: task enters CancelRequested phase (if Running).
 * Returns ASX_OK on success or if already cancelling/completed,
 *   ASX_E_NOT_FOUND if id is invalid.
 * Thread-safety: not thread-safe; single-threaded mode only.
 * See: API_MISUSE_CATALOG.md § Task Lifecycle. */
ASX_API ASX_MUST_USE asx_status asx_task_cancel(asx_task_id id, asx_cancel_kind kind);

/* Cancel with explicit origin attribution (for propagation tracing).
 *
 * Preconditions: id must be a valid task handle.
 * Postconditions: same as asx_task_cancel; origin recorded for tracing.
 * Returns ASX_OK on success, ASX_E_NOT_FOUND if id is invalid.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_task_cancel_with_origin(asx_task_id id, asx_cancel_kind kind,
                                                            asx_region_id origin_region,
                                                            asx_task_id origin_task);

/* Cancel with a complete reason: kind, origin region and task, timestamp,
 * message and cause (Rust CancelReason). A task already cancelled is
 * strengthened: the winning reason replaces the current one whole (see
 * asx_cancel_strengthen). The message and cause are borrowed and must
 * outlive the task's record.
 *
 * asx_task_cancel stamps the current time and attributes the cancel to the
 * task's own region; asx_task_cancel_with_origin stamps the current time.
 * A direct task cancel records no ASX_TRACE_CANCEL_REQUEST, as Rust's
 * RuntimeState::cancel_task and task-handle aborts record none
 * (state.rs:3429); region cancellation does (asx_region_cancel).
 *
 * Returns ASX_OK (also for a completed task), ASX_E_INVALID_ARGUMENT if
 * reason is NULL, a lookup error for a bad handle.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_task_cancel_with_reason(asx_task_id id,
                                                            const asx_cancel_reason *reason);

/* Abort a task through its join handle, as Rust's
 * JoinHandle::abort_with_reason does: under lab dispatch the abort is a
 * command applied at the start of the next scheduler step, after spawn
 * admissions (a target spawned in the current step takes it as it is
 * admitted, onto the cancel lane only); aborts of one task queued in the
 * same step are strengthened into one. Applied, it cancels like
 * asx_task_cancel_with_reason, and a later abort that strengthens the
 * reason or cleanup budget schedules the task's cancel again. Without lab
 * dispatch it applies at once. The reason is copied; its message and cause
 * must stay valid. Returns ASX_OK (also for a completed task),
 * ASX_E_INVALID_ARGUMENT if reason is NULL, a lookup error for a bad
 * handle, ASX_E_RESOURCE_EXHAUSTED if the command queue is full (nothing
 * changed). */
ASX_API ASX_MUST_USE asx_status asx_task_abort_request(asx_task_id target,
                                                       const asx_cancel_reason *reason);

/* Propagate cancellation to all tasks in a region.
 *
 * Preconditions: region must be a valid region handle.
 * Postconditions: all running tasks in the region enter CancelRequested.
 * Returns the number of tasks that received the cancel signal.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API uint32_t asx_cancel_propagate(asx_region_id region, asx_cancel_kind kind);

/* Cancel a region (Rust RuntimeState::cancel_request). Every region of
 * the subtree, parent first:
 *   - records ASX_TRACE_REGION_CANCELLED with its reason: `reason` for
 *     `region`; for a descendant, ParentCancelled attributed to its parent,
 *     stamped with reason->timestamp and caused by the parent's reason;
 *   - begins closing (Open -> Closing, ASX_TRACE_REGION_CLOSE), or, if
 *     already closing, strengthens its stored reason (asx_cancel_strengthen).
 * Then every live task of the subtree is cancelled with its region's
 * reason (a newly cancelled task records ASX_TRACE_CANCEL_REQUEST). Regions
 * already without live work finalize at once; the others close as their
 * last task completes. Closing regions admit no new tasks.
 *
 * The message and cause of `reason` are borrowed and must outlive the
 * region. *out_cancelled (if non-NULL) receives the number of tasks
 * reached.
 * Returns ASX_OK, ASX_E_INVALID_ARGUMENT if reason is NULL, or a lookup
 * error for a bad handle.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_region_cancel(asx_region_id region,
                                                  const asx_cancel_reason *reason,
                                                  uint32_t *out_cancelled);

/* Read a region's (strengthened) cancel reason. Returns ASX_OK,
 * ASX_E_INVALID_ARGUMENT if out is NULL, a lookup error for a bad handle,
 * or ASX_E_NOT_FOUND if the region was never cancelled. */
ASX_API ASX_MUST_USE asx_status asx_region_get_cancel_reason(asx_region_id region,
                                                             asx_cancel_reason *out);

/* Task checkpoint: observe cancel status and advance phase.
 * If in CancelRequested, transitions to Cancelling and applies
 * cleanup budget. Returns cancel status in *out.
 *
 * A checkpoint also observes the task's budget deadline: once it has
 * passed, the task is cancelled with ASX_CANCEL_DEADLINE right here,
 * without waiting for the scheduler's next pre-poll check.
 *
 * While the task is masked (asx_task_mask), a pending cancel is not
 * acknowledged: *out reports cancelled = 0, masked = 1 and the pending
 * kind, and the phase stays CancelRequested.
 *
 * Preconditions: self must be a valid task handle; out must not be NULL.
 * Postconditions: *out contains current cancel phase and budget.
 * Returns ASX_OK on success, ASX_E_INVALID_ARGUMENT if out is NULL,
 *   ASX_E_NOT_FOUND if self is invalid.
 * Thread-safety: not thread-safe; single-threaded mode only.
 * See: API_MISUSE_CATALOG.md § Task Lifecycle. */
ASX_API ASX_MUST_USE asx_status asx_checkpoint(asx_task_id self, asx_checkpoint_result *out);

/* Advance from Cancelling → Finalizing. Call when cleanup is done.
 *
 * Preconditions: id must be a valid task handle in Cancelling phase.
 * Postconditions: task transitions to Finalizing phase.
 * Returns ASX_OK on success, ASX_E_NOT_FOUND if id is invalid,
 *   ASX_E_INVALID_STATE if task is not in the Cancelling phase.
 * Thread-safety: not thread-safe; single-threaded mode only.
 * See: API_MISUSE_CATALOG.md § Task Lifecycle. */
ASX_API ASX_MUST_USE asx_status asx_task_finalize(asx_task_id id);

/* Query the cancel phase of a task.
 *
 * Preconditions: out must not be NULL; id must be a valid task handle.
 * Postconditions: on success, *out holds the current cancel phase.
 * Returns ASX_OK on success, ASX_E_INVALID_ARGUMENT if out is NULL,
 *   ASX_E_NOT_FOUND if id is invalid.
 * Thread-safety: not thread-safe; single-threaded mode only.
 * See: API_MISUSE_CATALOG.md § Task Lifecycle. */
ASX_API ASX_MUST_USE asx_status asx_task_get_cancel_phase(asx_task_id id, asx_cancel_phase *out);

/* Read the reason a task was cancelled with (the strengthened reason once
 * several cancels arrived). Available while the task's slot is held, so
 * also for a completed, not yet joined task: a cancelled outcome's reason.
 *
 * Returns ASX_OK, ASX_E_INVALID_ARGUMENT if out is NULL, a lookup error
 * for a bad handle, or ASX_E_NOT_FOUND if the task was never cancelled.
 * The message and cause pointers are borrowed from the runtime.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_task_get_cancel_reason(asx_task_id id, asx_cancel_reason *out);

/* Enter a cancel-masked critical section (nestable).
 *
 * While a task's mask depth is nonzero, cancellation is deferred: it is
 * still recorded (and strengthened) but asx_checkpoint() does not
 * acknowledge it, and the scheduler neither consumes cleanup polls nor
 * force-completes the task. Use for short sections that must not be
 * interrupted (committing a transaction, flushing a buffer, finalizers);
 * the mask may span polls. Every mask must be paired with
 * asx_task_unmask().
 *
 * Preconditions: self must be a live, non-completed task handle.
 * Returns ASX_OK, ASX_E_NOT_FOUND / ASX_E_STALE_HANDLE for a bad handle,
 *   ASX_E_INVALID_STATE for a completed task or when the depth would
 *   exceed ASX_MAX_MASK_DEPTH.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_task_mask(asx_task_id self);

/* Leave the innermost masked section. When the depth returns to zero a
 * pending cancel becomes observable at the next checkpoint.
 *
 * Returns ASX_OK, a lookup error for a bad handle, or ASX_E_INVALID_STATE
 *   when the task is not masked.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_task_unmask(asx_task_id self);

/* Run body(user_data, self) once within a synchronous cancellation mask
 * (Rust Cx::masked). The mask is released whenever body returns, including
 * an error or ASX_E_PENDING. Nested calls release only their own level.
 * The returned status is body's status, unless releasing the mask fails.
 *
 * A NULL body or a failed mask admission invokes no callback. A callback
 * must balance any additional raw asx_task_mask/asx_task_unmask calls and
 * must return normally; this API does not retain a mask across polls.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_task_masked(asx_task_id self, asx_task_poll_fn body,
                                                void *user_data);

/* Query a task's current mask depth.
 *
 * Returns ASX_OK, ASX_E_INVALID_ARGUMENT if out_depth is NULL, or a
 *   lookup error for a bad handle.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_task_mask_depth(asx_task_id id, uint32_t *out_depth);

/* -------------------------------------------------------------------
 * Obligation lifecycle
 *
 * An obligation is a linear resource (send permit, ack, lease, ...) that
 * must be committed or aborted exactly once. Each obligation records its
 * kind and its holder task. When a holder completes with obligations still
 * RESERVED, each is a leak, whether or not the holder was cancelled (as
 * Rust, where a body ending with an unresolved token drops it and the drop
 * posts a Leak), handled by the runtime's leak_response policy: PANIC, the
 * default as in Rust (marked LEAKED, fault reported through the region's containment policy),
 * LOG (LEAKED + log record), SILENT (LEAKED), or RECOVER (aborted with
 * ASX_OBLIGATION_ABORT_ERROR, as Rust's Recover aborts with
 * ObligationAbortReason::Error, runtime/state.rs:5781-5797; the leak is
 * still counted by asx_obligation_leak_count). The optional leak_escalation
 * threshold switches policy once N leaks are counted, the one reaching N
 * included.
 * Obligations without a holder (reserved outside any task) are not
 * auto-resolved: an unresolved one blocks its region's finalization with
 * ASX_E_OBLIGATIONS_UNRESOLVED.
 * ------------------------------------------------------------------- */

typedef enum {
    ASX_OBLIGATION_KIND_GENERIC = 0,
    ASX_OBLIGATION_KIND_SEND_PERMIT = 1,
    ASX_OBLIGATION_KIND_ACK = 2,
    ASX_OBLIGATION_KIND_LEASE = 3,
    ASX_OBLIGATION_KIND_IO_OP = 4,
    ASX_OBLIGATION_KIND_SEMAPHORE_PERMIT = 5,
    ASX_OBLIGATION_KIND_TRANSACTION = 6
} asx_obligation_kind;

typedef enum {
    ASX_OBLIGATION_ABORT_NONE = 0,     /* not aborted */
    ASX_OBLIGATION_ABORT_EXPLICIT = 1, /* asx_obligation_abort() */
    ASX_OBLIGATION_ABORT_CANCEL = 2,   /* aborted because of a cancellation */
    ASX_OBLIGATION_ABORT_ERROR = 3     /* an error path, or a leak RECOVER aborted */
} asx_obligation_abort_reason;

typedef struct asx_obligation_info {
    asx_obligation_state state;
    asx_obligation_kind kind;
    asx_region_id region;
    asx_task_id holder; /* the task that holds it: every obligation has one */
    asx_obligation_abort_reason abort_reason;
    /* How long the obligation was held, in the runtime clock's nanoseconds:
     * from the moment its reserve was applied to the moment its commit,
     * abort or leak was (Rust's duration_ns on those trace events). 0 while
     * it is still RESERVED. Virtual time in a deterministic build, so it is
     * replayable there. */
    asx_time held_ns;
} asx_obligation_info;

/* Reserve an obligation with an explicit kind and holder task.
 * `holder` must be a live task of `region`: an obligation always has one
 * (Rust creates a token only through a task's Cx), and this is how the
 * host, outside any poll, reserves on a task's behalf.
 * Returns ASX_OK, ASX_E_INVALID_ARGUMENT for NULL out_id / bad kind /
 *   holder ASX_INVALID_ID,
 *   ASX_E_NOT_FOUND / ASX_E_STALE_HANDLE for a bad region or holder,
 *   ASX_E_INVALID_STATE if the holder already completed or belongs to
 *   another region, plus the region errors of asx_obligation_reserve.
 *
 * This is Rust's checked registration (Cx::try_register_obligation_checked,
 * cx/cx.rs:1746): it is admitted against the region's max_obligations at
 * the call. Under lab dispatch, inside a poll, the obligation operations of
 * the poll (reserve, commit, abort, drop) are posts applied in order when
 * the poll returns, as Rust's obligation mailbox does: their trace events
 * are emitted then; a checked obligation's resolution releases its region
 * count at the call.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_obligation_reserve_ex(asx_region_id region,
                                                          asx_obligation_kind kind,
                                                          asx_task_id holder,
                                                          asx_obligation_id *out_id);

/* Register a permit's obligation, as Rust's unchecked registration does
 * for a semaphore, channel or oneshot permit (Cx::try_register_obligation,
 * cx/cx.rs:1808). Under lab dispatch, inside a poll, the registration is
 * a post admitted against the region's max_obligations only when the poll
 * returns, and a refused one leaves the permit untracked: its id stops
 * resolving (later commit/abort return a lookup error); its resolutions
 * release the region count when applied too. Otherwise it is
 * asx_obligation_reserve_ex. Same errors. */
ASX_API ASX_MUST_USE asx_status asx_obligation_register(asx_region_id region,
                                                        asx_obligation_kind kind,
                                                        asx_task_id holder,
                                                        asx_obligation_id *out_id);

/* Query kind/holder/state/abort reason of an obligation.
 * Returns ASX_OK, ASX_E_INVALID_ARGUMENT if out is NULL, or
 *   ASX_E_NOT_FOUND / ASX_E_STALE_HANDLE for invalid handles. */
ASX_API ASX_MUST_USE asx_status asx_obligation_get_info(asx_obligation_id id,
                                                        asx_obligation_info *out);

/* Cumulative obligations rt recorded as leaked since its reset (0 for a NULL or unheld rt). */
ASX_API uint64_t asx_obligation_leak_count(const asx_runtime *rt);

/* Reserve an obligation within a region. The obligation starts in
 * the RESERVED state and must eventually be committed or aborted.
 * Kind is GENERIC; the holder is the task currently being polled
 * (asx_task_current()). Outside a poll there is no holder, and an
 * obligation without one is refused, as Rust has no token without a task:
 * a host reserves with asx_obligation_reserve_ex and a named holder.
 *
 * Preconditions: region must be OPEN and not poisoned; out_id must
 *   not be NULL; called from a task's poll, the task being a task of
 *   the region.
 * Postconditions: on success, *out_id holds a valid obligation handle
 *   in RESERVED state, held by the polled task. A refusal creates
 *   nothing: no slot, count, trace event or ghost record.
 * Returns ASX_OK on success, ASX_E_INVALID_ARGUMENT if out_id is NULL,
 *   ASX_E_NOT_FOUND if region is invalid, ASX_E_STALE_HANDLE if
 *   generation mismatch, ASX_E_REGION_POISONED if poisoned,
 *   ASX_E_REGION_CLOSED if the region is not OPEN,
 *   ASX_E_INVALID_STATE if the polled task belongs to another region,
 *   ASX_E_PERMISSION_DENIED outside a poll (no holder),
 *   ASX_E_ADMISSION_LIMIT at the region's max_obligations,
 *   ASX_E_RESOURCE_EXHAUSTED if the obligation arena is full.
 * Ownership: caller owns the obligation; must commit or abort.
 * Thread-safety: not thread-safe; single-threaded mode only.
 * See: API_MISUSE_CATALOG.md § Obligation Lifecycle. */
ASX_API ASX_MUST_USE asx_status asx_obligation_reserve(asx_region_id region,
                                                       asx_obligation_id *out_id);

/* Commit a reserved obligation. Transitions: Reserved → Committed.
 *
 * Preconditions: id must be a valid obligation handle in RESERVED state.
 * A held obligation is resolved only from its holder's current scheduler
 * poll; the host, outside any poll, holds no authority over it. A raw ID
 * carries no authority to resolve another holder's obligation.
 * A channel or semaphore credit bound to an owned permit must be settled
 * through that permit's send/abort/release/forget operation, even by the
 * holder. A genuine permit may move between tasks without reassigning its
 * original holder's liability; its resource binding authenticates settlement.
 * Postconditions: obligation transitions to COMMITTED.
 * Returns ASX_OK on success, ASX_E_NOT_FOUND if id is invalid,
 *   ASX_E_OBLIGATION_ALREADY_RESOLVED if not RESERVED,
 *   ASX_E_PERMISSION_DENIED for another holder/region or an owned credit
 *   outside its holder's poll, or a bound permit credit. Refusal changes
 *   no ledger or trace state.
 * Thread-safety: not thread-safe; single-threaded mode only.
 * See: API_MISUSE_CATALOG.md § Obligation Lifecycle. */
ASX_API ASX_MUST_USE asx_status asx_obligation_commit(asx_obligation_id id);

/* Abort a reserved obligation. Transitions: Reserved → Aborted.
 *
 * Preconditions: id must be a valid obligation handle in RESERVED state;
 * caller authority is the same as asx_obligation_commit.
 * Postconditions: obligation transitions to ABORTED.
 * Returns ASX_OK on success, ASX_E_NOT_FOUND if id is invalid,
 *   ASX_E_OBLIGATION_ALREADY_RESOLVED if not RESERVED,
 *   ASX_E_PERMISSION_DENIED for another holder or execution context.
 * Thread-safety: not thread-safe; single-threaded mode only.
 * See: API_MISUSE_CATALOG.md § Obligation Lifecycle. */
ASX_API ASX_MUST_USE asx_status asx_obligation_abort(asx_obligation_id id);

/* Atomically transfer a checked, held Reserved obligation to another live
 * task, as Rust ObligationToken::try_transfer. Only its current holder's
 * poll may transfer it. The destination must be uncancelled in an Open,
 * unpoisoned region. Same-region transfer reuses the existing quota credit;
 * cross-region transfer checks the destination's max_obligations first.
 * Preserves the obligation ID/generation/kind and loses the old holder's
 * resolution authority immediately; every refusal leaves ownership intact.
 * Returns ASX_OK, lookup errors, ASX_E_PERMISSION_DENIED, _INVALID_STATE
 * for an unchecked source or completed destination, _INVALID_ARGUMENT
 * for the same holder, _CANCELLED, _REGION_CLOSED, _REGION_POISONED, or
 * _ADMISSION_LIMIT for a full destination region.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_obligation_handoff(asx_obligation_id id,
                                                       asx_task_id destination);

/* Abort a reserved obligation, recording why (Rust ObligationToken::abort
 * with ObligationAbortReason): ASX_OBLIGATION_ABORT_EXPLICIT (what
 * asx_obligation_abort records), _CANCEL or _ERROR.
 * Returns the errors of asx_obligation_abort, or ASX_E_INVALID_ARGUMENT for
 * any other reason (NONE is the runtime's own).
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status
asx_obligation_abort_with_reason(asx_obligation_id id, asx_obligation_abort_reason reason);

/* Give up a reserved obligation unresolved, as dropping a Rust
 * ObligationToken does: it is leaked now, under the leak policy a leak at
 * its holder's completion would get (LEAKED; RECOVER aborts it with
 * ASX_OBLIGATION_ABORT_ERROR; PANIC also routes the leak through
 * the region's containment policy, surfaced by the scheduler).
 *
 * Preconditions: id must be a valid obligation handle in RESERVED state;
 * caller authority is the same as asx_obligation_commit.
 * Returns ASX_OK, ASX_E_NOT_FOUND / ASX_E_STALE_HANDLE for an invalid
 *   handle, ASX_E_INVALID_TRANSITION if it is not RESERVED.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_obligation_drop(asx_obligation_id id);

/* Query the current state of an obligation.
 *
 * Preconditions: out_state must not be NULL; id must be a valid handle.
 * Postconditions: on success, *out_state holds the obligation state.
 * Returns ASX_OK on success, ASX_E_INVALID_ARGUMENT if out_state is NULL,
 *   ASX_E_NOT_FOUND if id is invalid.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_obligation_get_state(asx_obligation_id id,
                                                         asx_obligation_state *out_state);

/* -------------------------------------------------------------------
 * Scheduler
 *
 * The scheduler drives every task in the region *subtree* (the region
 * and all of its descendants). Within a round it polls the cancel lane
 * first (tasks with a cancel request, by cleanup priority), then the other
 * tasks by budget priority, higher first; within one priority in ascending
 * arena-index order. After 16 cancel-lane polls in a row it polls one
 * ready task, as Rust's three-lane scheduler does (cancel_streak_limit).
 * Scheduling is wake-driven:
 *
 *   - a task that returns ASX_E_PENDING stays runnable and is re-polled
 *     next round (cooperative yield), UNLESS it called asx_task_park()
 *     during that poll — then it is not polled again until something
 *     calls asx_task_wake() on it (a timer, a join target completing, a
 *     waker/IO readiness signal, a cancel request, or user code);
 *   - when every live task in scope is parked, the scheduler goes idle:
 *     it fires due task timers; with the virtual clock (deterministic
 *     builds without a real clock hook) it jumps time straight to the
 *     earliest armed timer; with a real clock it blocks in the reactor
 *     wait hook until the timer deadline or I/O readiness;
 *   - if nothing can ever wake the parked tasks, it returns
 *     ASX_E_WOULD_BLOCK instead of spinning.
 *
 * Idle waiting never consumes poll budget; only actual polls do.
 * ------------------------------------------------------------------- */

/* Run the scheduler loop until all tasks in the region subtree complete,
 * the budget is exhausted, or every live task is parked with no wake
 * source.
 *
 * Preconditions: region must be a valid handle; budget must not be NULL
 *   and must have remaining polls > 0.
 * Postconditions: tasks are polled cancel lane first (by cleanup
 *   priority), then the tasks a due wake timer woke at the start of the
 *   round (earliest deadline first, then in the order the timers were
 *   armed), then by budget priority, higher first, in arena-index order
 *   within a priority; after 16 cancel-lane polls in a row one task of
 *   another lane goes next (Rust's cancel_streak_limit); event log is
 *   populated; budget is decremented once per poll.
 * Returns ASX_OK when all tasks complete (quiescent); the regions stay
 *   open, as after Rust's run_until_idle: asx_region_close or
 *   asx_region_drain closes them,
 *   ASX_E_POLL_BUDGET_EXHAUSTED if polls ran out before completion,
 *   ASX_E_TIMED_OUT if the budget's deadline passed before completion
 *     (the deadline also bounds time spent blocked waiting for I/O,
 *     timers or cross-thread wakes),
 *   ASX_E_WOULD_BLOCK if all live tasks are parked and no timer, waker,
 *   or I/O registration can wake them,
 *   ASX_E_NOT_FOUND if region is invalid,
 *   ASX_E_STALE_HANDLE if generation mismatch,
 *   ASX_E_INVALID_ARGUMENT if budget is NULL.
 * Thread-safety: not thread-safe; single-threaded mode only.
 * See: API_MISUSE_CATALOG.md § Scheduler. */
ASX_API ASX_MUST_USE asx_status asx_scheduler_run(asx_region_id region, asx_budget *budget);

/* Run the region subtree until no task is runnable, without moving the
 * clock: timers already due fire, later ones wait. This is the lab
 * runtime's run_until_idle; asx_scheduler_run is run_with_auto_advance.
 * A caller drives virtual time itself (asx_runtime_virtual_advance) between
 * calls, as a deterministic test or replay driver does.
 *
 * Returns ASX_OK when the subtree is quiescent, ASX_E_PENDING when it is
 * idle but a timer or external wake source remains, ASX_E_WOULD_BLOCK when
 * nothing can ever wake the parked tasks, and otherwise the errors of
 * asx_scheduler_run.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_scheduler_run_until_idle(asx_region_id region,
                                                             asx_budget *budget);

/* Dispatch as Rust asupersync's LabRuntime does with one worker, seeded
 * with `seed`, instead of sweeping every runnable task each round: each
 * step draws one value from a seeded xorshift64 and polls one task, chosen
 * by lane (cancel before ready), priority, and wake order, with ties
 * broken by the drawn value. The two run functions above then step as
 * Rust's run_until_idle and run_with_auto_advance do, every live task
 * counts (the region argument only has to be valid), and the budget counts
 * steps. Same scenario and seed, same dispatch order as the Rust lab
 * (bd-9kll.4.2). It stays on until asx_runtime_reset or asx_runtime_init.
 *
 * Preconditions: no task is alive and no spawn admission is pending.
 * Returns ASX_OK, or ASX_E_INVALID_STATE when either precondition fails.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_scheduler_use_lab_dispatch(uint64_t seed);

/* Lanes a lab dispatch comes from, numbered as Rust's forced-schedule
 * artifact tags them (forced_schedule_lane_tag, lab/runtime.rs:1547). The
 * lab never feeds a timed lane at the pinned rev. */
#define ASX_DISPATCH_LANE_CANCEL 0u
#define ASX_DISPATCH_LANE_READY 2u

/* One lab dispatch, as Rust's forced-schedule recorder writes it
 * (ForcedDispatch, lab/runtime.rs:131-137, 4627-4644): the task picked,
 * its lane, the lab step (counted from 1 over every run since
 * asx_scheduler_use_lab_dispatch) and the clock at the pick. */
typedef struct {
    asx_task_id task;
    uint64_t step;
    asx_time at;
    uint8_t lane;
} asx_dispatch_record;

/* Record each later lab dispatch into buf[0 .. capacity), in order; NULL
 * or a zero capacity stops recording. asx_scheduler_use_lab_dispatch and
 * asx_runtime_reset stop it too.
 *
 * asx_scheduler_dispatches_recorded() returns how many dispatches happened
 * since recording started, which exceeds the capacity when buf was too
 * small (only the first `capacity` are stored).
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API void asx_scheduler_record_dispatches(asx_dispatch_record *buf, uint32_t capacity);
ASX_API uint32_t asx_scheduler_dispatches_recorded(void);

/* Spawn refusals under lab dispatch. Rust's cx.spawn queues a child even
 * when its region is closing or closed, and the next step's admission
 * refuses it (in FIFO order with the other admissions); only then does a
 * join of it resolve and wake the joiner. asx_task_spawn refuses such a
 * child at once (ASX_E_REGION_CLOSED); called from a poll under lab
 * dispatch it also queues the refusal for the next step, and
 * asx_scheduler_last_spawn_refusal() returns its ticket right after the
 * call (0 when the last spawn queued none).
 *
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API uint32_t asx_scheduler_last_spawn_refusal(void);

/* Wait, from self's poll, for the refusal with this ticket (see
 * asx_scheduler_last_spawn_refusal). Returns ASX_OK once it was delivered,
 * and for ticket 0; otherwise parks self until then (woken at the priority
 * of this poll's waker) and returns ASX_E_PENDING, for the poll to return.
 * ASX_E_INVALID_STATE outside self's poll, or a lookup error.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_task_await_refusal(asx_task_id self, uint32_t ticket);

/* 1 once the refusal with this ticket was delivered (and for ticket 0),
 * else 0. A non-blocking join of the refused child sees the refusal only
 * then: before it, Rust's TaskHandle::try_join reports the child not
 * ready (Ok(None)), as the admission is still pending.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API int asx_task_refusal_delivered(uint32_t ticket);

/* Under lab dispatch a spawn made from a poll returns its task at once and
 * is admitted at the next step (Rust's spawn mailbox), which can still
 * refuse it: ASX_E_REGION_CLOSED when the region no longer accepts work,
 * ASX_E_ADMISSION_LIMIT at the region's max_tasks counted then. A refused
 * task never runs and completes Cancelled: ParentCancelled, or User with
 * the "[ASUP-E006] region admission limit reached" message. Returns that
 * status for a refused task, ASX_E_PENDING while its admission is pending,
 * ASX_OK otherwise, or a lookup error.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API asx_status asx_task_admission_status(asx_task_id id);

/* -------------------------------------------------------------------
 * Wake-driven waiting (park / wake / timers / join)
 * ------------------------------------------------------------------- */

/* Park the calling task: after the current poll returns ASX_E_PENDING it
 * is not polled again until woken. Must be called from inside the task's
 * own poll function, after arranging a wake source (timer, join, waker).
 * A wake that arrives before the poll returns cancels the park.
 *
 * Returns ASX_OK on success, ASX_E_NOT_FOUND / ASX_E_STALE_HANDLE for
 *   invalid handles, ASX_E_INVALID_STATE if `self` is not currently being
 *   polled by the scheduler (the call is then a harmless no-op).
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_task_park(asx_task_id self);

/* The task whose poll function the scheduler is currently running, or
 * ASX_INVALID_ID outside a poll. Lets I/O and sync primitives park the
 * caller without threading its handle through every call.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API asx_task_id asx_task_current(void);

/* Make a parked task runnable again. Waking a task that is mid-poll makes
 * its pending park request void; waking a runnable task is a no-op.
 *
 * Returns ASX_OK on success (including for completed tasks),
 *   ASX_E_NOT_FOUND / ASX_E_STALE_HANDLE for invalid handles.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_task_wake(asx_task_id id);

/* Ensure the task is woken no later than `deadline` (nanoseconds on the
 * runtime clock). Each task has one timer that keeps the earliest armed
 * deadline; it disarms when it fires or the task completes. A wake that
 * turns out to be early is harmless: poll functions re-check their own
 * deadline and re-arm.
 *
 * Returns ASX_OK on success, ASX_E_NOT_FOUND / ASX_E_STALE_HANDLE for
 *   invalid handles, ASX_E_INVALID_STATE for completed tasks.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_task_arm_timer(asx_task_id self, asx_time deadline);

/* Wait until the runtime clock reaches `deadline`: returns ASX_OK if it
 * already has; otherwise arms the task timer, parks `self`, and returns
 * ASX_E_PENDING (propagate that from the poll function).
 *
 * Outside a scheduler poll (e.g. invalid `self`) nothing is armed or
 * parked and the call simply reports ASX_OK / ASX_E_PENDING.
 * Returns ASX_E_HOOK_MISSING-class errors only if the clock fails.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_task_wait_until(asx_task_id self, asx_time deadline);

/* End a sleep that did not complete at its deadline (cancelled, dropped).
 * A sleep's timer is traced by the sleep itself, as Rust's Sleep does
 * (sleep.rs:660-690): the scheduler firing a due timer only wakes the
 * task; the sleep then records how it ended. This records
 * ASX_TRACE_TIMER_CANCEL if a traced timer is registered, even one that
 * already woke the task, and disarms the task's wake; a no-op when
 * nothing is registered.
 * Returns ASX_OK, or ASX_E_NOT_FOUND / ASX_E_STALE_HANDLE for a bad handle.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_task_cancel_timer(asx_task_id self);

/* End a sleep that completed at its deadline: records
 * ASX_TRACE_TIMER_FIRE if a traced timer is registered (a sleep ready at
 * its first poll registered none) and disarms the wake, as Rust's
 * Sleep::complete_ready_registration (sleep.rs:677); a no-op when nothing
 * is registered.
 * Returns ASX_OK, or ASX_E_NOT_FOUND / ASX_E_STALE_HANDLE for a bad handle.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_task_complete_timer(asx_task_id self);

/* Wake `watcher` when `target` completes, without joining it (a monitor:
 * supervisors, task groups). A task has at most one watcher; a new call
 * replaces the previous one. If `target` has already completed, the
 * watcher is woken immediately. The watcher must still park itself
 * (asx_task_park) to wait.
 *
 * Returns ASX_OK, ASX_E_INVALID_ARGUMENT if target == watcher, or a lookup
 *   error (ASX_E_NOT_FOUND / ASX_E_STALE_HANDLE) for either handle.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_task_watch(asx_task_id target, asx_task_id watcher);

/* Await another task from inside a poll function.
 *
 * If `target` has completed, writes its outcome to *out_outcome (if
 * non-NULL), releases the target's slot (consuming join, like awaiting a
 * Rust JoinHandle), and returns ASX_OK. Otherwise registers `self` as a
 * join waiter, parks it, and returns ASX_E_PENDING; the scheduler wakes
 * `self` when `target` completes.
 *
 * Returns ASX_E_INVALID_ARGUMENT if self == target,
 *   ASX_E_NOT_FOUND / ASX_E_STALE_HANDLE if either handle is invalid
 *   (e.g. the target was already joined or detached).
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_task_join_poll(asx_task_id self, asx_task_id target,
                                                   asx_outcome *out_outcome);

/* Panic the calling task (Rust: a panic in the task body, caught at the
 * poll boundary). Call from the task's own poll function; when that poll
 * returns, whatever it returns, the task completes with outcome PANICKED
 * and `message` (borrowed: it must outlive the task's record; NULL means
 * "unknown panic"). A panic dominates a pending cancel and is not a
 * containment fault.
 *
 * Returns ASX_OK, a lookup error for a bad handle, or ASX_E_INVALID_STATE
 * if `self` is not being polled.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_task_panic(asx_task_id self, const char *message);

/* Read a panicked task's message (while its slot is held). Returns ASX_OK,
 * ASX_E_INVALID_ARGUMENT if out is NULL, a lookup error, or
 * ASX_E_NOT_FOUND if the task did not panic. */
ASX_API ASX_MUST_USE asx_status asx_task_get_panic_message(asx_task_id id, const char **out);

/* Report the error status a task's poll function returned when it
 * failed (ASX_OK if it completed successfully or was cancelled).
 *
 * Returns ASX_OK on success, ASX_E_INVALID_ARGUMENT if out is NULL,
 *   ASX_E_NOT_FOUND / ASX_E_STALE_HANDLE for invalid handles,
 *   ASX_E_TASK_NOT_COMPLETED if the task is still live.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_task_get_error(asx_task_id id, asx_status *out_error);

/* -------------------------------------------------------------------
 * Scheduler event sequencing (deterministic replay support)
 *
 * The scheduler emits a monotonically increasing sequence number for
 * each event (task poll, task completion, budget exhaustion). These
 * are deterministic for identical input and seed — suitable for
 * replay identity verification.
 *
 * Tie-break rule: within a round tasks are polled cancel lane first, then
 * by budget priority; arena index order breaks ties within a priority.
 * The order is stable and deterministic.
 * ------------------------------------------------------------------- */

typedef enum {
    ASX_SCHED_EVENT_POLL = 0,         /* task polled */
    ASX_SCHED_EVENT_COMPLETE = 1,     /* task completed (OK or error) */
    ASX_SCHED_EVENT_BUDGET = 2,       /* budget exhausted */
    ASX_SCHED_EVENT_QUIESCENT = 3,    /* all tasks complete */
    ASX_SCHED_EVENT_CANCEL_FORCED = 4 /* task force-completed: cleanup budget exhausted */
} asx_scheduler_event_kind;

typedef struct {
    asx_scheduler_event_kind kind;
    asx_task_id task_id; /* ASX_INVALID_ID for non-task events */
    uint32_t sequence;   /* monotonic per scheduler_run call */
    uint32_t round;      /* scheduler round (0-based) */
} asx_scheduler_event;

/* Read the total event count from the last scheduler_run call.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API uint32_t asx_scheduler_event_count(void);

/* Read event at index (0-based). Returns 1 on success, 0 on out-of-bounds.
 *
 * Preconditions: out must not be NULL; index < asx_scheduler_event_count().
 * Postconditions: on success (returns 1), *out holds the event.
 * Thread-safety: not thread-safe; single-threaded mode only.
 * See: API_MISUSE_CATALOG.md § Scheduler. */
ASX_API int asx_scheduler_event_get(uint32_t index, asx_scheduler_event *out);

/* Reset event log (called automatically by asx_scheduler_run). */
ASX_API void asx_scheduler_event_reset(void);

/* -------------------------------------------------------------------
 * Quiescence
 * ------------------------------------------------------------------- */

/* Check if a region has reached quiescence (all tasks completed,
 * all obligations resolved, cleanup stack drained, region is CLOSED).
 *
 * Preconditions: id must be a valid region handle.
 * Returns ASX_OK if quiescent, ASX_E_NOT_FOUND if id is invalid,
 *   ASX_E_QUIESCENCE_TASKS_LIVE if tasks remain,
 *   ASX_E_QUIESCENCE_NOT_REACHED if region is not closed.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_quiescence_check(asx_region_id id);

/* Boolean region-level quiescence helper.
 *
 * Returns nonzero iff the region satisfies the exact four-conjunct
 * quiescence contract exposed by asx_quiescence_check_detailed():
 *   1. all tasks complete,
 *   2. all child regions closed,
 *   3. all obligations resolved,
 *   4. cleanup stack fully drained,
 * and the region state is CLOSED.
 *
 * Returns 0 if id is invalid or any conjunct fails. */
ASX_API int asx_region_is_quiescent(asx_region_id id);

/* Drain a region: run scheduler then close through to CLOSED.
 * This is the high-level "shut down cleanly" operation.
 *
 * Drain closes every open region of the subtree and cancels the tasks not
 * cancelled yet with ParentCancelled. For Rust's close command with a
 * reason (close_region_command = cancel_request(reason), state.rs:4936),
 * call asx_region_cancel(id, &reason, NULL) first: the region's tasks take
 * that reason and its descendants' ParentCancelled, the region records it
 * (its close outcome defaults to Cancelled), and drain then cancels nothing
 * more, only runs the tasks out and closes.
 *
 * Preconditions: id must be a valid region handle; budget must not be NULL.
 * Postconditions: on success, region reaches CLOSED state; all tasks
 *   completed; finalizers (asx_region_defer_sync, _async) run as the
 *   region's cleanup tasks, one at a time in LIFO order; then any
 *   obligation still Reserved leaked under the leak policy.
 * Returns ASX_OK on success, ASX_E_NOT_FOUND if id is invalid,
 *   ASX_E_INVALID_ARGUMENT if budget is NULL,
 *   the scheduler's status when its run stops early (for example
 *   ASX_E_POLL_BUDGET_EXHAUSTED, ASX_E_TIMED_OUT, ASX_E_WOULD_BLOCK),
 *   ASX_E_QUIESCENCE_TASKS_LIVE if tasks are still live after the run,
 *   ASX_E_PENDING while the region is closing but still waiting for
 *   child regions to close, ASX_E_UNRESOLVED_OBLIGATIONS when the PANIC
 *   leak policy fails the close's leak audit (the region stays
 *   Finalizing; a later drain closes it), ASX_E_INVALID_STATE for a call
 *   from a task poll (a finalizer is one) on a region not yet closed.
 * Thread-safety: not thread-safe; single-threaded mode only.
 * See: API_MISUSE_CATALOG.md § Region Lifecycle. */
ASX_API ASX_MUST_USE asx_status asx_region_drain(asx_region_id id, asx_budget *budget);

/* Finish a region body, following Scope::region_with_state's outcome branch
 * (cx/scope.rs:877-920 at the pinned Rust revision). Ok begins closing
 * without cancelling live children. Cancelled requests the supplied reason;
 * Err and Panicked request FailFast attributed to this region. Descendants
 * receive ParentCancelled through the ordinary region cancellation path.
 * The body outcome is not added to the child-derived close outcome ledger.
 *
 * This only requests close; use asx_region_wait_closed to drive completion.
 * A closing or closed region accepts an Ok request without another cancel.
 * reason must be non-NULL only for Cancelled, with a valid cancel kind.
 * Returns ASX_E_INVALID_ARGUMENT for invalid body/reason arguments, a lookup
 * error for an invalid handle, or ASX_E_REGION_POISONED for a poisoned region.
 * Thread-safety: scheduler-thread-only; single-threaded mode. */
ASX_API ASX_MUST_USE asx_status asx_region_close_with_outcome(asx_region_id id,
                                                              const asx_outcome *body,
                                                              const asx_cancel_reason *reason);

/* Drive a requested close without adding cancellation. Existing tasks and
 * child regions keep their own outcomes and cancellation state. Finalizers
 * and their cleanup work finish before the leak audit and Closed transition.
 * The call is resumable with a refreshed execution budget. An Open child
 * must finish its own body or be explicitly closed/cancelled by its owner.
 * Returns ASX_OK when Closed, ASX_E_PENDING while child regions remain,
 * ASX_E_INVALID_STATE for an Open region or a call from a task poll, and
 * scheduler/leak-audit statuses as asx_region_drain does. NULL budget and
 * poisoned regions are rejected before any work. A handle that becomes
 * stale during the drive belonged to a region that completed and was reused.
 * Thread-safety: not thread-safe; host driver only, outside task polls. */
ASX_API ASX_MUST_USE asx_status asx_region_wait_closed(asx_region_id id, asx_budget *budget);

/* A synchronous region finalizer: called once with its user_data. */
typedef void (*asx_region_finalizer_fn)(void *user_data);

/* Register a synchronous finalizer for a region, as Rust's
 * Scope::defer_sync does (RuntimeState::register_sync_finalizer,
 * runtime/state.rs:9046). It runs once when the region finalizes, after
 * its tasks and child regions are done: in the one poll of a masked
 * cleanup task the runtime spawns for it, as Rust's drain promotes a sync
 * finalizer (`async move { f() }`, state.rs:8612), one finalizer at a time
 * in LIFO order, before the close's leak audit. The callback is a task
 * poll: it may spawn cleanup work into the region, the close then waits
 * for it, but a drain or a wait from it is refused. Registration
 * is accepted only while the region is Open (Rust refuses a closing or
 * closed region). It is the one registration of a sync finalizer: the
 * callback runs once and user_data, borrowed, must stay valid until it
 * does; an entry cannot be taken back (Rust has no such operation).
 *
 * Only code that holds the region can register: the host (no task is
 * polling), or a task of that region. Rust's Scope::defer_sync takes the
 * region's own Scope and the runtime state, so no other region's task
 * reaches it. A task of another region is refused with
 * ASX_E_PERMISSION_DENIED and the stack is left as it was.
 * Returns ASX_OK, ASX_E_INVALID_ARGUMENT if fn is NULL, a lookup error for
 * a bad handle, ASX_E_PERMISSION_DENIED as above, ASX_E_REGION_CLOSED once
 * closing or closed, ASX_E_REGION_POISONED if poisoned, or
 * ASX_E_RESOURCE_EXHAUSTED when the finalizer stack (capacity
 * ASX_CLEANUP_STACK_CAPACITY) is full.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_region_defer_sync(asx_region_id region,
                                                      asx_region_finalizer_fn fn, void *user_data);

/* Register an async finalizer for a region, as Rust's Scope::defer_async
 * does (RuntimeState::register_async_finalizer, runtime/state.rs:9101).
 * `poll_fn` is a task poll function: when the region finalizes, after its
 * tasks and child regions are done and the finalizers registered later have
 * retired, the runtime spawns it as the region's cleanup task and polls it
 * (ASX_OK completes it, ASX_E_PENDING yields or parks it, as for any task)
 * until it completes. Exactly one finalizer of a region runs at a time, in
 * LIFO order, and the region closes only once all of them have.
 *
 * The task runs masked, so the region's cancellation never interrupts it,
 * with the budget (asx_runtime_config.finalizer_poll_budget, priority 128
 * and a deadline finalizer_time_budget_ns after it is spawned) and under
 * the escalation the runtime config names. In the lab, it is spawned in the
 * step that finds the region FINALIZING, after that step's timers and
 * before its pick (Rust's schedule_async_finalizers, lab/runtime.rs:4513).
 * A finalizer that runs out of budget keeps running (the budget is advisory,
 * as in Rust) unless the escalation is ASX_FINALIZER_BOUNDED_PANIC, an
 * opt-in with no Rust counterpart: the task then completes PANICKED.
 * Registration is accepted only while the region is Open and only from the
 * host or a task of that region, as for asx_region_defer_sync, whose
 * entries share the stack and the order.
 * Returns ASX_OK, ASX_E_INVALID_ARGUMENT if poll_fn is NULL, a lookup
 * error for a bad handle, ASX_E_PERMISSION_DENIED for a task of another
 * region, ASX_E_REGION_CLOSED once closing or closed, ASX_E_REGION_POISONED
 * if poisoned, or ASX_E_RESOURCE_EXHAUSTED when the finalizer stack
 * (capacity ASX_CLEANUP_STACK_CAPACITY) is full.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_region_defer_async(asx_region_id region,
                                                       asx_task_poll_fn poll_fn, void *user_data);

/* Cancel a region and its subtree with an explicit shutdown ceiling
 * (Rust CancelWithBudget / RegionRecord::shutdown_budget).
 * Tightens the region's shutdown ceiling (monotonic meet) and propagates it
 * down the subtree to cancelled tasks and region finalizers
 * (BudgetedFinalizer semantics: deadline checked before poll quota, both
 * before and after each finalizer poll).
 * Returns ASX_OK, ASX_E_INVALID_ARGUMENT if reason or shutdown_budget is NULL,
 * or a region lookup / cancel refusal status. */
ASX_API ASX_MUST_USE asx_status asx_region_cancel_with_budget(asx_region_id region,
                                                              const asx_cancel_reason *reason,
                                                              const asx_budget *shutdown_budget);

/* Explicit finalization disposition for bounded shutdown, task-slot denial,
 * poisoned regions, and unresolved obligations. */
typedef enum {
    ASX_FINALIZE_NONE = 0,
    ASX_FINALIZE_COMPLETE = 1,
    ASX_FINALIZE_PENDING = 2,
    ASX_FINALIZE_CEILING_EXHAUSTED = 3,
    ASX_FINALIZE_SLOT_DENIED = 4,
    ASX_FINALIZE_POISONED = 5,
    ASX_FINALIZE_UNRESOLVED_OBLIGATIONS = 6
} asx_finalization_disposition;

/* Structured, observable finalization outcome for a region (also captured
 * after asx_parallel_run returns via asx_parallel_get_shutdown_report). */
typedef struct {
    asx_region_state region_state;
    asx_finalization_disposition disposition;
    asx_status last_status;
    int poisoned;
    int has_shutdown_ceiling;
    uint32_t finalizers_completed;
    uint32_t finalizers_exhausted;
    uint32_t finalizers_denied_slot;
    uint32_t finalizers_pending;
    uint32_t polls_charged;
    uint32_t unresolved_obligations;
    int has_close_outcome;
    asx_outcome close_outcome;
} asx_finalization_report;

/* Read the current finalization/shutdown report for `region`.
 * Safe in every region state, including FINALIZING, CLOSED, and poisoned.
 * Returns ASX_OK, ASX_E_INVALID_ARGUMENT if out is NULL, or a lookup error. */
ASX_API ASX_MUST_USE asx_status asx_region_get_finalization_report(asx_region_id region,
                                                                   asx_finalization_report *out);

/* Read a region's close outcome, as Rust's
 * RuntimeState::region_close_outcome does (runtime/state.rs:3743): the
 * outcomes of the tasks that completed in it, joined (asx_outcome_join:
 * the most severe wins, with its cancel reason or panic message). A Closed
 * region with no task outcome recorded reports Cancelled, carrying the
 * region's own cancel reason, if it was cancelled, else Ok (RegionRecord::
 * complete_close's default, record/region.rs:1810-1823): a cancelled region
 * whose tasks all completed Ok reports Ok, as in Rust.
 * Returns ASX_OK, ASX_E_INVALID_ARGUMENT if out is NULL, a lookup error for
 * a bad handle, or ASX_E_NOT_FOUND while the region is not Closed and none
 * of its tasks has completed.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_region_get_close_outcome(asx_region_id region,
                                                             asx_outcome *out);

/* -------------------------------------------------------------------
 * Drain progress and quiescence evidence (bd-1eqo.5.2)
 *
 * Provides structured observability into drain/close sequences.
 * asx_drain_progress is a point-in-time snapshot; asx_quiescence_report
 * decomposes the quiescence check into its four conjuncts (Q1-Q4).
 * ------------------------------------------------------------------- */

/* Drain progress snapshot: live counters during region drain. */
typedef struct {
    asx_region_state region_state; /* current region state */
    uint32_t tasks_total;          /* total tasks spawned in region */
    uint32_t tasks_live;           /* non-completed tasks */
    uint32_t tasks_cancelled;      /* tasks in cancel phase >= REQUESTED */
    uint32_t tasks_completed;      /* tasks in COMPLETED state */
    uint32_t obligations_total;    /* total obligations in region */
    uint32_t obligations_reserved; /* still-reserved (unresolved) */
    uint32_t obligations_resolved; /* committed + aborted */
    int cleanup_drained;           /* 1 if cleanup stack is empty */
    int poisoned;                  /* 1 if region is poisoned */
} asx_drain_progress;

/* Quiescence conjunct evidence: each field is 1 if the condition holds. */
typedef struct {
    int q1_tasks_complete;         /* Q1: all tasks reached COMPLETED */
    int q2_children_closed;        /* Q2: all child regions closed */
    int q3_obligations_resolved;   /* Q3: no obligations in RESERVED state */
    int q4_cleanup_drained;        /* Q4: cleanup stack fully drained */
    int quiescent;                 /* 1 iff all Q1-Q4 hold and region is CLOSED */
    asx_region_state region_state; /* current region state */
    asx_drain_progress progress;   /* full progress snapshot */
} asx_quiescence_report;

/* Query the drain progress of a region.
 *
 * Preconditions: out must not be NULL; id must be a valid region handle.
 * Postconditions: on success, *out holds a point-in-time progress snapshot.
 * Returns ASX_OK on success, ASX_E_INVALID_ARGUMENT if out is NULL,
 *   ASX_E_NOT_FOUND if id is invalid.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_region_drain_progress(asx_region_id id,
                                                          asx_drain_progress *out);

/* Detailed quiescence check with decomposed Q1-Q4 evidence.
 *
 * Unlike asx_quiescence_check() which returns a single status code,
 * this function populates a report showing which conjuncts hold and
 * which are blocking quiescence. Always returns ASX_OK (the report
 * itself carries the quiescence verdict).
 *
 * Preconditions: out must not be NULL; id must be a valid region handle.
 * Postconditions: *out contains the decomposed quiescence evidence.
 * Returns ASX_OK on success, ASX_E_INVALID_ARGUMENT if out is NULL,
 *   ASX_E_NOT_FOUND if id is invalid.
 * Thread-safety: not thread-safe; single-threaded mode only. */
ASX_API ASX_MUST_USE asx_status asx_quiescence_check_detailed(asx_region_id id,
                                                              asx_quiescence_report *out);

/* Reset a runtime's state (test support only).
 * Clears the kernel `rt` names (a zeroed object is the static kernel, tag 0):
 * arenas, scheduler, timers, trace; with no other runtime live, also the
 * process-wide channel/adapter/diagnostic state and the hooks. The object is
 * not initialized any more. NULL, or a tag no runtime holds, does nothing.
 * Not for production use. */
ASX_API void asx_runtime_reset(asx_runtime *rt);

/* The region a task belongs to. Returns ASX_OK, ASX_E_INVALID_ARGUMENT if
 * out is NULL, or a lookup error for a bad handle. */
ASX_API ASX_MUST_USE asx_status asx_task_get_region(asx_task_id id, asx_region_id *out);

/* A task's cancel epoch (Rust CancelWitness::epoch, record/task.rs:805-809):
 * 0 until a cancel is first requested, then 1; a repeated or strengthening
 * request leaves it. Returns ASX_OK, ASX_E_INVALID_ARGUMENT if out is NULL,
 * or a lookup error for a bad handle. */
ASX_API ASX_MUST_USE asx_status asx_task_get_cancel_epoch(asx_task_id id, uint32_t *out);

/* -------------------------------------------------------------------
 * Reset hooks of the optional subsystems (bd-dkfs)
 *
 * The kernel's reset (asx_runtime_reset, asx_runtime_init) clears its own
 * tables and then runs, in slot order, the reset of each subsystem that
 * has registered one. A subsystem registers the first time it can hold
 * state (a socket, an entry, a process, a subscription, a backend choice),
 * so the kernel names none of them: an application that never uses the
 * network, the file system, child processes or signals does not link them,
 * and a subsystem never used has no state a reset would clear.
 *
 * Slot order is reset order: the protocols that sit on a TCP stream (QUIC,
 * WebSocket, TLS) go before the network they close their streams on. The
 * symbol registry has no slot: it is the application's namespace, its
 * names are the caller's strings, and it lives as long as the process
 * (asx_symbol_registry_reset clears it on request, and only then).
 * ------------------------------------------------------------------- */

typedef enum {
    ASX_RESET_SLOT_QUIC = 0,
    ASX_RESET_SLOT_WS = 1,
    ASX_RESET_SLOT_TLS = 2,
    ASX_RESET_SLOT_NET = 3,
    ASX_RESET_SLOT_PIPE = 4,
    ASX_RESET_SLOT_FS = 5,
    ASX_RESET_SLOT_PROCESS = 6,
    ASX_RESET_SLOT_SIGNAL = 7,
    ASX_RESET_SLOT_EPOCH = 8,
    ASX_RESET_SLOT_AFFINITY = 9,
    ASX_RESET_SLOT_DEADLINE_MONITOR = 10,
    ASX_RESET_SLOT_COUNT = 11
} asx_reset_slot;

/* Runtime-internal: `hook` becomes the reset of `slot`. Idempotent; a slot
 * out of range or a NULL hook is ignored. The registration survives
 * asx_runtime_reset. */
void asx_runtime_reset_hook_register_internal(asx_reset_slot slot, void (*hook)(void));

/* Runtime-internal, test support: 1 when `slot` has a registered hook. */
int asx_runtime_reset_hook_registered_internal(asx_reset_slot slot);

/* Runtime-internal, test support: unregister every hook (state is left as
 * it is), so a test can see which entry points register one again. */
void asx_runtime_reset_hooks_forget_internal(void);

/* Runtime-internal: run the registered hooks in slot order. */
void asx_runtime_reset_hooks_run_internal(void);

/* -------------------------------------------------------------------
 * Second runtimes (K18, bd-9kll.3.20)
 *
 * ASX_MAX_RUNTIMES runtimes may be live at once (default 1). A runtime
 * beyond the first brings its own storage block (asx_runtime_config.storage)
 * and is accepted only while every subsystem that is still process-wide has
 * nothing live (broadcasts, sessions, actors, supervisors, links,
 * monitors, lab dispatch, parallel lanes, the network, file-system,
 * process and signal adapters, the io driver and blocking pool), and asks
 * for the process-wide settings the first one has (hooks,
 * io backend, cancel chain limits). While two runtimes are live, those
 * subsystems refuse to acquire state. Either refusal returns
 * ASX_E_INVALID_STATE and names the subsystem.
 * ------------------------------------------------------------------- */

/* Why the last asx_runtime_init* refusal, or the last refused acquisition of
 * a still process-wide subsystem, was made: a static sentence naming the
 * subsystem ("handle-less subsystem channels is still process-wide ..."),
 * or an empty string when there was none. Valid until the next refusal. */
ASX_API const char *asx_runtime_last_refusal_reason(void);

/* Runtime-internal: called by a subsystem that is still process-wide at
 * each entry that creates or acquires state. Nonzero, with the reason
 * recorded for asx_runtime_last_refusal_reason, while two or more runtimes
 * are initialized; the caller returns ASX_E_INVALID_STATE. Zero with one
 * runtime (always, while ASX_MAX_RUNTIMES is 1). */
ASX_API int asx_runtime_shared_state_refused_internal(const char *subsystem);

/* ------------------------------------------------------------------ */
/* Capability budgets of regions (bd-9kll.3.27; asx/core/budget.h)     */
/* ------------------------------------------------------------------ */

/* A region carries a resource envelope (Rust RegionRecord::capability_
 * budget). A region opened without one has none (UNSPECIFIED); a child
 * opened with asx_region_open_child or asx_region_open_child_with_budget
 * inherits its parent's unchanged. It can only be tightened below a parent,
 * never loosened. */

/* Open a root region that carries `capability_budget` (NULL: none), as Rust's
 * create_root_region_with_capability_budget. Same contract and errors as
 * asx_region_open. */
ASX_API ASX_MUST_USE asx_status asx_region_open_with_capability_budget(
    const asx_runtime *rt, const asx_capability_budget *capability_budget, asx_region_id *out_id);

/* Open a child region whose envelope is meet(parent's, *capability_budget),
 * admitted against `requirements` (NULL: none), and whose cost budget is as
 * asx_region_open_child_with_budget's (budget may be NULL). Rust's
 * RegionTable::create_child_with_capability_budget (region_table.rs:292):
 * the envelope is planned before anything is taken, so a refusal returns
 * ASX_E_CAPABILITY_BUDGET_REFUSED with *refusal (if non-NULL) naming the
 * dimension and leaves the arena, the parent's children and every counter
 * exactly as they were; a parent that is not found, closed, poisoned or at
 * capacity is the same error as asx_region_open_child, after the planning. */
ASX_API ASX_MUST_USE asx_status asx_region_open_child_with_capability_budget(
    asx_region_id parent, const asx_budget *budget, const asx_capability_budget *capability_budget,
    const asx_capability_requirements *requirements, asx_region_id *out_child,
    asx_capability_refusal *refusal);

/* The envelope a region carries (Rust RegionRecord::capability_budget). */
ASX_API ASX_MUST_USE asx_status asx_region_capability_budget(asx_region_id region,
                                                             asx_capability_budget *out);

/* asx_region_open_child_poll for a child that carries an envelope: Rust's
 * Cx::open_child_region with a ChildRegionSpec's capability_budget and
 * requirements (child_region.rs:55, cx.rs:4491). `capability_budget` is the
 * request's envelope, as Rust sends it: the caller's own met with the spec's
 * (asx_cx_open_child_region does that for a Cx); NULL is none, as NULL
 * `requirements` requires nothing. The wait protocol is
 * asx_region_open_child_poll's. Under lab dispatch the open is planned when
 * the scheduler applies it, against the parent's envelope, so a refusal
 * arrives on the call after the one that parked: ASX_E_CAPABILITY_BUDGET_
 * REFUSED with *refusal (if non-NULL) naming the dimension, no region
 * minted and the opener's budget, wait state and every counter as after any
 * other refused open. Without lab dispatch it is applied at once. */
ASX_API ASX_MUST_USE asx_status asx_region_open_child_poll_with_capability_budget(
    asx_task_id self, asx_region_id parent, const asx_budget *budget,
    const asx_capability_budget *capability_budget, const asx_capability_requirements *requirements,
    asx_region_id *out_child, asx_capability_refusal *refusal);

#ifdef __cplusplus
}
#endif

#endif /* ASX_RUNTIME_H */
