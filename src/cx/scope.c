/*
 * scope.c — structured concurrency scope and task handles
 *
 * Zero dynamic allocation. All types are value types or borrow
 * from the runtime's static arenas.
 *
 * SPDX-License-Identifier: MIT
 */

#include <asx/cx/scope.h>
#include <asx/runtime/runtime.h>
#include <stddef.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Join error strings                                                  */
/* ------------------------------------------------------------------ */

const char *asx_join_error_str(asx_join_error err) {
    switch (err) {
    case ASX_JOIN_OK: return "ok";
    case ASX_JOIN_CANCELLED: return "cancelled";
    case ASX_JOIN_PANICKED: return "panicked";
    case ASX_JOIN_POLLED_AFTER_COMPLETE: return "polled after completion";
    default: return "unknown";
    }
}

/* ------------------------------------------------------------------ */
/* Task handle                                                         */
/* ------------------------------------------------------------------ */

int asx_task_handle_is_finished(const asx_task_handle *h) {
    asx_task_state state;
    if (h == NULL) return 0;
    if (asx_task_get_state(h->task_id, &state) != ASX_OK) return 0;
    return state == ASX_TASK_COMPLETED;
}

asx_task_id asx_task_handle_task_id(const asx_task_handle *h) {
    if (h == NULL) return ASX_INVALID_ID;
    return h->task_id;
}

asx_status asx_task_handle_try_join(asx_task_handle *h, asx_outcome *out) {
    asx_task_state state;
    asx_status st;

    if (h == NULL || out == NULL) return ASX_E_INVALID_ARGUMENT;

    if (h->joined) return ASX_E_INVALID_STATE;

    st = asx_task_get_state(h->task_id, &state);
    if (st != ASX_OK) return st;

    if (state != ASX_TASK_COMPLETED) return ASX_E_PENDING;

    st = asx_task_get_outcome(h->task_id, out);
    if (st != ASX_OK) return st;

    h->joined = 1;
    return ASX_OK;
}

asx_join_error asx_task_handle_join_error(const asx_outcome *outcome) {
    if (outcome == NULL) return ASX_JOIN_OK;

    switch (outcome->severity) {
    case ASX_OUTCOME_OK: return ASX_JOIN_OK;
    case ASX_OUTCOME_ERR: return ASX_JOIN_OK; /* error is still "joined" */
    case ASX_OUTCOME_CANCELLED: return ASX_JOIN_CANCELLED;
    case ASX_OUTCOME_PANICKED: return ASX_JOIN_PANICKED;
    default: return ASX_JOIN_OK;
    }
}

asx_status asx_task_handle_abort(asx_task_handle *h) {
    if (h == NULL) return ASX_E_INVALID_ARGUMENT;
    return asx_task_cancel(h->task_id, ASX_CANCEL_USER);
}

asx_status asx_task_handle_abort_with_kind(asx_task_handle *h, asx_cancel_kind kind) {
    if (h == NULL) return ASX_E_INVALID_ARGUMENT;
    return asx_task_cancel(h->task_id, kind);
}

/* ------------------------------------------------------------------ */
/* Scope lifecycle                                                     */
/* ------------------------------------------------------------------ */

static int asx_scope_is_initialized(const asx_scope *scope) {
    if (scope == NULL) return 0;
    if (scope->region_id == ASX_INVALID_ID) return 0;
    if (!asx_cx_is_valid(&scope->cx)) return 0;
    if (!asx_cx_has_cap(&scope->cx, ASX_CAP_SPAWN)) return 0;
    if (scope->cx.region_id != scope->region_id) return 0;
    if (scope->cx.task_id != ASX_INVALID_ID) return 0;
    return 1;
}

asx_status asx_scope_init(asx_scope *scope, asx_region_id region, const asx_cx *cx,
                          asx_budget budget) {
    if (scope == NULL || cx == NULL) return ASX_E_INVALID_ARGUMENT;
    if (region == ASX_INVALID_ID) return ASX_E_INVALID_ARGUMENT;
    if (!asx_cx_is_valid(cx)) return ASX_E_INVALID_STATE;
    if (!asx_cx_has_cap(cx, ASX_CAP_SPAWN)) return ASX_E_PERMISSION_DENIED;
    if (cx->region_id != region) return ASX_E_PERMISSION_DENIED;

    scope->region_id = region;
    scope->cx = *cx;
    scope->cx.region_id = region;
    scope->cx.task_id = ASX_INVALID_ID;
    scope->budget = budget;
    scope->spawned = 0;
    scope->finish_started = 0;
    scope->body_outcome = asx_outcome_make(ASX_OUTCOME_OK);
    return ASX_OK;
}

/* ------------------------------------------------------------------ */
/* Scope spawn                                                         */
/* ------------------------------------------------------------------ */

static asx_status scope_bind_spawned_cx(const asx_scope *scope, asx_task_id tid,
                                        asx_cap_flags child_caps, asx_cx *out_cx) {
    asx_status st;

    if ((child_caps & ~asx_cx_caps(&scope->cx)) != 0u) return ASX_E_INVALID_ARGUMENT;
    if (out_cx == NULL) return ASX_OK;

    st = asx_cx_narrow(&scope->cx, out_cx, child_caps);
    if (st != ASX_OK) return st;

    out_cx->region_id = scope->region_id;
    out_cx->task_id = tid;
    return ASX_OK;
}

asx_status asx_scope_spawn(asx_scope *scope, asx_task_poll_fn poll_fn, void *user_data,
                           asx_task_handle *out_handle) {
    return asx_scope_spawn_with_cx(scope, scope != NULL ? scope->cx.caps : ASX_CAP_NONE, poll_fn,
                                   user_data, out_handle, NULL);
}

asx_status asx_scope_spawn_with_cx(asx_scope *scope, asx_cap_flags child_caps,
                                   asx_task_poll_fn poll_fn, void *user_data,
                                   asx_task_handle *out_handle, asx_cx *out_cx) {
    asx_task_id tid;
    asx_status st;

    if (scope == NULL || poll_fn == NULL || out_handle == NULL) return ASX_E_INVALID_ARGUMENT;
    if (!asx_scope_is_initialized(scope)) return ASX_E_INVALID_STATE;
    st = scope_bind_spawned_cx(scope, ASX_INVALID_ID, child_caps, NULL);
    if (st != ASX_OK) return st;

    st = asx_task_spawn(scope->region_id, poll_fn, user_data, &tid);
    if (st != ASX_OK) return st;

    out_handle->task_id = tid;
    out_handle->region_id = scope->region_id;
    out_handle->joined = 0;
    st = scope_bind_spawned_cx(scope, tid, child_caps, out_cx);
    if (st != ASX_OK) return st;
    scope->spawned++;
    return ASX_OK;
}

asx_status asx_scope_spawn_captured(asx_scope *scope, asx_task_poll_fn poll_fn, uint32_t state_size,
                                    asx_task_state_dtor_fn state_dtor, asx_task_handle *out_handle,
                                    void **out_state) {
    asx_task_id tid;
    asx_status st;

    if (scope == NULL || poll_fn == NULL || out_handle == NULL) return ASX_E_INVALID_ARGUMENT;
    if (!asx_scope_is_initialized(scope)) return ASX_E_INVALID_STATE;

    st =
        asx_task_spawn_captured(scope->region_id, poll_fn, state_size, state_dtor, &tid, out_state);
    if (st != ASX_OK) return st;

    out_handle->task_id = tid;
    out_handle->region_id = scope->region_id;
    out_handle->joined = 0;
    scope->spawned++;
    return ASX_OK;
}

/* ------------------------------------------------------------------ */
/* Scope execution                                                     */
/* ------------------------------------------------------------------ */

asx_status asx_scope_run(asx_scope *scope) {
    if (scope == NULL) return ASX_E_INVALID_ARGUMENT;
    if (!asx_scope_is_initialized(scope)) return ASX_E_INVALID_STATE;
    return asx_scheduler_run(scope->region_id, &scope->budget);
}

asx_status asx_scope_drain(asx_scope *scope) {
    if (scope == NULL) return ASX_E_INVALID_ARGUMENT;
    if (!asx_scope_is_initialized(scope)) return ASX_E_INVALID_STATE;
    return asx_region_drain(scope->region_id, &scope->budget);
}

asx_status asx_scope_finish(asx_scope *scope, const asx_outcome *body,
                            const asx_cancel_reason *reason) {
    asx_status st;

    if (scope == NULL || body == NULL || (int)body->severity < (int)ASX_OUTCOME_OK ||
        (int)body->severity > (int)ASX_OUTCOME_PANICKED) {
        return ASX_E_INVALID_ARGUMENT;
    }
    if (!asx_scope_is_initialized(scope) || asx_task_current() != ASX_INVALID_ID) {
        return ASX_E_INVALID_STATE;
    }
    if (body->severity != ASX_OUTCOME_CANCELLED && reason != NULL) {
        return ASX_E_INVALID_ARGUMENT;
    }
    if (scope->finish_started) {
        if (body->severity != scope->body_outcome.severity) return ASX_E_INVALID_STATE;
    } else {
        asx_outcome previous = scope->body_outcome;

        /* Bind the first body before the close request so a retry only
         * waits and cannot request or strengthen cancellation (a finalizer
         * is a task of the region: its call to this host API is refused).
         * Rejected requests run no callbacks, so restore the unused scope
         * state on those failure-atomic validation paths. */
        scope->finish_started = 1;
        scope->body_outcome = *body;
        st = asx_region_close_with_outcome(scope->region_id, body, reason);
        if (st != ASX_OK) {
            scope->finish_started = 0;
            scope->body_outcome = previous;
            return st;
        }
    }
    return asx_region_wait_closed(scope->region_id, &scope->budget);
}

/* ------------------------------------------------------------------ */
/* Scope queries                                                       */
/* ------------------------------------------------------------------ */

uint32_t asx_scope_spawned_count(const asx_scope *scope) {
    if (scope == NULL) return 0u;
    return scope->spawned;
}

asx_region_id asx_scope_region(const asx_scope *scope) {
    if (scope == NULL) return ASX_INVALID_ID;
    return scope->region_id;
}

/* ------------------------------------------------------------------ */
/* Caller-owned typed result slot                                      */
/* ------------------------------------------------------------------ */

asx_status asx_scope_result_slot_init(asx_scope_result_slot *slot, void *storage, uint32_t size,
                                      asx_result_drop_fn drop_fn) {
    if (slot == NULL) return ASX_E_INVALID_ARGUMENT;
    if (storage == NULL && size > 0u) return ASX_E_INVALID_ARGUMENT;

    memset(slot, 0, sizeof(*slot));
    slot->storage = storage;
    slot->size = size;
    slot->written_size = 0u;
    slot->drop_fn = drop_fn;
    slot->state = ASX_RESULT_SLOT_EMPTY;
    slot->writes = 0u;
    return ASX_OK;
}

asx_status asx_scope_result_slot_write(asx_scope_result_slot *slot, const void *src, uint32_t len) {
    if (slot == NULL) return ASX_E_INVALID_ARGUMENT;
    if (len > 0u && src == NULL) return ASX_E_INVALID_ARGUMENT;
    if (slot->state != ASX_RESULT_SLOT_EMPTY || slot->writes != 0u) return ASX_E_INVALID_STATE;
    if (len > slot->size) return ASX_E_BUFFER_TOO_SMALL;

    if (len > 0u) memcpy(slot->storage, src, (size_t)len);
    slot->written_size = len;
    slot->writes = 1u;
    slot->state = ASX_RESULT_SLOT_OCCUPIED;
    return ASX_OK;
}

asx_status asx_scope_result_slot_peek(const asx_scope_result_slot *slot, const void **out_ptr,
                                      uint32_t *out_len) {
    if (slot == NULL || out_ptr == NULL) return ASX_E_INVALID_ARGUMENT;
    if (slot->state != ASX_RESULT_SLOT_OCCUPIED) return ASX_E_INVALID_STATE;

    *out_ptr = slot->storage;
    if (out_len != NULL) *out_len = slot->written_size;
    return ASX_OK;
}

asx_status asx_scope_result_slot_take(asx_scope_result_slot *slot, void *dst, uint32_t dst_size,
                                      uint32_t *out_len) {
    if (slot == NULL) return ASX_E_INVALID_ARGUMENT;
    if (slot->state != ASX_RESULT_SLOT_OCCUPIED) return ASX_E_INVALID_STATE;
    if (slot->written_size > 0u && dst == NULL) return ASX_E_INVALID_ARGUMENT;
    if (slot->written_size > dst_size) return ASX_E_BUFFER_TOO_SMALL;

    if (slot->written_size > 0u) memcpy(dst, slot->storage, (size_t)slot->written_size);
    if (out_len != NULL) *out_len = slot->written_size;
    slot->state = ASX_RESULT_SLOT_CONSUMED;
    return ASX_OK;
}

void asx_scope_result_slot_drop(asx_scope_result_slot *slot) {
    if (slot == NULL) return;
    if (slot->state == ASX_RESULT_SLOT_OCCUPIED) {
        if (slot->drop_fn != NULL) slot->drop_fn(slot->storage);
        if (slot->storage != NULL && slot->size > 0u) {
            memset(slot->storage, 0, (size_t)slot->size);
        }
        slot->written_size = 0u;
        slot->state = ASX_RESULT_SLOT_DROPPED;
    }
}

/* ------------------------------------------------------------------ */
/* Child scope construction & separate body/cleanup outcomes           */
/* ------------------------------------------------------------------ */

void asx_child_scope_options_init(asx_child_scope_options *opts) {
    if (opts == NULL) return;
    memset(opts, 0, sizeof(*opts));
}

static void child_scope_refresh_reports(asx_child_scope *child) {
    asx_outcome out;
    asx_status rep_st;
    if (child == NULL || child->child_region == ASX_INVALID_ID) return;
    rep_st = asx_region_get_finalization_report(child->child_region, &child->finalization);
    (void)rep_st;
    if (asx_region_get_close_outcome(child->child_region, &out) == ASX_OK) {
        child->has_child_close_outcome = 1;
        child->child_close_outcome = out;
    }
}

asx_status asx_scope_open_child(const asx_scope *parent, const asx_child_scope_options *opts,
                                asx_scope_result_slot *result_slot, asx_child_scope *out_child) {
    asx_child_scope_options local_opts;
    asx_budget eff_budget;
    asx_capability_budget req_cap;
    asx_capability_budget planned_cap;
    const asx_capability_requirements *req_ptr;
    asx_capability_refusal refusal;
    asx_region_id child_region = ASX_INVALID_ID;
    asx_cx child_cx;
    asx_cap_flags child_caps;
    asx_status st;

    if (parent == NULL || out_child == NULL) return ASX_E_INVALID_ARGUMENT;
    memset(out_child, 0, sizeof(*out_child));
    if (!asx_scope_is_initialized(parent) || asx_task_current() != ASX_INVALID_ID) {
        return ASX_E_INVALID_STATE;
    }
    if (result_slot != NULL && result_slot->state != ASX_RESULT_SLOT_EMPTY) {
        return ASX_E_INVALID_STATE;
    }

    if (opts != NULL) {
        local_opts = *opts;
    } else {
        asx_child_scope_options_init(&local_opts);
    }

    memset(&refusal, 0, sizeof(refusal));
    req_ptr = local_opts.has_requirements ? &local_opts.requirements : NULL;

    /* Narrow capability envelope against parent Cx first so a child scope can
     * never widen parent authority (Rust Scope::region_with_child_admission). */
    req_cap = local_opts.has_capability_budget
                  ? asx_capability_budget_meet(&parent->cx.capability_budget,
                                               &local_opts.capability_budget)
                  : parent->cx.capability_budget;

    /* 1. Reject unsupported dimensions BEFORE allocating any region slot. */
    st = asx_capability_budget_check_supported(local_opts.has_capability_budget
                                                   ? &local_opts.capability_budget
                                                   : &req_cap,
                                               req_ptr, local_opts.unsupported_dimension_mask,
                                               &refusal);
    if (st != ASX_OK) {
        out_child->refusal = refusal;
        return st;
    }
    st = asx_capability_budget_check_supported(&req_cap, req_ptr,
                                               local_opts.unsupported_dimension_mask, &refusal);
    if (st != ASX_OK) {
        out_child->refusal = refusal;
        return st;
    }

    /* 2. Plan effective capability envelope against parent Cx BEFORE alloc. */
    st = asx_capability_budget_plan_child(&parent->cx.capability_budget, &req_cap, req_ptr,
                                          &planned_cap, &refusal);
    if (st != ASX_OK) {
        out_child->refusal = refusal;
        return st;
    }

    /* 3. Narrow child Cx capabilities (must still carry ASX_CAP_SPAWN for scope). */
    child_caps =
        local_opts.has_cap_mask ? (parent->cx.caps & local_opts.cap_mask) : parent->cx.caps;
    if ((child_caps & ASX_CAP_SPAWN) == 0u) return ASX_E_PERMISSION_DENIED;

    /* 4. Meet execution budget with parent scope's budget. */
    eff_budget = local_opts.has_budget ? asx_budget_meet(&parent->budget, &local_opts.budget)
                                       : parent->budget;

    /* 5. Allocate child region atomically (fails closed on R1/arena overflow). */
    st = asx_region_open_child_with_capability_budget(parent->region_id, &eff_budget, &planned_cap,
                                                      req_ptr, &child_region, &refusal);
    if (st != ASX_OK) {
        out_child->refusal = refusal;
        return st;
    }

    /* 6. Bind narrowed child Cx and child scope. */
    st = asx_cx_init(&child_cx, child_region, ASX_INVALID_ID, child_caps);
    if (st != ASX_OK) {
        asx_budget drain_b = asx_budget_from_polls(16u);
        asx_status drain_st = asx_region_drain(child_region, &drain_b);
        (void)drain_st;
        return st;
    }
    child_cx.clock = parent->cx.clock;
    child_cx.entropy_state = parent->cx.entropy_state;
    child_cx.capability_budget = planned_cap;

    st = asx_scope_init(&out_child->child_scope, child_region, &child_cx, eff_budget);
    if (st != ASX_OK) {
        asx_budget drain_b = asx_budget_from_polls(16u);
        asx_status drain_st = asx_region_drain(child_region, &drain_b);
        (void)drain_st;
        return st;
    }

    out_child->phase = ASX_CHILD_SCOPE_OPENED;
    out_child->parent_region = parent->region_id;
    out_child->child_region = child_region;
    out_child->result_slot = result_slot;
    out_child->body_runs = 0u;
    out_child->has_body_outcome = 0;
    out_child->body_outcome = asx_outcome_make(ASX_OUTCOME_OK);
    out_child->body_status = ASX_OK;
    out_child->has_child_close_outcome = 0;
    out_child->child_close_outcome = asx_outcome_make(ASX_OUTCOME_OK);
    out_child->close_status = ASX_E_PENDING;
    return ASX_OK;
}

asx_status asx_child_scope_run(asx_child_scope *child, asx_scope_body_fn body_fn, void *user_data) {
    asx_status st;

    if (child == NULL) return ASX_E_INVALID_ARGUMENT;
    if (asx_task_current() != ASX_INVALID_ID) return ASX_E_INVALID_STATE;

    if (child->phase == ASX_CHILD_SCOPE_CLOSED) return ASX_OK;

    if (child->phase == ASX_CHILD_SCOPE_OPENED) {
        asx_outcome body_out = asx_outcome_make(ASX_OUTCOME_OK);
        asx_status body_st;
        const asx_cancel_reason *cancel_ptr = NULL;
        asx_cancel_reason fallback_cancel;

        if (body_fn == NULL) return ASX_E_INVALID_ARGUMENT;

        /* Execute body AT MOST ONCE and transition to CLOSING immediately so
         * no retry can ever invoke body_fn a second time. */
        child->body_runs++;
        body_st = body_fn(&child->child_scope, child->result_slot, user_data, &body_out);
        if ((int)body_out.severity < (int)ASX_OUTCOME_OK ||
            (int)body_out.severity > (int)ASX_OUTCOME_PANICKED) {
            body_out = asx_outcome_make(ASX_OUTCOME_ERR);
        }
        if (body_st != ASX_OK && body_out.severity == ASX_OUTCOME_OK) {
            body_out = asx_outcome_make(ASX_OUTCOME_ERR);
        }
        child->body_status = body_st;
        child->body_outcome = body_out;
        child->has_body_outcome = 1;
        child->phase = ASX_CHILD_SCOPE_CLOSING;

        /* Non-OK body drops any partial value written to the result slot so
         * failed or cancelled bodies never expose ambiguous typed results. */
        if (body_out.severity != ASX_OUTCOME_OK && child->result_slot != NULL) {
            asx_scope_result_slot_drop(child->result_slot);
        }

        if (body_out.severity == ASX_OUTCOME_CANCELLED) {
            fallback_cancel = body_out.cancel_reason;
            cancel_ptr = &fallback_cancel;
        }
        st = asx_scope_finish(&child->child_scope, &child->body_outcome, cancel_ptr);
    } else if (child->phase == ASX_CHILD_SCOPE_CLOSING) {
        /* Close retry: NEVER re-run body_fn; drive close wait only. */
        st = asx_scope_finish(&child->child_scope, &child->body_outcome, NULL);
    } else {
        return ASX_E_INVALID_STATE;
    }

    child->close_status = st;
    child_scope_refresh_reports(child);
    if (st == ASX_OK) { child->phase = ASX_CHILD_SCOPE_CLOSED; }
    return st;
}

asx_status asx_child_scope_take_result(asx_child_scope *child, void *dst, uint32_t dst_size,
                                       uint32_t *out_len) {
    if (child == NULL) return ASX_E_INVALID_ARGUMENT;
    if (child->phase != ASX_CHILD_SCOPE_CLOSED) {
        if (child->phase == ASX_CHILD_SCOPE_CLOSING && child->close_status != ASX_OK &&
            child->close_status != ASX_E_PENDING) {
            return child->close_status;
        }
        return ASX_E_PENDING;
    }
    if (!child->has_body_outcome || child->body_outcome.severity != ASX_OUTCOME_OK) {
        return ASX_E_INVALID_STATE;
    }
    if (child->result_slot == NULL) return ASX_E_NOT_FOUND;
    return asx_scope_result_slot_take(child->result_slot, dst, dst_size, out_len);
}

void asx_child_scope_dispose(asx_child_scope *child) {
    if (child == NULL) return;
    if (child->result_slot != NULL) asx_scope_result_slot_drop(child->result_slot);
}

asx_status asx_child_scope_body_outcome(const asx_child_scope *child, asx_outcome *out) {
    if (child == NULL || out == NULL) return ASX_E_INVALID_ARGUMENT;
    if (!child->has_body_outcome) return ASX_E_PENDING;
    *out = child->body_outcome;
    return ASX_OK;
}

asx_status asx_child_scope_cleanup_outcome(const asx_child_scope *child, asx_outcome *out) {
    if (child == NULL || out == NULL) return ASX_E_INVALID_ARGUMENT;
    if (!child->has_child_close_outcome) return ASX_E_PENDING;
    *out = child->child_close_outcome;
    return ASX_OK;
}

asx_status asx_child_scope_combined_outcome(const asx_child_scope *child, asx_outcome *out) {
    if (child == NULL || out == NULL) return ASX_E_INVALID_ARGUMENT;
    if (!child->has_body_outcome || !child->has_child_close_outcome) return ASX_E_PENDING;
    *out = asx_outcome_join(&child->body_outcome, &child->child_close_outcome);
    return ASX_OK;
}

asx_status asx_child_scope_finalization_report(const asx_child_scope *child,
                                               asx_finalization_report *out) {
    if (child == NULL || out == NULL) return ASX_E_INVALID_ARGUMENT;
    if (child->phase == ASX_CHILD_SCOPE_INIT) return ASX_E_INVALID_STATE;
    *out = child->finalization;
    return ASX_OK;
}
