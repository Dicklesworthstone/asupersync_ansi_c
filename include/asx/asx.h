/*
 * asx.h — asupersync ANSI C runtime: umbrella public header
 *
 * Usage:
 *   #include <asx/asx.h>
 *
 * This is the single public entry point for the asx runtime API.
 * Include this header to access all public types and functions.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef ASX_ASX_H
#define ASX_ASX_H

/* Version information */
#define ASX_API_VERSION_MAJOR 0
#define ASX_API_VERSION_MINOR 1
#define ASX_API_VERSION_PATCH 0

/* Symbol visibility (provides ASX_API) */
#include <asx/asx_export.h>

/* ABI stability contract and versioning */
#include <asx/asx_abi.h>
/* Note: asx/abi/wasm_abi.h is included separately for WASM targets
 * as it redefines some types for the WASM ABI boundary. */

/* Configuration and profile selection */
#include <asx/asx_config.h>

/* Status and error codes */
#include <asx/asx_status.h>

/* Handle types and packing helpers */
#include <asx/asx_ids.h>

/* Capability context and structured concurrency */
#include <asx/cx/capacity_ticket.h>
#include <asx/cx/cx.h>
#include <asx/cx/scope.h>

/* Core semantic types */
#include <asx/core/budget.h>
#include <asx/core/cancel.h>
#include <asx/core/channel.h>
#include <asx/core/circuit_breaker.h>
#include <asx/core/cleanup.h>
#include <asx/core/combinator.h>
#include <asx/core/combinator2.h>
#include <asx/core/epoch.h>
#include <asx/core/ghost.h>
#include <asx/core/outcome.h>
#include <asx/core/resource.h>
#include <asx/core/symbol.h>
#include <asx/core/transition.h>

/* Codec abstraction and canonical fixture schema */
#include <asx/codec/codec.h>
#include <asx/codec/equivalence.h>
#include <asx/codec/schema.h>

/* Security and audit surface */
#include <asx/security/audit.h>
#include <asx/security/security.h>

/* Byte buffer and I/O adapters */
#include <asx/bytes/buf.h>
#include <asx/bytes/codec.h>
#if !defined(ASX_PROFILE_BROWSER) || ASX_HAS_BROWSER_IO
#include <asx/bytes/io_adapter.h>
#endif

/* Channel families (MPSC, oneshot, broadcast, watch, session) */
#include <asx/core/adaptive.h>
#include <asx/core/affinity.h>
#include <asx/core/broadcast.h>
#include <asx/core/oneshot.h>
#include <asx/core/session.h>
#include <asx/core/watch.h>

/* Synchronization primitives */
#include <asx/sync/barrier.h>
#include <asx/sync/contended_mutex.h>
#include <asx/sync/mutex.h>
#include <asx/sync/notify.h>
#include <asx/sync/once.h>
#include <asx/sync/pool.h>
#include <asx/sync/rwlock.h>
#include <asx/sync/semaphore.h>

/* Time families */
#include <asx/time/deadline.h>
#include <asx/time/sleep.h>
#include <asx/time/timer_wheel.h>

/* Stream family */
#include <asx/stream/stream.h>

/* Network surface */
#include <asx/net/distributed.h>
#include <asx/net/http.h>
#include <asx/net/net.h>
#include <asx/net/pipe.h>
#include <asx/net/quic.h>
#include <asx/net/web.h>
#include <asx/net/websocket.h>
#if ASX_HAS_TLS_SURFACE
#include <asx/net/tls.h>
#endif
#if ASX_HAS_SERVER_SURFACE
#include <asx/net/server.h>
#endif
#if ASX_HAS_GRPC_SURFACE
#include <asx/net/grpc.h>
#endif
#if ASX_HAS_DATABASE_SURFACE
#include <asx/net/db.h>
#endif
#if ASX_HAS_MESSAGING_SURFACE
#include <asx/net/messaging.h>
#endif

/* Filesystem, process, and signal surfaces */
#if ASX_HAS_NATIVE_RUNTIME_SURFACES
#include <asx/fs/fs.h>
#include <asx/process/process.h>
#include <asx/signal/signal.h>
#endif

/* Actor model (GenServers), and supervision */
#include <asx/actor/actor.h>
#include <asx/actor/supervisor.h>

/* Dynamic task collection */
#include <asx/core/join_set.h>

/* Domain-specific configuration types */
#include <asx/core/config_types.h>
#include <asx/core/det_hash.h>

/* Obligation, session, session link, and record public families */
#include <asx/obligation/obligation.h>
#include <asx/record/record.h>
#include <asx/session/session.h>
#include <asx/session/session_link.h>

/* Observability, evidence, health, and monitor families */
#include <asx/evidence/evidence.h>
#include <asx/evidence_sink/evidence_sink.h>
#include <asx/link/link.h>
#include <asx/monitor/monitor.h>
#include <asx/observability/health.h>
#include <asx/observability/observability.h>

/* Encoding and decoding pipeline families */
#if !defined(ASX_PROFILE_BROWSER) || ASX_HAS_BROWSER_IO
#include <asx/decoding/decoding.h>
#include <asx/encoding/encoding.h>
#endif

/* RaptorQ erasure coding and migration/compatibility */
#include <asx/migration/migration.h>
#include <asx/raptorq/raptorq.h>

/* Planning, rewrite, and service-layer families */
#include <asx/plan/plan.h>
#include <asx/remote/remote.h>
#include <asx/service/service.h>
#include <asx/spork/spork.h>
#include <asx/transport/transport.h>

/* CLI utilities */
#if ASX_HAS_NATIVE_RUNTIME_SURFACES
#include <asx/cli/cli.h>
#endif

/* Testing infrastructure: a hosted helper (FILE, fopen, time, gmtime). A
 * build with no C library defines ASX_NO_TESTING_LOG to leave it out (the
 * freestanding wasm32 lane, tools/wasm); nothing in the library uses it. */
#ifndef ASX_NO_TESTING_LOG
#include <asx/testing/log.h>
#endif

/* Operator and testing support */
#if ASX_HAS_NATIVE_RUNTIME_SURFACES
#include <asx/app/app.h>
#endif
#include <asx/app/doctor.h>
#include <asx/app/report.h>
#include <asx/console/console.h>
#if !defined(ASX_PROFILE_BROWSER) || ASX_HAS_BROWSER_TRACE
#include <asx/tracing_compat/tracing_compat.h>
#endif

/* Runtime (walking skeleton — bd-ix8.8) */
#include <asx/runtime/adapter.h>
#include <asx/runtime/automotive_instrument.h>
#if ASX_HAS_BLOCKING_SURFACE
#include <asx/runtime/blocking.h>
#endif
#include <asx/runtime/browser_boundary.h>
#include <asx/runtime/browser_diagnostic.h>
#include <asx/runtime/builder.h>
#include <asx/runtime/config_reload.h>
#include <asx/runtime/deadline_monitor.h>
#include <asx/runtime/diagnostic.h>
#include <asx/runtime/event.h>
#include <asx/runtime/hft_instrument.h>
#include <asx/runtime/hindsight.h>
#if ASX_HAS_NATIVE_IO_DRIVER
#include <asx/runtime/io_driver.h>
#endif
#include <asx/runtime/local.h>
#include <asx/runtime/overload_catalog.h>
#include <asx/runtime/parallel.h>
#include <asx/runtime/profile_compat.h>
#include <asx/runtime/rt.h>
#include <asx/runtime/runtime.h>
#include <asx/runtime/snapshot.h>
#if !defined(ASX_PROFILE_BROWSER) || ASX_HAS_BROWSER_TRACE
#include <asx/runtime/lab.h>
#include <asx/runtime/regression_localize.h>
#include <asx/runtime/replay.h>
#include <asx/runtime/telemetry.h>
#include <asx/runtime/trace.h>
#endif
#include <asx/runtime/task_group.h>
#include <asx/runtime/vertical_adapter.h>
#include <asx/runtime/virtual_time.h>
#include <asx/runtime/waker.h>

#endif /* ASX_ASX_H */
