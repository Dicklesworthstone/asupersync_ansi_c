/*
 * capacity_ticket.c — bounded capacity reservation, consumption, split, lend,
 *                     revocation, and conservation accounting
 *
 * Zero dynamic allocation. Deterministic SplitMix64 child nonce folding matches
 * Rust cx/capacity_ticket.rs (`fold_child_nonce`).
 *
 * SPDX-License-Identifier: MIT
 */

#include <asx/cx/capacity_ticket.h>
#include <stddef.h>
#include <string.h>

static uint32_t g_capacity_pool_gen = 1u;

/* Exact SplitMix64 path fold from Rust cx/capacity_ticket.rs:105-115. */
static uint64_t fold_child_nonce(uint64_t parent_nonce, uint64_t child_seq) {
    uint64_t z = parent_nonce * 0x9E3779B97F4A7C15ULL;
    z += child_seq;
    z += 0x9E3779B97F4A7C15ULL;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static asx_capacity_ticket_id ticket_id_root(asx_region_id owner_region, asx_task_id owner_task,
                                             uint64_t admission_seq) {
    asx_capacity_ticket_id id;
    id.owner_region = owner_region;
    id.owner_task = owner_task;
    id.lineage = 0u;
    id.nonce = fold_child_nonce(0u, admission_seq);
    return id;
}

static asx_capacity_ticket_id ticket_id_child(const asx_capacity_ticket_id *parent,
                                              asx_region_id owner_region, asx_task_id owner_task,
                                              uint64_t child_seq) {
    asx_capacity_ticket_id id;
    id.owner_region = owner_region;
    id.owner_task = owner_task;
    id.lineage = parent->lineage == UINT64_MAX ? UINT64_MAX : parent->lineage + 1u;
    id.nonce = fold_child_nonce(parent->nonce, child_seq);
    return id;
}

int asx_capacity_ticket_id_eq(const asx_capacity_ticket_id *a, const asx_capacity_ticket_id *b) {
    if (a == NULL || b == NULL) return 0;
    return a->owner_region == b->owner_region && a->owner_task == b->owner_task &&
           a->lineage == b->lineage && a->nonce == b->nonce;
}

const char *asx_capacity_work_kind_str(asx_capacity_work_kind kind) {
    switch (kind) {
    case ASX_CAPACITY_WORK_CORE_RUNTIME: return "core_runtime";
    case ASX_CAPACITY_WORK_AGENT_SWARM_ADMISSION: return "agent_swarm_admission";
    case ASX_CAPACITY_WORK_PROOF_ARTIFACT: return "proof_artifact";
    case ASX_CAPACITY_WORK_OPERATOR_DIAGNOSTICS: return "operator_diagnostics";
    case ASX_CAPACITY_WORK_OPTIONAL_BACKGROUND: return "optional_background";
    default: return "unknown";
    }
}

const char *asx_capacity_ticket_state_str(asx_capacity_ticket_state state) {
    switch (state) {
    case ASX_CAPACITY_TICKET_EMPTY: return "empty";
    case ASX_CAPACITY_TICKET_RESERVED: return "reserved";
    case ASX_CAPACITY_TICKET_COMMITTED: return "committed";
    case ASX_CAPACITY_TICKET_RELEASED: return "released";
    case ASX_CAPACITY_TICKET_REVOKED: return "revoked";
    case ASX_CAPACITY_TICKET_UNRELEASED: return "unreleased";
    default: return "unknown";
    }
}

void asx_capacity_ticket_request_init(asx_capacity_ticket_request *req,
                                      const asx_capability_budget *requested,
                                      const asx_capability_requirements *requirements,
                                      asx_capacity_work_kind work_kind, const char *reason) {
    if (req == NULL) return;
    memset(req, 0, sizeof(*req));
    req->requested = requested != NULL ? *requested : asx_capability_budget_unspecified();
    if (requirements != NULL) req->requirements = *requirements;
    req->work_kind = work_kind;
    req->reason = reason != NULL ? reason : "";
}

static int pool_is_valid(const asx_capacity_pool *pool) {
    return pool != NULL && pool->generation != 0u;
}

static int ticket_belongs_to_pool(const asx_capacity_pool *pool,
                                  const asx_capacity_ticket *ticket) {
    return pool_is_valid(pool) && ticket != NULL && ticket->pool_generation == pool->generation;
}

static void fill_refusal(asx_capacity_ticket_refusal *out_refusal, asx_region_id owner_region,
                         asx_task_id owner_task, const asx_capacity_ticket_id *parent_id,
                         const asx_capacity_ticket_request *req,
                         const asx_capability_refusal *budget_refusal) {
    if (out_refusal == NULL) return;
    memset(out_refusal, 0, sizeof(*out_refusal));
    out_refusal->owner_region = owner_region;
    out_refusal->owner_task = owner_task;
    if (parent_id != NULL) {
        out_refusal->has_parent_ticket_id = 1;
        out_refusal->parent_ticket_id = *parent_id;
    }
    if (req != NULL) {
        out_refusal->requested = req->requested;
        out_refusal->requirements = req->requirements;
        out_refusal->work_kind = req->work_kind;
        out_refusal->request_reason = req->reason;
    }
    if (budget_refusal != NULL) out_refusal->budget_refusal = *budget_refusal;
}

static void fill_receipt(asx_capacity_ticket_receipt *out_receipt,
                         const asx_capacity_ticket *ticket, asx_capacity_ticket_state status,
                         const asx_cancel_reason *cancel_reason, int leak_free) {
    if (out_receipt == NULL || ticket == NULL) return;
    memset(out_receipt, 0, sizeof(*out_receipt));
    out_receipt->ticket_id = ticket->id;
    out_receipt->has_parent_ticket_id = ticket->has_parent_id;
    out_receipt->parent_ticket_id = ticket->parent_id;
    out_receipt->owner_region = ticket->owner_region;
    out_receipt->owner_task = ticket->owner_task;
    out_receipt->status = status;
    out_receipt->granted = ticket->granted;
    out_receipt->requirements = ticket->requirements;
    out_receipt->work_kind = ticket->work_kind;
    out_receipt->reason = ticket->reason;
    if (cancel_reason != NULL) {
        out_receipt->has_cancel_reason = 1;
        out_receipt->cancel_reason = *cancel_reason;
    }
    out_receipt->obligation_leak_free = leak_free;
    out_receipt->no_ambient_authority = 1;
}

static int dim_conserved(uint8_t has_limit, uint64_t limit, uint64_t reserved, uint64_t committed,
                         uint32_t live_tickets) {
    if (live_tickets == 0u && (reserved != 0u || committed != 0u)) return 0;
    if (reserved > UINT64_MAX - committed) return 0;
    if (has_limit && reserved + committed > limit) return 0;
    return 1;
}

static uint64_t dim_available(uint8_t has_limit, uint64_t limit, uint64_t reserved,
                              uint64_t committed) {
    uint64_t used;
    if (!has_limit) return UINT64_MAX;
    if (reserved > UINT64_MAX - committed) return 0u;
    used = reserved + committed;
    return used >= limit ? 0u : (limit - used);
}

/* Check whether `requested` attempts to exceed an authority ceiling `bound`.
 * Returns ASX_OK if within authority, or ASX_E_PERMISSION_DENIED with refusal
 * naming the first offending dimension in canonical Rust order. */
static asx_status check_no_widen(const asx_capability_budget *bound,
                                 const asx_capability_budget *requested,
                                 asx_capability_refusal *refusal) {
    if (bound == NULL || requested == NULL) return ASX_OK;

    if (bound->has_memory_bytes && requested->has_memory_bytes &&
        requested->memory_bytes > bound->memory_bytes) {
        if (refusal != NULL) {
            refusal->kind = ASX_CAPABILITY_EXHAUSTED;
            refusal->dimension = ASX_CAPABILITY_MEMORY_BYTES;
        }
        return ASX_E_PERMISSION_DENIED;
    }
    if (bound->has_cpu_units && requested->has_cpu_units &&
        requested->cpu_units > bound->cpu_units) {
        if (refusal != NULL) {
            refusal->kind = ASX_CAPABILITY_EXHAUSTED;
            refusal->dimension = ASX_CAPABILITY_CPU_UNITS;
        }
        return ASX_E_PERMISSION_DENIED;
    }
    if (bound->has_io_bytes && requested->has_io_bytes && requested->io_bytes > bound->io_bytes) {
        if (refusal != NULL) {
            refusal->kind = ASX_CAPABILITY_EXHAUSTED;
            refusal->dimension = ASX_CAPABILITY_IO_BYTES;
        }
        return ASX_E_PERMISSION_DENIED;
    }
    if (bound->has_cleanup_budget && requested->has_cleanup_budget) {
        if (requested->cleanup_budget.poll_quota > bound->cleanup_budget.poll_quota ||
            requested->cleanup_budget.cost_quota > bound->cleanup_budget.cost_quota) {
            if (refusal != NULL) {
                refusal->kind = ASX_CAPABILITY_EXHAUSTED;
                refusal->dimension = ASX_CAPABILITY_CLEANUP;
            }
            return ASX_E_PERMISSION_DENIED;
        }
    }
    if (bound->has_artifact_bytes && requested->has_artifact_bytes &&
        requested->artifact_bytes > bound->artifact_bytes) {
        if (refusal != NULL) {
            refusal->kind = ASX_CAPABILITY_EXHAUSTED;
            refusal->dimension = ASX_CAPABILITY_ARTIFACT_BYTES;
        }
        return ASX_E_PERMISSION_DENIED;
    }
    return ASX_OK;
}

static asx_status check_pool_has_units(const asx_capacity_pool *pool,
                                       const asx_capability_budget *grant,
                                       asx_capability_refusal *refusal) {
    if (grant->has_memory_bytes && pool->envelope.has_memory_bytes &&
        grant->memory_bytes >
            dim_available(pool->envelope.has_memory_bytes, pool->envelope.memory_bytes,
                          pool->reserved_memory_bytes, pool->committed_memory_bytes)) {
        if (refusal != NULL) {
            refusal->kind = ASX_CAPABILITY_EXHAUSTED;
            refusal->dimension = ASX_CAPABILITY_MEMORY_BYTES;
        }
        return ASX_E_CAPABILITY_BUDGET_REFUSED;
    }
    if (grant->has_cpu_units && pool->envelope.has_cpu_units &&
        grant->cpu_units > dim_available(pool->envelope.has_cpu_units, pool->envelope.cpu_units,
                                         pool->reserved_cpu_units, pool->committed_cpu_units)) {
        if (refusal != NULL) {
            refusal->kind = ASX_CAPABILITY_EXHAUSTED;
            refusal->dimension = ASX_CAPABILITY_CPU_UNITS;
        }
        return ASX_E_CAPABILITY_BUDGET_REFUSED;
    }
    if (grant->has_io_bytes && pool->envelope.has_io_bytes &&
        grant->io_bytes > dim_available(pool->envelope.has_io_bytes, pool->envelope.io_bytes,
                                        pool->reserved_io_bytes, pool->committed_io_bytes)) {
        if (refusal != NULL) {
            refusal->kind = ASX_CAPABILITY_EXHAUSTED;
            refusal->dimension = ASX_CAPABILITY_IO_BYTES;
        }
        return ASX_E_CAPABILITY_BUDGET_REFUSED;
    }
    if (grant->has_artifact_bytes && pool->envelope.has_artifact_bytes &&
        grant->artifact_bytes >
            dim_available(pool->envelope.has_artifact_bytes, pool->envelope.artifact_bytes,
                          pool->reserved_artifact_bytes, pool->committed_artifact_bytes)) {
        if (refusal != NULL) {
            refusal->kind = ASX_CAPABILITY_EXHAUSTED;
            refusal->dimension = ASX_CAPABILITY_ARTIFACT_BYTES;
        }
        return ASX_E_CAPABILITY_BUDGET_REFUSED;
    }
    return ASX_OK;
}

static asx_status check_parent_ticket_has_units(const asx_capacity_ticket *parent,
                                                const asx_capability_budget *child,
                                                asx_capability_refusal *refusal) {
    if (child->has_memory_bytes) {
        if (!parent->granted.has_memory_bytes) {
            if (refusal != NULL) {
                refusal->kind = ASX_CAPABILITY_MISSING_REQUIRED;
                refusal->dimension = ASX_CAPABILITY_MEMORY_BYTES;
            }
            return ASX_E_CAPABILITY_BUDGET_REFUSED;
        }
        if (child->memory_bytes > parent->granted.memory_bytes) {
            if (refusal != NULL) {
                refusal->kind = ASX_CAPABILITY_EXHAUSTED;
                refusal->dimension = ASX_CAPABILITY_MEMORY_BYTES;
            }
            return ASX_E_CAPABILITY_BUDGET_REFUSED;
        }
    }
    if (child->has_cpu_units) {
        if (!parent->granted.has_cpu_units) {
            if (refusal != NULL) {
                refusal->kind = ASX_CAPABILITY_MISSING_REQUIRED;
                refusal->dimension = ASX_CAPABILITY_CPU_UNITS;
            }
            return ASX_E_CAPABILITY_BUDGET_REFUSED;
        }
        if (child->cpu_units > parent->granted.cpu_units) {
            if (refusal != NULL) {
                refusal->kind = ASX_CAPABILITY_EXHAUSTED;
                refusal->dimension = ASX_CAPABILITY_CPU_UNITS;
            }
            return ASX_E_CAPABILITY_BUDGET_REFUSED;
        }
    }
    if (child->has_io_bytes) {
        if (!parent->granted.has_io_bytes) {
            if (refusal != NULL) {
                refusal->kind = ASX_CAPABILITY_MISSING_REQUIRED;
                refusal->dimension = ASX_CAPABILITY_IO_BYTES;
            }
            return ASX_E_CAPABILITY_BUDGET_REFUSED;
        }
        if (child->io_bytes > parent->granted.io_bytes) {
            if (refusal != NULL) {
                refusal->kind = ASX_CAPABILITY_EXHAUSTED;
                refusal->dimension = ASX_CAPABILITY_IO_BYTES;
            }
            return ASX_E_CAPABILITY_BUDGET_REFUSED;
        }
    }
    if (child->has_artifact_bytes) {
        if (!parent->granted.has_artifact_bytes) {
            if (refusal != NULL) {
                refusal->kind = ASX_CAPABILITY_MISSING_REQUIRED;
                refusal->dimension = ASX_CAPABILITY_ARTIFACT_BYTES;
            }
            return ASX_E_CAPABILITY_BUDGET_REFUSED;
        }
        if (child->artifact_bytes > parent->granted.artifact_bytes) {
            if (refusal != NULL) {
                refusal->kind = ASX_CAPABILITY_EXHAUSTED;
                refusal->dimension = ASX_CAPABILITY_ARTIFACT_BYTES;
            }
            return ASX_E_CAPABILITY_BUDGET_REFUSED;
        }
    }
    return ASX_OK;
}

static asx_status check_u64_add_safe(uint64_t a, uint64_t b) {
    return b > UINT64_MAX - a ? ASX_E_RESOURCE_EXHAUSTED : ASX_OK;
}

/* ------------------------------------------------------------------ */
/* Pool initialization and inspection                                  */
/* ------------------------------------------------------------------ */

asx_status asx_capacity_pool_init(asx_capacity_pool *pool, asx_region_id owner_region,
                                  const asx_capability_budget *envelope,
                                  uint8_t unsupported_dimension_mask,
                                  asx_capability_refusal *refusal) {
    asx_capability_budget env = envelope != NULL ? *envelope : asx_capability_budget_unspecified();
    asx_status st;

    if (pool == NULL || owner_region == ASX_INVALID_ID) return ASX_E_INVALID_ARGUMENT;

    st = asx_capability_budget_check_supported(&env, NULL, unsupported_dimension_mask, refusal);
    if (st != ASX_OK) return st;

    memset(pool, 0, sizeof(*pool));
    pool->owner_region = owner_region;
    pool->envelope = env;
    pool->unsupported_dimension_mask = (uint8_t)((unsigned)unsupported_dimension_mask |
                                                 (unsigned)asx_capability_unsupported_dimensions());
    pool->next_admission_seq = 0u;
    pool->generation = g_capacity_pool_gen++;
    if (pool->generation == 0u) pool->generation = g_capacity_pool_gen++;
    return ASX_OK;
}

asx_status asx_capacity_pool_init_from_cx(asx_capacity_pool *pool, const asx_cx *cx,
                                          const asx_capability_budget *child_envelope,
                                          const asx_capability_requirements *requirements,
                                          uint8_t unsupported_dimension_mask,
                                          asx_capability_refusal *refusal) {
    asx_capability_budget effective;
    asx_status st;

    if (pool == NULL || cx == NULL) return ASX_E_INVALID_ARGUMENT;
    if (!asx_cx_is_valid(cx)) return ASX_E_INVALID_STATE;

    st = asx_capability_budget_check_supported(child_envelope, requirements,
                                               unsupported_dimension_mask, refusal);
    if (st != ASX_OK) return st;

    st = asx_capability_budget_plan_child(&cx->capability_budget, child_envelope, requirements,
                                          &effective, refusal);
    if (st != ASX_OK) return st;

    return asx_capacity_pool_init(pool, cx->region_id, &effective, unsupported_dimension_mask,
                                  refusal);
}

asx_status asx_capacity_pool_available(const asx_capacity_pool *pool,
                                       asx_capability_budget *out_available) {
    if (pool == NULL || out_available == NULL) return ASX_E_INVALID_ARGUMENT;
    if (!pool_is_valid(pool)) return ASX_E_INVALID_STATE;

    *out_available = pool->envelope;
    if (out_available->has_memory_bytes) {
        out_available->memory_bytes =
            dim_available(1u, pool->envelope.memory_bytes, pool->reserved_memory_bytes,
                          pool->committed_memory_bytes);
    }
    if (out_available->has_cpu_units) {
        out_available->cpu_units =
            dim_available(1u, pool->envelope.cpu_units, pool->reserved_cpu_units,
                          pool->committed_cpu_units);
    }
    if (out_available->has_io_bytes) {
        out_available->io_bytes = dim_available(1u, pool->envelope.io_bytes,
                                                pool->reserved_io_bytes, pool->committed_io_bytes);
    }
    if (out_available->has_artifact_bytes) {
        out_available->artifact_bytes =
            dim_available(1u, pool->envelope.artifact_bytes, pool->reserved_artifact_bytes,
                          pool->committed_artifact_bytes);
    }
    return ASX_OK;
}

int asx_capacity_pool_is_conserved(const asx_capacity_pool *pool) {
    if (!pool_is_valid(pool)) return 0;
    if (!dim_conserved(pool->envelope.has_memory_bytes, pool->envelope.memory_bytes,
                       pool->reserved_memory_bytes, pool->committed_memory_bytes,
                       pool->live_tickets)) {
        return 0;
    }
    if (!dim_conserved(pool->envelope.has_cpu_units, pool->envelope.cpu_units,
                       pool->reserved_cpu_units, pool->committed_cpu_units, pool->live_tickets)) {
        return 0;
    }
    if (!dim_conserved(pool->envelope.has_io_bytes, pool->envelope.io_bytes,
                       pool->reserved_io_bytes, pool->committed_io_bytes, pool->live_tickets)) {
        return 0;
    }
    if (!dim_conserved(pool->envelope.has_artifact_bytes, pool->envelope.artifact_bytes,
                       pool->reserved_artifact_bytes, pool->committed_artifact_bytes,
                       pool->live_tickets)) {
        return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* Reservation, commit, release, revoke                                */
/* ------------------------------------------------------------------ */

asx_status asx_capacity_pool_reserve(asx_capacity_pool *pool, const asx_cx *cx,
                                     const asx_capacity_ticket_request *req,
                                     asx_capacity_ticket *out_ticket,
                                     asx_capacity_ticket_refusal *out_refusal) {
    asx_capability_refusal b_refusal;
    asx_capability_budget grant;
    asx_status st;

    if (pool == NULL || cx == NULL || req == NULL || out_ticket == NULL) {
        return ASX_E_INVALID_ARGUMENT;
    }
    if (!pool_is_valid(pool) || !asx_cx_is_valid(cx)) return ASX_E_INVALID_STATE;
    if (cx->task_id != ASX_INVALID_ID && asx_cx_is_cancelled(cx)) {
        pool->total_refused++;
        return ASX_E_CANCELLED;
    }

    memset(&b_refusal, 0, sizeof(b_refusal));

    /* 1. Reject constrained-build unsupported dimensions before any state change. */
    st = asx_capability_budget_check_supported(&req->requested, &req->requirements,
                                               pool->unsupported_dimension_mask, &b_refusal);
    if (st != ASX_OK) {
        pool->total_refused++;
        fill_refusal(out_refusal, cx->region_id, cx->task_id, NULL, req, &b_refusal);
        return st;
    }

    /* 2. Reject any attempt to widen caller Cx authority or pool envelope. */
    st = check_no_widen(&cx->capability_budget, &req->requested, &b_refusal);
    if (st != ASX_OK) {
        pool->total_refused++;
        fill_refusal(out_refusal, cx->region_id, cx->task_id, NULL, req, &b_refusal);
        return st;
    }

    /* 3. Validate the requested slice against requirements (missing/spent). */
    grant = req->requested;
    if (!grant.has_cleanup_budget && pool->envelope.has_cleanup_budget) {
        grant.has_cleanup_budget = 1u;
        grant.cleanup_budget = pool->envelope.cleanup_budget;
    }
    if (grant.has_cleanup_budget && pool->envelope.has_cleanup_budget) {
        grant.cleanup_budget =
            asx_budget_meet(&pool->envelope.cleanup_budget, &grant.cleanup_budget);
    }
    if (grant.has_cleanup_budget && cx->capability_budget.has_cleanup_budget) {
        grant.cleanup_budget =
            asx_budget_meet(&cx->capability_budget.cleanup_budget, &grant.cleanup_budget);
    }
    st = asx_capability_budget_validate(&grant, &req->requirements, &b_refusal);
    if (st != ASX_OK) {
        pool->total_refused++;
        fill_refusal(out_refusal, cx->region_id, cx->task_id, NULL, req, &b_refusal);
        return st;
    }

    /* 4. Check pool availability atomically across all scalar dimensions. */
    st = check_pool_has_units(pool, &grant, &b_refusal);
    if (st != ASX_OK) {
        pool->total_refused++;
        fill_refusal(out_refusal, cx->region_id, cx->task_id, NULL, req, &b_refusal);
        return st;
    }

    /* 5. Overflow guard for unbounded dimensions. */
    if ((grant.has_memory_bytes &&
         check_u64_add_safe(pool->reserved_memory_bytes, grant.memory_bytes) != ASX_OK) ||
        (grant.has_cpu_units &&
         check_u64_add_safe(pool->reserved_cpu_units, grant.cpu_units) != ASX_OK) ||
        (grant.has_io_bytes &&
         check_u64_add_safe(pool->reserved_io_bytes, grant.io_bytes) != ASX_OK) ||
        (grant.has_artifact_bytes &&
         check_u64_add_safe(pool->reserved_artifact_bytes, grant.artifact_bytes) != ASX_OK)) {
        pool->total_refused++;
        return ASX_E_RESOURCE_EXHAUSTED;
    }

    /* 6. Commit reservation atomically into pool and mint deterministic ticket. */
    if (grant.has_memory_bytes) pool->reserved_memory_bytes += grant.memory_bytes;
    if (grant.has_cpu_units) pool->reserved_cpu_units += grant.cpu_units;
    if (grant.has_io_bytes) pool->reserved_io_bytes += grant.io_bytes;
    if (grant.has_artifact_bytes) pool->reserved_artifact_bytes += grant.artifact_bytes;
    pool->next_admission_seq++;
    pool->live_tickets++;
    pool->total_reserved++;

    memset(out_ticket, 0, sizeof(*out_ticket));
    out_ticket->id = ticket_id_root(cx->region_id, cx->task_id, pool->next_admission_seq);
    out_ticket->has_parent_id = 0;
    out_ticket->owner_region = cx->region_id;
    out_ticket->owner_task = cx->task_id;
    out_ticket->granted = grant;
    out_ticket->requirements = req->requirements;
    out_ticket->work_kind = req->work_kind;
    out_ticket->reason = req->reason;
    out_ticket->next_child_seq = 0u;
    out_ticket->state = ASX_CAPACITY_TICKET_RESERVED;
    out_ticket->pool_generation = pool->generation;
    return ASX_OK;
}

asx_status asx_capacity_ticket_commit(asx_capacity_pool *pool, const asx_cx *cx,
                                      asx_capacity_ticket *ticket,
                                      asx_capacity_ticket_receipt *out_receipt) {
    if (pool == NULL || ticket == NULL) return ASX_E_INVALID_ARGUMENT;
    if (!ticket_belongs_to_pool(pool, ticket)) return ASX_E_STALE_HANDLE;
    if (ticket->state == ASX_CAPACITY_TICKET_RELEASED ||
        ticket->state == ASX_CAPACITY_TICKET_REVOKED) {
        return ASX_E_OBLIGATION_ALREADY_RESOLVED;
    }
    if (ticket->state != ASX_CAPACITY_TICKET_RESERVED) return ASX_E_INVALID_STATE;
    if (cx != NULL && cx->task_id != ASX_INVALID_ID && asx_cx_is_cancelled(cx)) {
        return ASX_E_CANCELLED;
    }

    if (ticket->granted.has_memory_bytes) {
        pool->reserved_memory_bytes -= ticket->granted.memory_bytes;
        pool->committed_memory_bytes += ticket->granted.memory_bytes;
    }
    if (ticket->granted.has_cpu_units) {
        pool->reserved_cpu_units -= ticket->granted.cpu_units;
        pool->committed_cpu_units += ticket->granted.cpu_units;
    }
    if (ticket->granted.has_io_bytes) {
        pool->reserved_io_bytes -= ticket->granted.io_bytes;
        pool->committed_io_bytes += ticket->granted.io_bytes;
    }
    if (ticket->granted.has_artifact_bytes) {
        pool->reserved_artifact_bytes -= ticket->granted.artifact_bytes;
        pool->committed_artifact_bytes += ticket->granted.artifact_bytes;
    }

    ticket->state = ASX_CAPACITY_TICKET_COMMITTED;
    pool->total_committed++;
    fill_receipt(out_receipt, ticket, ASX_CAPACITY_TICKET_COMMITTED, NULL, 1);
    return ASX_OK;
}

static asx_status return_ticket_units(asx_capacity_pool *pool, asx_capacity_ticket *ticket,
                                      asx_capacity_ticket_state target_state,
                                      const asx_cancel_reason *cancel_reason,
                                      asx_capacity_ticket_receipt *out_receipt) {
    if (pool == NULL || ticket == NULL) return ASX_E_INVALID_ARGUMENT;
    if (!ticket_belongs_to_pool(pool, ticket)) return ASX_E_STALE_HANDLE;
    if (ticket->state == ASX_CAPACITY_TICKET_RELEASED ||
        ticket->state == ASX_CAPACITY_TICKET_REVOKED) {
        return ASX_E_OBLIGATION_ALREADY_RESOLVED;
    }
    if (ticket->state != ASX_CAPACITY_TICKET_RESERVED &&
        ticket->state != ASX_CAPACITY_TICKET_COMMITTED) {
        return ASX_E_INVALID_STATE;
    }

    if (ticket->state == ASX_CAPACITY_TICKET_RESERVED) {
        if (ticket->granted.has_memory_bytes) {
            pool->reserved_memory_bytes -= ticket->granted.memory_bytes;
        }
        if (ticket->granted.has_cpu_units) {
            pool->reserved_cpu_units -= ticket->granted.cpu_units;
        }
        if (ticket->granted.has_io_bytes) { pool->reserved_io_bytes -= ticket->granted.io_bytes; }
        if (ticket->granted.has_artifact_bytes) {
            pool->reserved_artifact_bytes -= ticket->granted.artifact_bytes;
        }
    } else {
        if (ticket->granted.has_memory_bytes) {
            pool->committed_memory_bytes -= ticket->granted.memory_bytes;
        }
        if (ticket->granted.has_cpu_units) {
            pool->committed_cpu_units -= ticket->granted.cpu_units;
        }
        if (ticket->granted.has_io_bytes) { pool->committed_io_bytes -= ticket->granted.io_bytes; }
        if (ticket->granted.has_artifact_bytes) {
            pool->committed_artifact_bytes -= ticket->granted.artifact_bytes;
        }
    }

    if (pool->live_tickets > 0u) pool->live_tickets--;
    if (target_state == ASX_CAPACITY_TICKET_RELEASED) {
        pool->total_released++;
    } else {
        pool->total_revoked++;
    }
    ticket->state = target_state;
    fill_receipt(out_receipt, ticket, target_state, cancel_reason, 1);
    return ASX_OK;
}

asx_status asx_capacity_ticket_release(asx_capacity_pool *pool, asx_capacity_ticket *ticket,
                                       asx_capacity_ticket_receipt *out_receipt) {
    return return_ticket_units(pool, ticket, ASX_CAPACITY_TICKET_RELEASED, NULL, out_receipt);
}

asx_status asx_capacity_ticket_revoke(asx_capacity_pool *pool, asx_capacity_ticket *ticket,
                                      const asx_cancel_reason *cancel_reason,
                                      asx_capacity_ticket_receipt *out_receipt) {
    asx_cancel_reason fallback;
    if (cancel_reason == NULL) {
        memset(&fallback, 0, sizeof(fallback));
        fallback.kind = ASX_CANCEL_USER;
        cancel_reason = &fallback;
    }
    return return_ticket_units(pool, ticket, ASX_CAPACITY_TICKET_REVOKED, cancel_reason,
                               out_receipt);
}

/* ------------------------------------------------------------------ */
/* Split and lend (unit-conserving child carving)                      */
/* ------------------------------------------------------------------ */

static asx_status derive_child_ticket(asx_capacity_pool *pool, asx_capacity_ticket *parent,
                                      asx_region_id target_region, asx_task_id target_task,
                                      const asx_capacity_ticket_request *req,
                                      asx_capacity_ticket *out_child,
                                      asx_capacity_ticket_refusal *out_refusal) {
    asx_capability_refusal b_refusal;
    asx_capability_budget child_grant;
    asx_status st;

    if (pool == NULL || parent == NULL || req == NULL || out_child == NULL) {
        return ASX_E_INVALID_ARGUMENT;
    }
    if (!ticket_belongs_to_pool(pool, parent)) return ASX_E_STALE_HANDLE;
    if (parent->state != ASX_CAPACITY_TICKET_RESERVED &&
        parent->state != ASX_CAPACITY_TICKET_COMMITTED) {
        return ASX_E_INVALID_STATE;
    }
    if (target_region == ASX_INVALID_ID) return ASX_E_INVALID_ARGUMENT;

    memset(&b_refusal, 0, sizeof(b_refusal));

    st = asx_capability_budget_check_supported(&req->requested, &req->requirements,
                                               pool->unsupported_dimension_mask, &b_refusal);
    if (st != ASX_OK) {
        pool->total_refused++;
        fill_refusal(out_refusal, target_region, target_task, &parent->id, req, &b_refusal);
        return st;
    }

    /* Check child slice fits strictly inside parent's remaining units. */
    st = check_parent_ticket_has_units(parent, &req->requested, &b_refusal);
    if (st != ASX_OK) {
        pool->total_refused++;
        fill_refusal(out_refusal, target_region, target_task, &parent->id, req, &b_refusal);
        return st;
    }

    child_grant = req->requested;
    if (!child_grant.has_cleanup_budget && parent->granted.has_cleanup_budget) {
        child_grant.has_cleanup_budget = 1u;
        child_grant.cleanup_budget = parent->granted.cleanup_budget;
    }
    if (child_grant.has_cleanup_budget && parent->granted.has_cleanup_budget) {
        child_grant.cleanup_budget =
            asx_budget_meet(&parent->granted.cleanup_budget, &child_grant.cleanup_budget);
    }

    st = asx_capability_budget_validate(&child_grant, &req->requirements, &b_refusal);
    if (st != ASX_OK) {
        pool->total_refused++;
        fill_refusal(out_refusal, target_region, target_task, &parent->id, req, &b_refusal);
        return st;
    }

    /* Deduct carved units from parent so parent.granted + child.granted == old parent.granted. */
    if (child_grant.has_memory_bytes) parent->granted.memory_bytes -= child_grant.memory_bytes;
    if (child_grant.has_cpu_units) parent->granted.cpu_units -= child_grant.cpu_units;
    if (child_grant.has_io_bytes) parent->granted.io_bytes -= child_grant.io_bytes;
    if (child_grant.has_artifact_bytes) {
        parent->granted.artifact_bytes -= child_grant.artifact_bytes;
    }

    /* Advance next_child_seq ONLY after admission succeeds (Rust capacity_ticket.rs:510). */
    if (parent->next_child_seq < UINT64_MAX) parent->next_child_seq++;
    pool->live_tickets++;

    memset(out_child, 0, sizeof(*out_child));
    out_child->id =
        ticket_id_child(&parent->id, target_region, target_task, parent->next_child_seq);
    out_child->has_parent_id = 1;
    out_child->parent_id = parent->id;
    out_child->owner_region = target_region;
    out_child->owner_task = target_task;
    out_child->granted = child_grant;
    out_child->requirements = req->requirements;
    out_child->work_kind = req->work_kind;
    out_child->reason = req->reason;
    out_child->next_child_seq = 0u;
    out_child->state = parent->state;
    out_child->pool_generation = pool->generation;
    return ASX_OK;
}

asx_status asx_capacity_ticket_split(asx_capacity_pool *pool, asx_capacity_ticket *parent,
                                     const asx_capacity_ticket_request *req,
                                     asx_capacity_ticket *out_child,
                                     asx_capacity_ticket_refusal *out_refusal) {
    if (parent == NULL) return ASX_E_INVALID_ARGUMENT;
    return derive_child_ticket(pool, parent, parent->owner_region, parent->owner_task, req,
                               out_child, out_refusal);
}

asx_status asx_capacity_ticket_lend(asx_capacity_pool *pool, asx_capacity_ticket *parent,
                                    asx_region_id target_region, asx_task_id target_task,
                                    const asx_capacity_ticket_request *req,
                                    asx_capacity_ticket *out_child,
                                    asx_capacity_ticket_refusal *out_refusal) {
    return derive_child_ticket(pool, parent, target_region, target_task, req, out_child,
                               out_refusal);
}

asx_status asx_capacity_ticket_unreleased_receipt(asx_capacity_ticket *ticket,
                                                  asx_capacity_ticket_receipt *out_receipt) {
    if (ticket == NULL || out_receipt == NULL) return ASX_E_INVALID_ARGUMENT;
    if (ticket->state != ASX_CAPACITY_TICKET_RESERVED &&
        ticket->state != ASX_CAPACITY_TICKET_COMMITTED &&
        ticket->state != ASX_CAPACITY_TICKET_UNRELEASED) {
        return ASX_E_INVALID_STATE;
    }
    ticket->state = ASX_CAPACITY_TICKET_UNRELEASED;
    fill_receipt(out_receipt, ticket, ASX_CAPACITY_TICKET_UNRELEASED, NULL, 0);
    return ASX_OK;
}
