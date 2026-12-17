/*
 * asx/cx/scope.h — structured concurrency scope and task handles
 *
 * A Scope is a lightweight capability token for spawning and joining
 * tasks within a region. It provides:
 *   - Scoped task spawning with automatic region association
 *   - Task handles for observing completion and outcomes
 *   - Join semantics with outcome aggregation
 *   - Scope exit guarantee: no orphan tasks
 *
 * Scope does NOT use dynamic allocation. Task handles are value types.
 *
 * Usage:
 *   asx_scope scope;
 *   asx_scope_init(&scope, region, cx, budget);
 *   asx_task_handle h;
 *   asx_scope_spawn(&scope, my_poll_fn, user_data, &h);
 *   asx_scope_run(&scope);  // drive all tasks to completion
 *   asx_outcome out;
 *   asx_task_handle_outcome(&h, &out);
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef ASX_CX_SCOPE_H
#define ASX_CX_SCOPE_H

#include <asx/asx_export.h>
#include <asx/asx_ids.h>
#include <asx/asx_status.h>
#include <asx/core/budget.h>
#include <asx/core/outcome.h>
#include <asx/cx/cx.h>
#include <asx/runtime/runtime.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Join error classification                                           */
/* ------------------------------------------------------------------ */

typedef enum {
    ASX_JOIN_OK = 0,                   /* task completed normally */
    ASX_JOIN_CANCELLED = 1,            /* task was cancelled */
    ASX_JOIN_PANICKED = 2,             /* task panicked (error outcome) */
    ASX_JOIN_POLLED_AFTER_COMPLETE = 3 /* handle polled after terminal */
} asx_join_error;

/* Return string for join error. Never returns NULL. */
ASX_API const char *asx_join_error_str(asx_join_error err);

/* ------------------------------------------------------------------ */
/* Task handle                                                         */
/*                                                                     */
/* A task handle is a value type that holds a reference to a spawned   */
/* task. It allows checking completion status and retrieving outcomes. */
/* ------------------------------------------------------------------ */

typedef struct {
    asx_task_id task_id;     /* handle to the spawned task */
    asx_region_id region_id; /* owning region */
    int joined;              /* 1 if outcome already consumed */
} asx_task_handle;

/* Check if the task referenced by this handle has finished. */
ASX_API int asx_task_handle_is_finished(const asx_task_handle *h);

/* Get the task ID from a handle. */
ASX_API asx_task_id asx_task_handle_task_id(const asx_task_handle *h);

/* Try to retrieve the outcome of a completed task.
 * Returns ASX_OK and fills *out if the task is complete.
 * Returns ASX_E_PENDING if the task is still running.
 * Returns ASX_E_INVALID_ARGUMENT if h or out is NULL.
 * Marks the handle as joined on success. */
ASX_API ASX_MUST_USE asx_status asx_task_handle_try_join(asx_task_handle *h, asx_outcome *out);

/* Classify a join result into a join error category.
 * Returns ASX_JOIN_OK for successful outcomes. */
ASX_API asx_join_error asx_task_handle_join_error(const asx_outcome *outcome);

/* Request cancellation of the task referenced by this handle. */
ASX_API asx_status asx_task_handle_abort(asx_task_handle *h);

/* Request cancellation with explicit cancel kind. */
ASX_API asx_status asx_task_handle_abort_with_kind(asx_task_handle *h, asx_cancel_kind kind);

/* ------------------------------------------------------------------ */
/* Scope                                                               */
/*                                                                     */
/* A scope is a lightweight capability token that binds a region, a    */
/* capability context, and a budget together for structured task       */
/* spawning.                                                           */
/* ------------------------------------------------------------------ */

typedef struct {
    asx_region_id region_id;  /* owning region */
    asx_cx cx;                /* capability context for spawned tasks */
    asx_budget budget;        /* execution budget for this scope */
    uint32_t spawned;         /* count of tasks spawned in this scope */
    int finish_started;       /* body close requested; retries only wait */
    asx_outcome body_outcome; /* retained body severity, separate from child outcomes */
} asx_scope;

/* Initialize a scope.
 *
 * Preconditions: scope, cx must not be NULL; region must be valid.
 * The cx must have ASX_CAP_SPAWN.
 * Postconditions: scope is ready for spawning tasks.
 * Returns ASX_OK on success. */
ASX_API ASX_MUST_USE asx_status asx_scope_init(asx_scope *scope, asx_region_id region,
                                               const asx_cx *cx, asx_budget budget);

/* Spawn a task within this scope.
 *
 * Preconditions: scope must be initialized; poll_fn, out_handle must not be NULL.
 * Postconditions: task is spawned in the scope's region; *out_handle
 *   holds a handle for observing completion.
 * Returns ASX_OK on success,
 *   ASX_E_INVALID_STATE if the scope value is uninitialized or corrupted,
 *   ASX_E_PERMISSION_DENIED if cx lacks ASX_CAP_SPAWN,
 *   ASX_E_RESOURCE_EXHAUSTED if arena is full. */
ASX_API ASX_MUST_USE asx_status asx_scope_spawn(asx_scope *scope, asx_task_poll_fn poll_fn,
                                                void *user_data, asx_task_handle *out_handle);

/* Spawn a task and derive an explicit child Cx bound to the spawned task id.
 *
 * child_caps must be a subset of the scope's authority. Returns
 * ASX_E_INVALID_STATE if the scope value is uninitialized or corrupted. On success,
 * *out_cx is a real task-bound capability token for the spawned task. */
ASX_API ASX_MUST_USE asx_status asx_scope_spawn_with_cx(asx_scope *scope, asx_cap_flags child_caps,
                                                        asx_task_poll_fn poll_fn, void *user_data,
                                                        asx_task_handle *out_handle,
                                                        asx_cx *out_cx);

/* Spawn a task with captured state (region-arena allocated).
 *
 * Same as asx_scope_spawn but allocates state_size bytes from the
 * region's capture arena. The returned *out_state pointer is stable
 * for the task's lifetime and automatically passed as user_data.
 * Returns ASX_E_INVALID_STATE if the scope value is uninitialized or corrupted. */
ASX_API ASX_MUST_USE asx_status asx_scope_spawn_captured(asx_scope *scope, asx_task_poll_fn poll_fn,
                                                         uint32_t state_size,
                                                         asx_task_state_dtor_fn state_dtor,
                                                         asx_task_handle *out_handle,
                                                         void **out_state);

/* Run the scope's region to completion (or budget exhaustion).
 *
 * Drives the scheduler for the scope's region using the scope's budget.
 * Returns ASX_OK when all tasks reach terminal state,
 *   ASX_E_INVALID_STATE if the scope value is uninitialized or corrupted,
 *   ASX_E_POLL_BUDGET_EXHAUSTED if budget runs out before completion. */
ASX_API ASX_MUST_USE asx_status asx_scope_run(asx_scope *scope);

/* Drain the scope: cancel all tasks, run to quiescence, close region.
 *
 * This is the structured concurrency exit guarantee: after drain,
 * no tasks are alive in the region.
 * Returns ASX_OK on success or ASX_E_INVALID_STATE if the scope value is
 * uninitialized or corrupted. */
ASX_API ASX_MUST_USE asx_status asx_scope_drain(asx_scope *scope);

/* Finish a returned body and wait for its region to close using scope->budget.
 * Ok lets children finish normally; Err/Panicked request FailFast; Cancelled
 * requires its explicit reason. Finalizers and cleanup finish before close.
 * The first successful close request retains *body in scope->body_outcome.
 * Retries require the same body severity and never request cancellation again.
 * reason is required only for a Cancelled first call and must be NULL for
 * other severities. Once started, a Cancelled retry may omit its reason.
 * Body severity remains distinct from asx_region_get_close_outcome's child
 * ledger. Payload-returning Rust scope factories are not implemented here.
 *
 * Returns the request/wait status, including ASX_E_PENDING for Open children,
 * ASX_E_WOULD_BLOCK for parked work, and poll/deadline budget exhaustion.
 * Invalid arguments, uninitialized/unauthorized scopes, changed retry severity
 * and calls from task polls are rejected before requesting close.
 * Thread-safety: not thread-safe; host driver only. */
ASX_API ASX_MUST_USE asx_status asx_scope_finish(asx_scope *scope, const asx_outcome *body,
                                                 const asx_cancel_reason *reason);

/* Get the number of tasks spawned in this scope. */
ASX_API uint32_t asx_scope_spawned_count(const asx_scope *scope);

/* Get the region ID of this scope. */
ASX_API asx_region_id asx_scope_region(const asx_scope *scope);

/* ------------------------------------------------------------------ */
/* Caller-owned typed result slot (unambiguous single-owner lifetime)  */
/* ------------------------------------------------------------------ */

typedef enum {
    ASX_RESULT_SLOT_EMPTY = 0,    /* no value written yet */
    ASX_RESULT_SLOT_OCCUPIED = 1, /* live value owned by slot until take or drop */
    ASX_RESULT_SLOT_CONSUMED = 2, /* ownership transferred to caller via take */
    ASX_RESULT_SLOT_DROPPED = 3   /* value destroyed via drop_fn / reset */
} asx_result_slot_state;

typedef void (*asx_result_drop_fn)(void *storage);

typedef struct {
    void *storage;              /* caller-owned backing storage */
    uint32_t size;              /* byte capacity of storage */
    uint32_t written_size;      /* bytes written into storage (<= size) */
    asx_result_drop_fn drop_fn; /* optional destructor on drop/abandon */
    asx_result_slot_state state;
    uint32_t writes; /* 0 or 1; enforces single assignment */
} asx_scope_result_slot;

/* Bind caller-owned storage to a result slot (zero allocation). */
ASX_API ASX_MUST_USE asx_status asx_scope_result_slot_init(asx_scope_result_slot *slot,
                                                           void *storage, uint32_t size,
                                                           asx_result_drop_fn drop_fn);

/* Write a typed value into an EMPTY slot (single assignment).
 * Transitions EMPTY -> OCCUPIED. Rejects double write with ASX_E_INVALID_STATE
 * and oversize payloads with ASX_E_BUFFER_TOO_SMALL. */
ASX_API ASX_MUST_USE asx_status asx_scope_result_slot_write(asx_scope_result_slot *slot,
                                                            const void *src, uint32_t len);

/* Read-only borrow of the value while OCCUPIED. */
ASX_API ASX_MUST_USE asx_status asx_scope_result_slot_peek(const asx_scope_result_slot *slot,
                                                           const void **out_ptr, uint32_t *out_len);

/* Transfer ownership of an OCCUPIED value into caller buffer `dst`, marking
 * the slot CONSUMED (drop_fn will NOT be invoked on subsequent drop). */
ASX_API ASX_MUST_USE asx_status asx_scope_result_slot_take(asx_scope_result_slot *slot, void *dst,
                                                           uint32_t dst_size, uint32_t *out_len);

/* Destroy any OCCUPIED value via drop_fn (if set), zero storage, and mark
 * DROPPED. Idempotent on EMPTY, CONSUMED, or DROPPED slots. */
ASX_API void asx_scope_result_slot_drop(asx_scope_result_slot *slot);

/* ------------------------------------------------------------------ */
/* Child scope construction & separate body/cleanup outcomes           */
/* ------------------------------------------------------------------ */

typedef struct {
    asx_budget budget;
    int has_budget;
    asx_capability_budget capability_budget;
    int has_capability_budget;
    asx_capability_requirements requirements;
    int has_requirements;
    asx_cap_flags cap_mask; /* attenuation mask when has_cap_mask != 0 */
    int has_cap_mask;
    uint8_t unsupported_dimension_mask; /* extra unsupported dims rejected pre-alloc */
} asx_child_scope_options;

/* Initialize child scope options to inherit parent budget, caps, and envelope. */
ASX_API void asx_child_scope_options_init(asx_child_scope_options *opts);

/* Child scope body callback (runs AT MOST ONCE after child region opens).
 * May spawn tasks into `child_scope`, register finalizers, and write its typed
 * Ok result into `result_slot` (may be NULL). Must set `*out_body_outcome`
 * (defaults to ASX_OUTCOME_OK if return value is ASX_OK, or ASX_OUTCOME_ERR if
 * return value is non-OK and `*out_body_outcome` was left OK). */
typedef asx_status (*asx_scope_body_fn)(asx_scope *child_scope, asx_scope_result_slot *result_slot,
                                        void *user_data, asx_outcome *out_body_outcome);

typedef enum {
    ASX_CHILD_SCOPE_INIT = 0,
    ASX_CHILD_SCOPE_OPENED = 1,  /* child region open; body not yet invoked */
    ASX_CHILD_SCOPE_CLOSING = 2, /* body ran once; waiting for child close/finalizers */
    ASX_CHILD_SCOPE_CLOSED = 3   /* child region CLOSED; outcomes finalized */
} asx_child_scope_phase;

typedef struct {
    asx_child_scope_phase phase;
    asx_region_id parent_region;
    asx_region_id child_region;
    asx_scope child_scope;
    asx_scope_result_slot *result_slot;
    uint32_t body_runs; /* guaranteed <= 1 across all retries */
    int has_body_outcome;
    asx_outcome body_outcome; /* body's own outcome (separate from children/cleanup) */
    asx_status body_status;   /* status returned by body_fn */
    int has_child_close_outcome;
    asx_outcome child_close_outcome;      /* child tasks + finalizer close outcome */
    asx_finalization_report finalization; /* observable finalizer/obligation report */
    asx_capability_refusal refusal;       /* populated on admission refusal */
    asx_status close_status;              /* status of most recent close/wait step */
} asx_child_scope;

/* Open a child region and construct a child scope narrowed from `parent`.
 * Pre-allocation validation rejects unsupported dimensions, invalid authority,
 * or missing/exhausted capability envelopes BEFORE allocating a region slot,
 * leaving parent's child count and region arena unchanged on refusal.
 * Fixed-memory arena overflow rejects atomically with ASX_E_RESOURCE_EXHAUSTED. */
ASX_API ASX_MUST_USE asx_status asx_scope_open_child(const asx_scope *parent,
                                                     const asx_child_scope_options *opts,
                                                     asx_scope_result_slot *result_slot,
                                                     asx_child_scope *out_child);

/* Run the child scope body once (on OPENED) and drive region close/finalizers
 * to completion (on OPENED and CLOSING retries).
 * - Retrying after ASX_E_POLL_BUDGET_EXHAUSTED / ASX_E_WOULD_BLOCK /
 *   ASX_E_RESOURCE_EXHAUSTED / ASX_E_PENDING NEVER invokes `body_fn` a second
 *   time (`child->body_runs` stays 1).
 * - Non-OK body outcomes drop any partial value written into `result_slot`.
 * - On CLOSED, `child->body_outcome` and `child->child_close_outcome` remain
 *   distinct; an OK body's typed result remains accessible via
 *   `asx_child_scope_take_result` while cleanup failures surface in
 *   `child->child_close_outcome` and `child->finalization`. */
ASX_API ASX_MUST_USE asx_status asx_child_scope_run(asx_child_scope *child,
                                                    asx_scope_body_fn body_fn, void *user_data);

/* Transfer ownership of the child scope's typed OK result after the child
 * region has reached ASX_CHILD_SCOPE_CLOSED.
 * Fails closed with ASX_E_PENDING (or the fatal close_status such as
 * ASX_E_REGION_POISONED) while not closed, and ASX_E_INVALID_STATE if the body
 * did not complete OK or the result was already consumed/dropped. */
ASX_API ASX_MUST_USE asx_status asx_child_scope_take_result(asx_child_scope *child, void *dst,
                                                            uint32_t dst_size, uint32_t *out_len);

/* Drop any unconsumed value in `child->result_slot` cleanly (idempotent). */
ASX_API void asx_child_scope_dispose(asx_child_scope *child);

/* Query the body's own outcome, separate from child/cleanup outcomes. */
ASX_API ASX_MUST_USE asx_status asx_child_scope_body_outcome(const asx_child_scope *child,
                                                             asx_outcome *out);

/* Query the child region's aggregated task/cleanup close outcome (available
 * once the child region has closed). */
ASX_API ASX_MUST_USE asx_status asx_child_scope_cleanup_outcome(const asx_child_scope *child,
                                                                asx_outcome *out);

/* Query the outcome lattice join of body_outcome and child_close_outcome. */
ASX_API ASX_MUST_USE asx_status asx_child_scope_combined_outcome(const asx_child_scope *child,
                                                                 asx_outcome *out);

/* Query the child region's latest finalization/shutdown report. */
ASX_API ASX_MUST_USE asx_status asx_child_scope_finalization_report(const asx_child_scope *child,
                                                                    asx_finalization_report *out);

#ifdef __cplusplus
}
#endif

#endif /* ASX_CX_SCOPE_H */
