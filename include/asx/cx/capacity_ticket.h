/*
 * asx/cx/capacity_ticket.h — bounded capacity reservation, consumption, split,
 *                            lend, revocation, and conservation tickets
 *
 * Ports Rust's cx/capacity_ticket.rs (CapacityTicketId with deterministic
 * SplitMix64 child nonce folding, CapacityTicketWorkKind, admission request,
 * refusal, split/lend, release, revoke, and unreleased audit receipt) together
 * with zero-allocation unit-conserving capacity pools (asx_capacity_pool) so
 * siblings contending for finite CapabilityBudget dimensions obey exact
 * conservation without widening parent authority.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef ASX_CX_CAPACITY_TICKET_H
#define ASX_CX_CAPACITY_TICKET_H

#include <asx/asx_export.h>
#include <asx/asx_ids.h>
#include <asx/asx_status.h>
#include <asx/core/budget.h>
#include <asx/core/cancel.h>
#include <asx/cx/cx.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Ticket identity (Rust CapacityTicketId, cx/capacity_ticket.rs)      */
/* ------------------------------------------------------------------ */

typedef struct {
    asx_region_id owner_region;
    asx_task_id owner_task;
    uint64_t lineage; /* 0 for root tickets, parent.lineage + 1 for children */
    uint64_t nonce;   /* deterministic SplitMix64 path fold */
} asx_capacity_ticket_id;

/* Returns nonzero iff two ticket IDs are identical across all 4 fields. */
ASX_API int asx_capacity_ticket_id_eq(const asx_capacity_ticket_id *a,
                                      const asx_capacity_ticket_id *b);

/* ------------------------------------------------------------------ */
/* Work kind taxonomy (Rust CapacityTicketWorkKind)                    */
/* ------------------------------------------------------------------ */

typedef enum {
    ASX_CAPACITY_WORK_CORE_RUNTIME = 0,
    ASX_CAPACITY_WORK_AGENT_SWARM_ADMISSION = 1,
    ASX_CAPACITY_WORK_PROOF_ARTIFACT = 2,
    ASX_CAPACITY_WORK_OPERATOR_DIAGNOSTICS = 3,
    ASX_CAPACITY_WORK_OPTIONAL_BACKGROUND = 4
} asx_capacity_work_kind;

/* Stable lower-case identifier matching Rust CapacityTicketWorkKind::as_str. */
ASX_API const char *asx_capacity_work_kind_str(asx_capacity_work_kind kind);

/* ------------------------------------------------------------------ */
/* Ticket lifecycle state and terminal receipt status                  */
/* ------------------------------------------------------------------ */

typedef enum {
    ASX_CAPACITY_TICKET_EMPTY = 0,     /* uninitialized / not admitted */
    ASX_CAPACITY_TICKET_RESERVED = 1,  /* units reserved in pool, not yet committed */
    ASX_CAPACITY_TICKET_COMMITTED = 2, /* units actively consumed/committed */
    ASX_CAPACITY_TICKET_RELEASED = 3,  /* units returned cleanly to pool */
    ASX_CAPACITY_TICKET_REVOKED = 4,   /* cancelled; units returned to pool */
    ASX_CAPACITY_TICKET_UNRELEASED = 5 /* audited as leaked without release/revoke */
} asx_capacity_ticket_state;

/* Stable lower-case string for receipt/state reporting. */
ASX_API const char *asx_capacity_ticket_state_str(asx_capacity_ticket_state state);

/* ------------------------------------------------------------------ */
/* Request, refusal, and receipt value types                           */
/* ------------------------------------------------------------------ */

typedef struct {
    asx_capability_budget requested;
    asx_capability_requirements requirements;
    asx_capacity_work_kind work_kind;
    const char *reason; /* borrowed static/caller string; never freed */
} asx_capacity_ticket_request;

typedef struct {
    asx_region_id owner_region;
    asx_task_id owner_task;
    int has_parent_ticket_id;
    asx_capacity_ticket_id parent_ticket_id;
    asx_capability_budget requested;
    asx_capability_requirements requirements;
    asx_capacity_work_kind work_kind;
    const char *request_reason;
    asx_capability_refusal budget_refusal;
} asx_capacity_ticket_refusal;

typedef struct {
    asx_capacity_ticket_id ticket_id;
    int has_parent_ticket_id;
    asx_capacity_ticket_id parent_ticket_id;
    asx_region_id owner_region;
    asx_task_id owner_task;
    asx_capacity_ticket_state status;
    asx_capability_budget granted;
    asx_capability_requirements requirements;
    asx_capacity_work_kind work_kind;
    const char *reason;
    int has_cancel_reason;
    asx_cancel_reason cancel_reason;
    int obligation_leak_free; /* 1 for RELEASED/REVOKED, 0 for UNRELEASED */
    int no_ambient_authority; /* always 1 */
} asx_capacity_ticket_receipt;

/* Initialize a capacity-ticket request. */
ASX_API void asx_capacity_ticket_request_init(asx_capacity_ticket_request *req,
                                              const asx_capability_budget *requested,
                                              const asx_capability_requirements *requirements,
                                              asx_capacity_work_kind work_kind, const char *reason);

/* ------------------------------------------------------------------ */
/* Unit-conserving capacity pool and live ticket                       */
/* ------------------------------------------------------------------ */

typedef struct {
    asx_region_id owner_region;
    asx_capability_budget envelope; /* immutable ceiling */
    uint8_t unsupported_dimension_mask;
    uint64_t reserved_memory_bytes;
    uint64_t committed_memory_bytes;
    uint64_t reserved_cpu_units;
    uint64_t committed_cpu_units;
    uint64_t reserved_io_bytes;
    uint64_t committed_io_bytes;
    uint64_t reserved_artifact_bytes;
    uint64_t committed_artifact_bytes;
    uint64_t next_admission_seq; /* monotonic root admission sequence */
    uint32_t live_tickets;       /* RESERVED + COMMITTED */
    uint32_t total_reserved;
    uint32_t total_committed;
    uint32_t total_released;
    uint32_t total_revoked;
    uint32_t total_refused;
    uint32_t generation; /* nonzero when initialized */
} asx_capacity_pool;

typedef struct {
    asx_capacity_ticket_id id;
    int has_parent_id;
    asx_capacity_ticket_id parent_id;
    asx_region_id owner_region;
    asx_task_id owner_task;
    asx_capability_budget granted;
    asx_capability_requirements requirements;
    asx_capacity_work_kind work_kind;
    const char *reason;
    uint64_t next_child_seq; /* advanced only on successful split/lend */
    asx_capacity_ticket_state state;
    uint32_t pool_generation;
} asx_capacity_ticket;

/* Initialize a capacity pool bounded by `envelope` (and optional
 * `unsupported_dimension_mask` combined with ASX_CAPABILITY_UNSUPPORTED_DIMENSIONS).
 * Rejects unsupported dimensions before initializing the pool. */
ASX_API ASX_MUST_USE asx_status asx_capacity_pool_init(asx_capacity_pool *pool,
                                                       asx_region_id owner_region,
                                                       const asx_capability_budget *envelope,
                                                       uint8_t unsupported_dimension_mask,
                                                       asx_capability_refusal *refusal);

/* Initialize a capacity pool narrowed from `cx`'s capability budget via
 * plan_child (cannot widen parent authority). */
ASX_API ASX_MUST_USE asx_status asx_capacity_pool_init_from_cx(
    asx_capacity_pool *pool, const asx_cx *cx, const asx_capability_budget *child_envelope,
    const asx_capability_requirements *requirements, uint8_t unsupported_dimension_mask,
    asx_capability_refusal *refusal);

/* Compute remaining unreserved, uncommitted capacity per bounded dimension. */
ASX_API ASX_MUST_USE asx_status asx_capacity_pool_available(const asx_capacity_pool *pool,
                                                            asx_capability_budget *out_available);

/* Conservation invariant check:
 *   1. For every bounded dimension, reserved + committed <= limit (no overflow).
 *   2. When live_tickets == 0, every reserved and committed counter is 0.
 * Returns 1 if conserved, 0 otherwise. */
ASX_API int asx_capacity_pool_is_conserved(const asx_capacity_pool *pool);

/* Reserve capacity units from `pool` under explicit `cx` authority.
 * - Fails closed (zero mutation) if cx is invalid or cancelled (ASX_E_CANCELLED),
 *   if any dimension is unsupported (ASX_E_CAPABILITY_BUDGET_REFUSED / UNSUPPORTED),
 *   if req attempts to widen cx's capability envelope (ASX_E_PERMISSION_DENIED),
 *   or if pool lacks sufficient available units (ASX_E_CAPABILITY_BUDGET_REFUSED). */
ASX_API ASX_MUST_USE asx_status asx_capacity_pool_reserve(asx_capacity_pool *pool, const asx_cx *cx,
                                                          const asx_capacity_ticket_request *req,
                                                          asx_capacity_ticket *out_ticket,
                                                          asx_capacity_ticket_refusal *out_refusal);

/* Commit a RESERVED ticket into COMMITTED state.
 * Fails closed with ASX_E_CANCELLED if `cx` is non-NULL and cancelled; fails
 * with ASX_E_OBLIGATION_ALREADY_RESOLVED / ASX_E_INVALID_STATE if ticket is
 * already committed, released, or revoked. */
ASX_API ASX_MUST_USE asx_status
asx_capacity_ticket_commit(asx_capacity_pool *pool, const asx_cx *cx, asx_capacity_ticket *ticket,
                           asx_capacity_ticket_receipt *out_receipt);

/* Release a RESERVED or COMMITTED ticket, returning its units to `pool` and
 * emitting a leak-free receipt. Double release fails with
 * ASX_E_OBLIGATION_ALREADY_RESOLVED without double-returning units. */
ASX_API ASX_MUST_USE asx_status asx_capacity_ticket_release(
    asx_capacity_pool *pool, asx_capacity_ticket *ticket, asx_capacity_ticket_receipt *out_receipt);

/* Revoke a RESERVED or COMMITTED ticket with an explicit cancel reason,
 * returning its units to `pool` and emitting a leak-free receipt. */
ASX_API ASX_MUST_USE asx_status asx_capacity_ticket_revoke(
    asx_capacity_pool *pool, asx_capacity_ticket *ticket, const asx_cancel_reason *cancel_reason,
    asx_capacity_ticket_receipt *out_receipt);

/* Split a live ticket into a child ticket for the same owner by carving units
 * strictly out of `parent->granted` (exact conservation: parent + child ==
 * old parent; refuses widening without mutating parent or next_child_seq). */
ASX_API ASX_MUST_USE asx_status asx_capacity_ticket_split(asx_capacity_pool *pool,
                                                          asx_capacity_ticket *parent,
                                                          const asx_capacity_ticket_request *req,
                                                          asx_capacity_ticket *out_child,
                                                          asx_capacity_ticket_refusal *out_refusal);

/* Lend a child slice of a live ticket to an explicit `(target_region, target_task)`
 * owner with the same unit-conserving deduction and deterministic nonce fold. */
ASX_API ASX_MUST_USE asx_status asx_capacity_ticket_lend(
    asx_capacity_pool *pool, asx_capacity_ticket *parent, asx_region_id target_region,
    asx_task_id target_task, const asx_capacity_ticket_request *req, asx_capacity_ticket *out_child,
    asx_capacity_ticket_refusal *out_refusal);

/* Produce a fail-closed audit receipt for an unreleased active ticket
 * (obligation_leak_free == 0). */
ASX_API ASX_MUST_USE asx_status asx_capacity_ticket_unreleased_receipt(
    asx_capacity_ticket *ticket, asx_capacity_ticket_receipt *out_receipt);

#ifdef __cplusplus
}
#endif

#endif /* ASX_CX_CAPACITY_TICKET_H */
