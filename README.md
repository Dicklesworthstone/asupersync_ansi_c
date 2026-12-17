# asupersync ANSI C (`asx`)

<div align="center">
  <img src="asupersync_ani_c_illustration.webp" alt="asupersync ANSI C (asx) - portable deterministic runtime in ANSI C">
</div>

<div align="center">

![C99](https://img.shields.io/badge/C-C99-00599C)
![No external deps](https://img.shields.io/badge/dependencies-none-brightgreen)
![Deterministic replay](https://img.shields.io/badge/replay-deterministic-orange)
![Public API declarations](https://img.shields.io/badge/public%20API-2%2C254%20declarations-blue)
![C test programs](https://img.shields.io/badge/tests-238%20programs-brightgreen)
![9 profiles](https://img.shields.io/badge/profiles-9%20deployment%20targets-blue)
[![License: MIT+Rider](https://img.shields.io/badge/License-MIT%2BOpenAI%2FAnthropic%20Rider-blue.svg)](./LICENSE)

</div>

Portable, dependency-free async runtime in ANSI C with deterministic replay, strict resource contracts, and 9 deployment profiles spanning servers to low-cost routers. <!-- fact:api_declarations -->2,254<!-- /fact --> exported `ASX_API` declarations across <!-- fact:header_families -->38<!-- /fact --> public header families, backed by <!-- fact:test_programs -->238<!-- /fact --> C test programs across unit, invariant, vignette, e2e, conformance, fuzz, and formal layers.

<div align="center">
<h3>Quick Source Build</h3>

```bash
git clone https://github.com/Dicklesworthstone/asupersync_ansi_c.git
cd asupersync_ansi_c
make build
make test
```

</div>

## TL;DR

**The Problem:** Most C async runtimes force a tradeoff: speed without safety guarantees, or safety via heavyweight dependencies and platform lock-in. Embedded targets (routers, gateways, edge appliances) make this worse with hard memory limits and fragile storage. When something goes wrong, you can't reproduce it.

**The Solution:** `asx` ports the core of asupersync's semantics to ANSI C: region/task/obligation lifecycle, structured cancellation, budgets, channels, synchronization, task groups and actors, plus deterministic replay, fixed-size arenas that fail with explicit errors instead of degrading, and build profiles from servers to router-class targets. It is a partial port, and parity is measured rather than assumed: `make conformance` runs scenarios captured from asupersync's LabRuntime through the C runtime and compares the results exactly, and CI runs seeded Rust-vs-C differential fuzzing on every push. Surfaces the scenario language cannot express (networking, files, processes, HTTP) are not parity-checked. In a deterministic build, the same scenario and seed reproduce the same run.

### Status against asupersync (Rust)

The port targets asupersync commit `5e60b1c4c` (2026-10).

- **Compared with the Rust runtime, and matching:**
  - `make conformance` runs <!-- fact:rust_fixtures -->363<!-- /fact --> scenarios captured from asupersync's `LabRuntime` (`fixtures/rust_reference_v2`) through the C runtime. Each must match the capture's trace class, final snapshot, step observations and lab dispatch order. Checked obligation handoff is included: same-region quota reuse, cross-region ownership changes, chained transfers, refusals and destination-body token drop.
  - CI also generates 200 scenarios on every push and compares the two runtimes live (`make fuzz-differential`, seed 9).
  - It checks that the two trace canonicalizers agree on 100,000 random traces (`make canon-differential`).
  - It compares the kernel constants and defaults no scenario observes, such as cancel-kind tables, budgets, the timer limit, supervision defaults and lab batch sizes, with Rust's (`make check-rust-constants`). `twin_run` reads Rust's values from the pinned crate into `schemas/rust_kernel_constants.json`. Each value matches or is declared n/a with a reason; the gate keeps no list of accepted differences.
  - Covered areas: region/task/obligation lifecycle, cancellation and masking, budgets, mpsc/oneshot/broadcast/watch channels, mutex/rwlock/semaphore/notify/barrier, task groups (join_all, race with a deadline, first_ok, quorum), region admission limits, GenServers (cast, call, stop, cancellation and the mailbox drain) and managed supervisors (one_for_one, one_for_all and rest_for_one restarts, restart intensity and backoff, stop or escalate when the limit is reached). All of it runs under the lab's single-worker dispatch model.
- **Known differences, open:** none in what the scenario language expresses ([`docs/SCENARIO_DSL_V2.md`](docs/SCENARIO_DSL_V2.md) §7 lists the closed ones). That bounds the claim to the language's reach. The Variant and Partial rows of [`docs/C_REFINEMENT_MAP.md`](docs/C_REFINEMENT_MAP.md) list the rest rule by rule: rulings where C follows Rust against the formal spec (mask nesting depth, when a region enters Draining), liveness properties with finite-run evidence only, laws without combinator-level tests, and capability checks that exist only on the opt-in Cx layer. The two owner-decision drifts the 2026-10-12 audit found, the leak-response default and the cancel-kind ordinals, are closed (DEC-007, DEC-006).
- **Live POSIX I/O parity (independent of the deterministic LabRuntime DSL):** `tools/conformance/native_io_parity.c` and `tools/conformance/native_io_parity_rust.rs` compare bounded TCP loopback (short transfers, EOF, deadline timeout, wakeup race), real file I/O, subprocesses, and HTTP loopback against Rust on Linux (`epoll` and `poll`) and macOS (`kqueue` and `poll`), with strict no-substitution backend verification and open-FD leak checks.
- **Not ported:**
  - actors: the plain Rust `Actor` trait (GenServer mailboxes, system messages, overflow policies `REJECT`/`DROP_OLDEST`/`DROP_NEW`, names, monitors, and links are ported and unit/conformance tested);
  - supervision: supervisor-level `ManagedSupervisorError::Cleanup` mapping and the legacy boot-only `CompiledSupervisor::spawn` path (dynamic child addition via `asx_supervisor_add_child`, shared restart domains via `asx_shared_restart_domain`, and child `shutdown_budget` enforcement on region finalizers are ported);
  - I/O: IOCP and io_uring reactors (fail closed as unavailable), and Windows native I/O (`epoll` on Linux, `kqueue` on macOS/BSD, and `poll` on POSIX are implemented, runtime-selectable via `asx_posix_hooks_install_backend`, and guarded against silent substitution).

  The module-by-module accounting is in [`docs/RUST_EXPORTED_SURFACE_INVENTORY.md`](docs/RUST_EXPORTED_SURFACE_INVENTORY.md) §11 and, per semantic unit, in [`docs/FEATURE_PARITY.md`](docs/FEATURE_PARITY.md).

### Why Use `asx`?

| Feature | What It Gives You |
|---|---|
| **<!-- fact:api_declarations -->2,254<!-- /fact --> exported `ASX_API` declarations across <!-- fact:header_families -->38<!-- /fact --> header families** | Async runtime API: scheduler, channels, sync primitives, actors, combinators, timers, codecs, diagnostics, and more |
| **No external dependencies** | Pure C runtime core; ships into constrained and audited environments unchanged |
| **Deterministic replay and trace hashing** | Deterministic builds replay a scenario exactly from its seed and input; trace digests let you diff behavior across builds, profiles, and codec modes |
| **Structured cancellation with witness protocol** | 11 cancel kinds with severity lattice, witness phase tracking, and cleanup budgets (advisory as in Rust; an opt-in hard bound) |
| **Async combinators** | Poll-based join, race, select, timeout, retry, bracket, pipeline, quorum, first-ok, hedge and map-reduce (plus race and retry with a timeout), and bulkhead and rate-limit admission counters |
| **Circuit breaker and epoch-based execution** | Failure containment with open/half-open/closed states; phase-scoped execution with barrier triggers |
| **Dual codecs (JSON + binary)** | JSON for debugging and diffing, binary for compact encoding; both encode the same canonical fixture model, and round trips through each are checked to agree |
| **<!-- fact:status_codes -->55<!-- /fact --> typed error codes with recovery guidance** | Each error has a category, recoverability class, recovery action, and backoff hints |
| **Resource contracts instead of silent degradation** | Explicit memory/queue/timer ceilings with deterministic failure taxonomy per resource class (R1/R2/R3) |
| **9 deployment profiles** | CORE, POSIX, WIN32, FREESTANDING, EMBEDDED_ROUTER, HFT, AUTOMOTIVE, PARALLEL, BROWSER |
| **<!-- fact:test_programs -->238<!-- /fact --> tracked C test programs across 7 categories** | <!-- fact:test_unit -->174<!-- /fact --> unit, <!-- fact:test_e2e -->24<!-- /fact --> e2e, <!-- fact:test_invariant -->3<!-- /fact --> invariant, <!-- fact:test_vignettes -->12<!-- /fact --> vignette, <!-- fact:test_conformance -->6<!-- /fact --> conformance, <!-- fact:test_fuzz -->5<!-- /fact --> fuzz, and <!-- fact:test_formal -->14<!-- /fact --> formal files in the current tree |
| **Cross-profile checks** | Profiles are meant to change limits and defaults, never semantics. `make profile-parity` executes every Rust-captured fixture under CORE, POSIX, FREESTANDING, EMBEDDED_ROUTER, HFT, AUTOMOTIVE, PARALLEL and BROWSER builds, each compared with the same Rust captures; CI also runs them under EMBEDDED_ROUTER on five ISAs (QEMU) and on 32-bit x86 |

The current repository is library-first: it ships the static library, public
headers, tests, examples, release-packaging machinery, the in-tree
`scripts/install.sh` helper, and a convenience CLI build target (`make cli`).
`make install` still installs the library and headers only; the `asx` CLI is an
in-tree convenience binary rather than the default installed artifact.

## Quick Repository Workflow

```bash
# 1) Build the static library with strict warnings-as-errors
make build

# 2) Run the current local test gate
make test

# 3) Check fixture integrity and recorded codec/profile digests
make fixture-integrity
make codec-equivalence
make profile-parity
# Rust parity: every Rust-captured fixture in fixtures/rust_reference_v2 is
# executed through the C runtime and compared (blocking in CI)
make conformance
# Seeded differential fuzzing against asupersync itself (builds twin_run)
make fuzz-differential FUZZ_V2_SEED=1 FUZZ_V2_COUNT=100

# 4) Produce deterministic release bundles (libasx.a + headers/docs)
make release-artifacts RELEASE_VERSION=0.1.0 RELEASE_TARGET=linux-x86_64 PROFILE=CORE CODEC=BIN DETERMINISTIC=1
```

## C API Quick Start

```c
#include <asx/asx.h>

static asx_status noop_poll(void *user_data, asx_task_id self) {
    (void)user_data;
    (void)self;
    return ASX_OK;
}

int main(void) {
    asx_runtime rt;
    asx_runtime_config cfg;
    asx_runtime_hooks hooks;
    asx_region_id rid;
    asx_task_id tid;
    asx_budget budget;
    asx_status st;

    st = asx_runtime_config_init(&cfg);
    if (st != ASX_OK) return 1;
    st = asx_runtime_hooks_init(&hooks);
    if (st != ASX_OK) return 1;

    st = asx_runtime_init(&rt, &cfg, &hooks);
    if (st != ASX_OK) return 1;

    st = asx_region_open(&rt, &rid);
    if (st != ASX_OK) {
        asx_runtime_shutdown(&rt);
        return 1;
    }

    st = asx_task_spawn(rid, noop_poll, NULL, &tid);
    if (st != ASX_OK) {
        asx_runtime_shutdown(&rt);
        return 1;
    }

    budget = asx_budget_from_polls(64u);
    st = asx_scheduler_run(rid, &budget);
    asx_runtime_shutdown(&rt);
    return st == ASX_OK ? 0 : 2;
}
```

See `examples/` for more: channel flow, actor supervision, cancellation draining, timers and budgets, trace replay, browser boundary, and network surface demos.

A runtime object names its kernel: `asx_region_open(&rt, &rid)` opens the
region in the kernel `rt` holds, and `asx_runtime_reset(&rt)` clears it. A
zeroed `asx_runtime` is the library's static kernel (tag 0). By default there
is one kernel (`ASX_MAX_RUNTIMES` 1): every init while it is active, including
reinitializing the active object, returns `ASX_E_INVALID_STATE`, preserving the
active work, hooks and destination object. Shut down the active runtime or
explicitly reset the raw kernel before starting a replacement.

The kernel's region, task and obligation arenas are one storage block. By
default it is the library's static block, as before. A runtime can instead be
given its own, with `asx_runtime_config.storage` and `storage_size`: a block of
at least `asx_runtime_storage_size()` bytes aligned to
`asx_runtime_storage_align()`, which init zeroes and the runtime keeps until
shutdown. A block that is too small, misaligned, without its size or the
library's own is refused before anything is bound or reset, and a refused init
never rebinds a live runtime. With `ASX_MAX_RUNTIMES` above 1 a second runtime
with its own storage block is admitted, and its handles carry its tag, so the
first runtime's lookups answer `ASX_E_NOT_FOUND` for them. The virtual clock,
entropy stream, scheduler, timer wheel, trace, wakers, synchronization
primitives and the mpsc, oneshot and watch channels are the runtime's own.
Hooks, the io backend and the cancel chain limits are process-wide and must
equal the live runtime's; broadcast and session channels, actors,
supervisors, links, monitors, the lab and parallel modes and the native
adapters still are too, so a second init
while one holds state, and the acquisition of such state while two runtimes are
live, answer `ASX_E_INVALID_STATE` with `asx_runtime_last_refusal_reason()`
naming the subsystem. Threading them is the remaining work of `bd-9kll.3.20`.

## Design Philosophy

1. **Semantics first, mechanics second**
   The runtime never trades away lifecycle correctness, cancellation semantics, or obligation linearity for speed hacks. State machines are explicit. Transitions are validated.

2. **Determinism is a feature, not a debug trick**
   Reproducibility is part of the contract. In a deterministic build (`DETERMINISTIC=1`, the default), a run depends only on its scenario and seed: replaying with the same seed reproduces it, and trace digests are stable across runs. Live builds take time, entropy and I/O from the OS, so they cannot be replayed this way.

3. **Resource pressure must be explicit**
   In constrained systems, "best effort" often means undefined behavior. `asx` uses deterministic exhaustion and failure-atomic boundaries. Arena sizes are fixed at build time, and every resource class (R1/R2/R3) publishes concrete limits.

4. **Portable core, specialized adapters**
   Core logic is platform-neutral ANSI C. OS- or device-specific behavior lives behind profile/platform adapters. CI builds and tests it on Linux with GCC and Clang, on five router-class ISAs under QEMU, on 32-bit x86, and on Windows with MSVC (deterministic builds; Windows has no native I/O yet). A Cortex-M4 and a RISC-V 32 bare-metal image replay 331 of the conformance fixtures under qemu-system and print the host's digests (`make test-baremetal-qemu`, the `baremetal-qemu` job; footprints in "Measured footprint"), and musl builds of the library for big-endian MIPS and aarch64 replay the same fixtures under qemu-user (`make test-musl-qemu`, the `musl-qemu` job); the other `make cross-baremetal-*` targets are builds CI does not run.

5. **Evidence-gated optimization**
   Performance work requires baseline artifacts, hotspot evidence, semantic proof, and rollback path. Instrumentation modules for latency histograms, jitter tracking, and deadline/watchdog compliance (aimed at the HFT and automotive profiles) record the samples an application feeds them.

## How `asx` Compares

| Capability | `asx` | Ad-hoc C event loops | Generic async frameworks | Rust asupersync |
|---|---|---|---|---|
| Region/task/obligation semantic model | Core ported; parity measured against Rust-captured scenarios | Usually absent | Partial/varies | Reference implementation |
| Structured cancellation (11 kinds, witness protocol) | Built-in | Manual | Framework-specific | Built-in |
| Deterministic replay hash chain | Built-in (deterministic builds) | No | Rare | Built-in (lab runtime) |
| Strict OOM/exhaustion semantics | Fixed build-time arenas, explicit exhaustion errors | No | Framework-specific | Heap-allocated |
| Async combinators (join/race/select/retry/bracket) | Built-in | DIY | Varies | Built-in |
| Circuit breaker + epoch scoping | Built-in | No | Sometimes | Built-in |
| Native I/O reactors | epoll/poll(2), POSIX live builds only | DIY | Varies | epoll, kqueue, io_uring, Windows, browser |
| Zero external runtime deps | Yes (C library and OS APIs only) | Yes | Usually no | No (crate dependencies) |
| Embedded router profile (OpenWrt/QEMU) | Yes | DIY | Usually too heavy | No router profile |
| HFT tail-latency instrumentation | Built-in module (application-fed) | No | No | Metrics histograms, no HFT profile |
| Automotive deadline/watchdog compliance | Built-in module (application-fed) | No | No | Deadline monitor, no watchdog gate |
| Rust parity conformance suite | Yes | N/A | N/A | N/A |
| Formal methods | Exhaustive state-machine and algebraic property tests (CBMC-ready harnesses, CBMC not run) | No | Rare | Lean and TLA+ models (`formal/`) |

**Use `asx` when you need:**
- hard behavioral guarantees in plain C,
- deterministic, seed-driven reproduction of scenarios,
- embedded builds that keep the same kernel semantics (native OS I/O is compiled only into the POSIX profile today),
- one codebase that builds for 9 profiles from HFT to routers.

**Use alternatives when you need:**
- rapid app scaffolding over strict semantic control,
- large existing ecosystem integrations that outweigh runtime guarantees.

## Installation

The current repository ships:
- the static library `libasx.a`
- public headers under `include/asx/`
- the in-tree installer helper `scripts/install.sh`
- the in-tree convenience CLI target `make cli` (builds `build/bin/asx`)
- examples, tests, fixtures, and deterministic release packaging

The current repository does not ship:
- package-manager metadata that makes `brew install asx` / `apt install asx`
  / `opkg install asx` true for this repo by itself
- a default `make install` path that installs the `asx` CLI binary

### 1) From Source

```bash
git clone https://github.com/Dicklesworthstone/asupersync_ansi_c.git
cd asupersync_ansi_c
make release
sudo make install

# Convenience profile lanes
make build-browser
make build-parallel  # PARALLEL profile build with real atomics (lanes still run on one thread)
```

`make install` currently installs the static library plus public headers under
`$(PREFIX)`; it does not install a CLI binary.

If you want the in-tree convenience CLI as well, build it explicitly:

```bash
make cli
./build/bin/asx help
```

If you want a one-step source install helper for the library surface, the
repository also ships:

```bash
./scripts/install.sh [--prefix=/usr/local]
```

The helper installs a release build (`-O2 -DNDEBUG`, profile CORE, JSON codec,
deterministic). Compile applications with `-DNDEBUG -DASX_CODEC_JSON` (profile
CORE and determinism are the header defaults): without `-DNDEBUG` the headers
select the debug configuration, and a build with no codec macro is not the
JSON codec, so the runtime returns `ASX_E_CONFIG_MISMATCH`.

### 2) Release Artifacts

```bash
make release-artifacts RELEASE_VERSION=0.1.0 RELEASE_TARGET=linux-x86_64 PROFILE=CORE CODEC=BIN DETERMINISTIC=1
make release-artifacts RELEASE_VERSION=0.1.0 RELEASE_TARGET=source RELEASE_KIND=source
```

A binary artifact is a release build (`-O2 -DNDEBUG`) of the profile, codec and
determinism recorded under `build` in its `.provenance.json` (above: CORE,
`BIN`, deterministic). A program that links its `libasx.a` must be compiled for
the same identity: `-DNDEBUG -DASX_CODEC_BIN` for these artifacts (add
`-DASX_PROFILE_<profile>` and `-DASX_DETERMINISTIC=<0|1>` when they are not the
header defaults). A mismatch is refused, not tolerated: the checked
initializers (`asx_runtime_config_init`, `asx_runtime_hooks_init`,
`asx_runtime_init`) return `ASX_E_CONFIG_MISMATCH`, so print the status of each
(`asx_status_name`). `make release-install-smoke` compiles its consumer from the
provenance against the unpacked artifact.

### 3) Cross-Compile for Embedded Targets

What CI runs: the library, the unit suite and the Rust-fixture replay, built with
Debian glibc cross compilers and executed under QEMU for mipsel, mips, armv7,
aarch64 and riscv64 (`make test-unit TARGET=<triplet> PROFILE=EMBEDDED_ROUTER`
and `make conformance TARGET=<triplet> PROFILE=EMBEDDED_ROUTER`), plus
`make ci-embedded-matrix` (mipsel, armv7 and aarch64 builds with the Debian
compilers, since no OpenWrt SDK is on the CI runner's `PATH`). The commands
below are the Makefile's entry points
for OpenWrt musl and bare-metal builds. No CI job runs them, so they are
untested here: they need the named toolchain on `PATH` and may need changes.

```bash
# mipsel OpenWrt
make release TARGET=mipsel-openwrt-linux-musl

# armv7 OpenWrt
make release TARGET=armv7-openwrt-linux-muslgnueabi

# Bare-metal ARM Cortex-M4 (freestanding)
make cross-baremetal-arm-m4-free

# Bare-metal RISC-V 32 (router profile)
make cross-baremetal-riscv32-router
```

## Quick Start

1. Build the library:
```bash
make build
```
2. Run the default local verification lane:
```bash
make test
```
3. Run the fixture and recorded-digest gates:
```bash
make fixture-integrity
make codec-equivalence
make profile-parity
```
4. Explore runnable examples and API walkthroughs:
```bash
ls examples
ls tests/vignettes
```

## Subsystem Overview

The main subsystem families are below. Their public headers live under `include/asx/` (channels and parts of the kernel under `core/` and `runtime/`), and their unit tests under `tests/unit/`.

| Subsystem | Purpose |
|---|---|
| **core** | Fundamental types: IDs, outcomes, budgets, symbols, cancellation, ghost monitors, combinators, epochs, circuit breakers |
| **runtime** | Wake-driven scheduler (park/wake, task timers, join/watch), lifecycle engine, budgets, obligation holders and leak policy, cancel masking, task groups (race/join/first-ok/quorum with loser drain), builder, blocking pool, readiness reactor and I/O driver, deadline monitor, waker system, virtual time, telemetry, diagnostics, HFT/automotive instrumentation |
| **channel** | Bounded MPSC, oneshot, broadcast, watch channels, and session endpoints |
| **sync** | Mutex, rwlock, semaphore, barrier (N-way rendezvous with leader election), once, notify |
| **actor** | GenServers (task, mpsc mailbox, cast/call/stop/join, drain on cancel) and managed supervisors (child generations in regions of their own, restart strategies, intensity, backoff, escalation) |
| **cx** | Capability context and structured concurrency scoping |
| **codec** | JSON + binary codecs with equivalence checking and schema validation |
| **time** | Deadline abstraction, sleep primitives, timer wheel with generation-safe handles |
| **stream** | Poll-based async iterators and streaming combinators |
| **bytes** | Buffer management, codec bridges, I/O adapters |
| **security** | Ambient-authority audit catalog, authenticated symbols and security contexts, crypto primitives (SHA-1/256/512, HMAC-SHA256, HKDF-SHA256, constant-time compare, Base64/hex, whitening of a caller-supplied entropy source) |
| **net** | TCP/UDP over in-memory or native sockets, DNS (getaddrinfo on the blocking pool), HTTP/1.1 server/client, WebSocket (RFC 6455), a TLS provider interface (no real provider ships, see Limitations) |
| **db, quic, grpc, messaging, distributed, transport, remote** | Lab models, not features: in-memory stand-ins for a database, QUIC, gRPC, a message broker, a distributed runtime, transports and remote execution, with no wire protocol and no peer. See "Lab Models" |
| **raptorq** | RFC 6330 fountain-code encoder/decoder (its unit tests match golden vectors from the crates.io `raptorq` 2.0.1 crate) |
| **fs** | Files and directories: in-memory model, plus native POSIX backend |
| **process** | Child processes: spawn, stdio pipes, exit status, kill/reap (native POSIX backend) |
| **signal** | Signal subscriptions with task wakeups; graceful shutdown on SIGTERM/SIGINT |
| **obligation** | Structured obligation lifecycle (reserve/commit/abort/leak tracking) |
| **session** | Bidirectional session endpoints |
| **session_link** | Long-lived request/response coordination over a session pair |
| **record** | Event-log and snapshot grouping for audit/replay |
| **evidence** | Evidence collection and severity-based classification |
| **evidence_sink** | Evidence aggregation with pass/warn/fail verdict derivation |
| **health** | Runtime health evaluation with threshold-based policy |
| **observability** | Observability snapshots and instrumentation hooks |
| **plan** | Planning and rewrite operations |
| **app** | Application utilities: doctor diagnostics, reporting |
| **console** | Console I/O and formatting |
| **tracing_compat** | Tracing compatibility layer for integration with external systems |
| **platform** | POSIX, Win32, and freestanding adapters |

## Lab Models

Seven surfaces are deterministic in-memory models for lab scenarios, not
implementations of the systems they are named after (DEC-010). Each header
opens with a `MODEL-ONLY` banner, and none of them is a feature claim of this
library. A success status from one of these APIs means the in-process model
accepted the call: nothing left the process, no peer was involved, and no
external system did anything.

| Model | Files | What a lab scenario gets | What it is not |
|---|---|---|---|
| QUIC | `include/asx/net/quic.h`, `src/net/quic.c` | Connection and stream lifecycle between two ends in one process. `asx_quic_connect` begins a handshake that stays in `HANDSHAKE` until an in-process `asx_quic_accept` pairs it (`ASX_E_PENDING` if no connect is waiting); datagrams go to the paired end | No UDP, TLS 1.3, packets, loss recovery or congestion control. Stream bytes read back from the handle that wrote them; `idle_timeout_ms` is not enforced |
| gRPC | `include/asx/net/grpc.h`, `src/net/grpc.c` | Service and method tables, unary dispatch with gRPC status codes, metadata, health and reflection registries. A channel calls a server object in the same process | No HTTP/2, protobuf wire format, TLS or network; a channel's target is a label |
| Database | `include/asx/net/db.h`, `src/net/db.c` | A connection pool, result-set building and iteration, a transaction state machine. Only `mem://` DSNs connect | No driver, parser or storage, so the model implements no statement: `asx_db_execute` refuses every statement with `ASX_E_PERMISSION_DENIED` (never `OK` with an empty result, which would read as "ran and found nothing") and a scenario builds its own result sets with `asx_db_result_add_row`. A DSN that names a database, and the SQLite, Postgres and MySQL backends, are refused the same way |
| Messaging | `include/asx/net/messaging.h`, `src/net/messaging.c` | Bounded queues, topics and fan-out to subscribers' queues | No broker client, persistence or delivery guarantee. The Kafka backend is refused; Redis, NATS and JetStream do not exist |
| Distributed | `include/asx/net/distributed.h`, `src/net/distributed.c` | A consistent-hash ring, partition assignment, versioned snapshots, a node table and recovery bookkeeping | No network, membership or failure-detection protocol, or consensus: a node's state changes only when the caller sets it |
| Transport | `include/asx/transport/transport.h`, `src/transport/transport.c` | The transport trait, an in-memory loopback, and framed and reconnecting wrappers | No network transport behind the trait; the TCP and UDP API in `asx/net/net.h` does not implement it |
| Remote | `include/asx/remote/remote.h`, `src/remote/remote.c` | Capability, handle, idempotency, saga and lease state machines | Nothing is sent to another node; a handle completes only when the caller drives it |

Where an API would imply real network success, it says so instead: a QUIC
connect with no accept never reaches `CONNECTED`, and a database DSN that names
a real database is refused. What the models are for is exercising the shape of
those APIs, and the application code around them, deterministically.

Not on this list: the HTTP/1.1 parser, server and client (`asx/net/http.h`,
`asx/net/server.h`) run on real TCP in live POSIX builds and are tested in C
only, and `asx/net/web.h` is routing, middleware, CORS, CSRF and a session
store over those types, with all of its state in fixed-size in-process tables.
`src/net/tls.c` is covered under Limitations.

## Build and Verification Reference

This repository currently exposes build/test/release entry points through
`make` and library/operator surfaces through the public headers. `make cli`
also builds an in-tree convenience binary, `build/bin/asx` (`version`,
`info`, `doctor`, `help`); `make install` does not install it.

Build knobs:

```bash
PROFILE=CORE|POSIX|WIN32|FREESTANDING|EMBEDDED_ROUTER|HFT|AUTOMOTIVE|PARALLEL|BROWSER
CODEC=JSON|BIN
DETERMINISTIC=0|1
BUILD_TYPE=debug|release
TARGET=<cross-triplet>
BITS=32|64
```

Parallel operator knobs:

- `make build-parallel` builds `PROFILE=PARALLEL` with
  `ASX_LOCKFREE_SINGLE_THREAD=0`, so the atomic layer uses real atomic
  operations instead of plain loads and stores. The worker lanes still run on
  the calling thread.
- Generic PARALLEL builds represent up to 64 logical workers. Constrained
  profiles intentionally cap lower: freestanding/browser at 1,
  embedded-router at 4, and HFT/automotive at 16 unless `ASX_MAX_WORKERS` is
  explicitly overridden and revalidated.
- Worker count is resource-plane configuration. It must not change canonical
  semantic digests; use `make parallel-parity` before claiming a new worker
  count or platform path is equivalent.
- Admission telemetry is observe-only by default. Enforced reject/backpressure
  behavior must be selected explicitly and remains failure-atomic.
- For large-swarm evidence, run `make test-e2e-parallel` for structured JSONL
  scenario logs and `rch exec -- make parallel-bench-json` for the
  PARALLEL-profile 1/2/8/32/64 worker-count baseline artifact. Use
  `rch exec -- make parallel-bench-gate` when you want the artifact captured
  under `build/perf/parallel-bench-results.json` plus observe-only
  gross-regression warnings. Use `rch exec -- make wave-c-acceptance-demo` for
  the user-facing Wave C bundle under
  `build/e2e-artifacts/wave-c-acceptance-*`.
- Baseline refreshes are intentional changes, not incidental benchmark churn.
  Update `tools/ci/slo_baselines.json` only with a fresh artifact, git commit,
  profile, compiler, target, command, scenario set, timestamp, and threshold
  policy. The SLO evaluator rejects stale metadata, missing benchmark reports,
  profile mismatches, and supplied-command mismatches; it keeps resource-plane
  latency deltas separate from semantic proof, which still comes from
  `profile-parity` and conformance gates.

### `make build`

Compile `libasx.a` with strict warnings-as-errors.

```bash
make build
make build PROFILE=POSIX CODEC=BIN
```

### `make test`

Run the default local verification lane.

```bash
make test
make test-unit
make test-invariants
make test-vignettes
```

### `make conformance`

Rust parity: each fixture in `fixtures/rust_reference_v2` is the unmodified
output of `tools/twin_run`, which runs an `asx.scenario.v2` scenario inside
asupersync's LabRuntime at the pinned rev. `build/bin/asx-conformance` runs
the same scenario through the C runtime (lab dispatch, same seed; the runner
links a resource class R3 build of the library, since a supervisor opens a
region per child generation) and
compares the trace, final snapshot, per-step observations and the lab's
dispatch order (which task each step polled, from which lane, at what time)
exactly. The target fails on any difference and on an empty fixture set; CI
runs it as a blocking step. A failing fixture is fixed on the C side, never
by editing the fixture.

`make fuzz-differential` does the same for seeded generated scenarios
(`FUZZ_V2_SEED`, `FUZZ_V2_COUNT`), with Rust run live through twin_run; it
needs the Rust toolchain from `rust-toolchain.toml`. CI runs it on every push
and pull request with a fixed seed (9, 200 scenarios), and the nightly
workflow tries a new seed each day. The generator (`tools/twin_run/src/gen.rs`)
draws lifecycle, cancellation, budget, obligation, region, task-group,
mpsc, oneshot, broadcast, watch, mutex, rwlock, semaphore, notify, barrier
and GenServer (spawn, cast, call, stop) steps, and about one scenario in
twelve queues 17 to 32 tasks on one lock, and one in sixteen is a cancel
storm (20 to 40 sleepers in a region the driver cancels as spinners wake, so
the lab serves 16 cancel dispatches in a row and then yields to the ready
lane); it also starts supervisors of one
to three children and joins some of them. Race
groups are generated: a
same-round tie is drawn from the owner's entropy, which C keeps as Rust's
per-task DetEntropy streams under lab dispatch.

What this covers is what the scenario language (`docs/SCENARIO_DSL_V2.md`)
can express: lifecycle, cancellation, budgets, obligations, task groups,
channels, sync primitives, actors and supervision, run under the lab's
single-worker dispatch. Networking, files, processes, HTTP and live
(non-deterministic) builds are outside it. That document's §7 lists the
C-side gaps found and closed.

Two more lanes run the executed corpus past what a parity compare can see,
because they judge the runtime's own protocol and memory rather than the Rust
capture. `make conformance-ghost` builds the runner against a library with the
ghost monitors on and fails any scenario whose run recorded a protocol or
linearity violation, printing the first. `make conformance-asan` runs it
under ASan+UBSan. `make fuzz-ghost` and `make fuzz-asan` apply the same two
lanes to the scenarios the last `make fuzz-differential` captured (CI: seed
9, 200 scenarios). `tests/gates/test_conformance_monitors.sh` plants a bug in
each lane and expects that lane to catch it while the plain compare passes.
Neither result implies the other: legal transitions are not memory safety,
and a clean sanitizer run covers only the paths these scenarios reach.

```bash
make conformance        # executed C-vs-Rust comparison of every v2 fixture
make conformance-ghost  # the same corpus; any ghost-monitor violation fails the scenario
make conformance-asan   # the same corpus under ASan+UBSan
make fuzz-differential FUZZ_V2_SEED=7 FUZZ_V2_COUNT=200
make fixtures-fresh        # every fixture reproduced by the pinned asupersync + current twin_run (cargo)
make check-rust-constants  # C kernel constants vs schemas/rust_kernel_constants.json
make rust-constants-fresh  # re-derive that document from the pinned asupersync (cargo)
make fixture-integrity  # schema, provenance, digest recompute, codec round trip
make test-gates         # negative controls: the gates must reject bad fixtures, and the
                        # oracle must catch planted semantic bugs (ASX_MUTANT_*)
```

### `make codec-equivalence`

Execute every Rust-captured v2 fixture through C runtimes built with the
JSON and with the BIN codec (`make codec-equivalence-exec`, each in its own
`build/parity/` directory). The two builds differ only in the codec flag the
ABI reports and in the build-identity fingerprint, and both read JSON scenarios,
so this lane shows that the build modes agree; it does not test a binary
scenario transport. Both must match the Rust captures, and every
run's own trace must survive the binary trace format (export, import and
verify against itself; a copy with one byte flipped must be refused). Every
run also goes through the canonical fixture codec: the scenario and the run's
trace, snapshot and observations, with its semantic digest and the capture's
provenance, must round-trip through JSON and through BIN to the same fixture,
the semantic digest recomputed from the BIN-decoded parts must be the run's,
and a BIN frame with one byte flipped must be refused. The summary line counts
these runs as `codec_verified=N`, and a planted BIN encoder that drops a byte
(`ASX_MUTANT_CODEC_BIN_SNAPSHOT_TRUNCATED`, in `make test-gates`) must fail
the corpus. Then compare
the semantic digests recorded in the JSON and BIN files of each fixture in
`fixtures/rust_reference/`; the C codec round trip is also checked by `make
fixture-integrity` and by `make test-conformance-c`.

```bash
make codec-equivalence
```

### `make profile-parity`

Execute every Rust-captured v2 fixture through the C runtime built for each
profile in `PARITY_PROFILES` (CORE, POSIX, FREESTANDING, EMBEDDED_ROUTER,
HFT, AUTOMOTIVE, PARALLEL, BROWSER; `make profile-parity-exec`). Each build
is compared with the same Rust captures, so all passing means the profiles
produce the same canonical trace, snapshot, observations and dispatch order.
A drift in one profile's build fails it (a scheduler mutant compiled into
the HFT build alone fails 98 of 133 fixtures). Then the digests recorded per
profile variant in `fixtures/rust_reference/` are compared. WIN32 needs a
Windows toolchain and is covered by the MSVC lane.

```bash
make profile-parity
```

### `make fuzz-smoke`

Run the C fuzz harness's smoke lane (`tests/fuzz/fuzz_differential.c`):
self-consistency and crash checks of the C runtime. This lane measures only
C behavior; Rust-vs-C differential fuzzing is `make fuzz-differential`.

```bash
make fuzz-smoke
```

### `make fuzz-parsers-smoke`

Fuzz the parsers that take untrusted input with libFuzzer under ASan and
UBSan (`tests/fuzz/fuzz_parsers.c`, one binary per parser): the HTTP/1.1
request and response parsers with multipart forms, the WebSocket handshake,
frame header and engine, strict Base64, the JSON and binary fixture codecs,
URI query strings, the RaptorQ OTI, the length-delimited and line frame
decoders, IPv4/IPv6 literal host resolution, and the conformance JSON reader. Each runs `FUZZ_PARSERS_SECONDS`
(default 60) from the seeds in `tests/fuzz/parsers_seeds/`. Where a parser
has an exact inverse the harness also checks the round trip: strict Base64
decoding accepts only canonical text, a decoded OTI re-serializes to its
input, a decoded fixture re-encodes and decodes again. It needs clang with
libFuzzer (`FUZZ_PARSERS_CC`). `make test` runs every seed through the same
harnesses built with the regular compiler (`make fuzz-parsers-replay`).

```bash
make fuzz-parsers-smoke FUZZ_PARSERS_SECONDS=300
```

### `make fuzz-counterexample-replay`

Replay the durable minimized fuzz counterexample corpus. The gate runs each
fixture with deterministic seeds, checks the C fuzz harness exit and summary counters,
requires every requested iteration to complete, and writes a
machine-readable report under `build/fuzz/counterexamples/`.

```bash
make fuzz-counterexample-replay
```

### `make resource-pressure-gate`

Replay the resource-pressure failure-atomic scenario pack. The gate runs the
same region/task/obligation/channel/timer/scheduler/cancel cleanup scenarios
for CORE/R3 and EMBEDDED_ROUTER/R1 lanes, each built with its class's arenas
(`RESOURCE_CLASS=3` / `1`), so an R1 lane exhausts at 4 regions and 16 tasks.
It checks exact error outcomes and that each lane's arenas are its class
limits, writes per-case snapshots, and rejects cross-lane semantic digest
drift.

```bash
make resource-pressure-gate
```

### `make bench`

Run the benchmark suite.

```bash
make bench
make bench PROFILE=EMBEDDED_ROUTER
```

### `make test-ct-timing`

A dudect-style timing check of the constant-time helpers `asx_crypto_ct_equal` and `asx_crypto_ct_is_zero` (`tests/security/ct_compare_dudect.c`): the functions are timed on two classes of input (equal buffers against buffers that differ in the first byte, and against buffers that differ in every byte), the slowest outliers are cropped, and Welch's t-test compares the two timing distributions (`|t| > 10` is a leak). The same experiment times a deliberately leaky early-exit comparison and requires it to be flagged: if the control is not flagged the harness reports inconclusive (exit 2) and its verdict on the library means nothing on that machine. It is not part of `make test` because timing statistics are noisy on shared or virtualized hosts; run it on a quiet one.

```bash
make test-ct-timing
make test-ct-timing CT_ARGS="--samples 100000 --attempts 5"
```

### `make release-artifacts`

Produce deterministic artifact bundles and integrity metadata.

```bash
make release-artifacts RELEASE_VERSION=0.1.0 RELEASE_TARGET=linux-x86_64 PROFILE=CORE CODEC=BIN DETERMINISTIC=1
```

### `make release-install-smoke`

Build the binary release artifact, unpack it, install the extracted payload into
a fresh prefix, compile the README quickstart against only the installed
headers/library, run that binary, and emit a machine-readable report.

```bash
make release-install-smoke RELEASE_INSTALL_SMOKE_VERSION=0.1.0 RELEASE_INSTALL_SMOKE_TARGET=linux-x86_64
```

### Public Operator Surfaces

- Runtime construction: `include/asx/runtime/builder.h`, `include/asx/runtime/rt.h`, `include/asx/runtime/runtime.h`
- App bootstrap helpers: `include/asx/app/app.h`
- Doctor/reporting surfaces: `include/asx/app/doctor.h`, `include/asx/app/report.h`, `include/asx/console/console.h`
- CLI helpers and in-tree convenience binary surface: `include/asx/cli/cli.h`, `src/cli/main.c`, `make cli`

## Configuration

Runtime configuration is currently programmatic via `asx_runtime_config`,
`asx_runtime_builder`, and environment overrides consumed by
`asx_runtime_builder_apply_env()` / `asx_runtime_init_from_env()`. This tree
does not currently ship a TOML parser or `asx.toml` generator.

Build the application with the library's profile, codec, determinism, debug
and resource settings. The headers pass the application's
`ASX_CONFIG_FINGERPRINT` into runtime creation and config/hook/builder
initialization. App/lab construction, lab reset and snapshot restore check
their application-side build and object layouts too. The identity includes
effective resource limits and bootstrap sizes,
alignments and member offsets. A mismatch returns `ASX_E_CONFIG_MISMATCH`
before accessing the supplied objects or changing an active runtime. Check
constructor results before using their objects. `asx_runtime_config_init()`
and `asx_lab_config_init()` / `asx_lab_reset()` now return statuses too.
`asx_runtime_config_fingerprint()` exposes the library's value for diagnosis;
it should equal the header expression.
ABI major 3 (like 2 before it) uses the checked entry points; applications must
rebuild against these headers. The fingerprint detects accidental configuration mismatch.

```c
#include <asx/asx.h>
#include <asx/runtime/builder.h>

asx_status build_runtime(asx_runtime *runtime) {
    asx_runtime_builder builder;
    asx_status st = asx_runtime_builder_init_current_thread(&builder);
    if (st == ASX_OK) st = asx_runtime_builder_set_wait_policy(&builder, ASX_WAIT_YIELD);
    if (st == ASX_OK) st = asx_runtime_builder_set_io_backend(&builder, ASX_IO_BACKEND_GHOST);
    if (st == ASX_OK) st = asx_runtime_builder_set_finalizer_poll_budget(&builder, 512u);
    if (st == ASX_OK) st = asx_runtime_builder_set_finalizer_time_budget_ns(&builder, 5000000u);
    if (st == ASX_OK) st = asx_runtime_builder_build(&builder, runtime);
    return st;
}
```

Environment-driven overrides use the `ASX_RUNTIME_` prefix:

```bash
ASX_RUNTIME_PRESET=current-thread
ASX_RUNTIME_WAIT_POLICY=yield
ASX_RUNTIME_IO_BACKEND=ghost
ASX_RUNTIME_FINALIZER_POLL_BUDGET=512
ASX_RUNTIME_FINALIZER_TIME_BUDGET_NS=5000000
```

### Resource Classes

Each resource class defines concrete capacity limits:

| Resource | R1 (Tight) | R2 (Balanced) | R3 (Roomy) |
|---|---|---|---|
| Max regions | <!-- fact:class_r1_max_regions -->4<!-- /fact --> | <!-- fact:class_r2_max_regions -->16<!-- /fact --> | <!-- fact:class_r3_max_regions -->64<!-- /fact --> |
| Max tasks | <!-- fact:class_r1_max_tasks -->16<!-- /fact --> | <!-- fact:class_r2_max_tasks -->64<!-- /fact --> | <!-- fact:class_r3_max_tasks -->256<!-- /fact --> |
| Max timers | <!-- fact:class_r1_max_timers -->32<!-- /fact --> | <!-- fact:class_r2_max_timers -->128<!-- /fact --> | <!-- fact:class_r3_max_timers -->512<!-- /fact --> |
| Max obligations | <!-- fact:class_r1_max_obligations -->16<!-- /fact --> | <!-- fact:class_r2_max_obligations -->64<!-- /fact --> | <!-- fact:class_r3_max_obligations -->256<!-- /fact --> |
| Max channels | <!-- fact:class_r1_max_channels -->8<!-- /fact --> | <!-- fact:class_r2_max_channels -->32<!-- /fact --> | <!-- fact:class_r3_max_channels -->128<!-- /fact --> |
| Max trace events | <!-- fact:class_r1_max_trace_events -->64<!-- /fact --> | <!-- fact:class_r2_max_trace_events -->256<!-- /fact --> | <!-- fact:class_r3_max_trace_events -->1,024<!-- /fact --> |

To build for a class, use `make RESOURCE_CLASS=1` (or `2`, `3`; the C
macro is `-DASX_RESOURCE_CLASS=N`). The six arenas in this table
(`ASX_MAX_REGIONS`, `ASX_MAX_TASKS`, `ASX_MAX_TIMERS`, `ASX_MAX_OBLIGATIONS`,
`ASX_MAX_CHANNELS`, `ASX_TRACE_CAPACITY`) are then sized from that class: the
class limit is both the compiled capacity and the point where allocation
fails with `ASX_E_RESOURCE_EXHAUSTED`. The eighteen capacities of the next
table are tightened by R1 only; every other capacity keeps its default, and
an explicit `-DASX_MAX_*` still overrides the class. The class is a build
choice, independent of `PROFILE`. Without a class, the arenas keep the
unclassed defaults listed in the capacity table below (`ASX_MAX_REGIONS`,
`ASX_MAX_TASKS`, ...). `make test-resource-classes` runs the unit suite built
for each class.

Capacities R1 also tightens (R2, R3 and an unclassed build keep the default
of the capacity table below; the footprint is what a class is for, a slot of
the in-memory network arenas holds a 4 KiB buffer):

| Capacity | Macro | R1 (Tight) | Default |
|---|---|---|---|
| Region capture arena, bytes per region | `ASX_REGION_CAPTURE_ARENA_BYTES` | <!-- fact:class_r1_max_region_capture_bytes -->2048<!-- /fact --> | 16384 |
| UDP sockets | `ASX_MAX_UDP_SOCKETS` | <!-- fact:class_r1_max_udp_sockets -->4<!-- /fact --> | 16 |
| Unix datagram sockets | `ASX_MAX_UNIX_DGRAM_SOCKETS` | <!-- fact:class_r1_max_unix_dgram_sockets -->2<!-- /fact --> | 8 |
| Unix streams | `ASX_MAX_UNIX_STREAMS` | <!-- fact:class_r1_max_unix_streams -->4<!-- /fact --> | 16 |
| TCP streams | `ASX_MAX_TCP_STREAMS` | <!-- fact:class_r1_max_tcp_streams -->4<!-- /fact --> | 16 |
| Actors | `ASX_MAX_ACTORS` | <!-- fact:class_r1_max_actors -->4<!-- /fact --> | 16 |
| Actor mailbox | `ASX_ACTOR_MAILBOX_CAPACITY` | <!-- fact:class_r1_max_actor_mailbox -->16<!-- /fact --> | 64 |
| Supervisors | `ASX_MAX_SUPERVISORS` | <!-- fact:class_r1_max_supervisors -->2<!-- /fact --> | 8 |
| File-system entries | `ASX_MAX_FS_ENTRIES` | <!-- fact:class_r1_max_fs_entries -->4<!-- /fact --> | 16 |
| Task error ledgers | `ASX_ERROR_LEDGER_TASK_SLOTS` | <!-- fact:class_r1_max_ledger_tasks -->16<!-- /fact --> | 64 |
| Event log events | `ASX_EVENT_LOG_CAPACITY` | <!-- fact:class_r1_max_event_log -->64<!-- /fact --> | 512 |
| Hindsight events | `ASX_HINDSIGHT_CAPACITY` | <!-- fact:class_r1_max_hindsight_events -->32<!-- /fact --> | 256 |
| Scheduler event log events | `ASX_SCHED_EVENT_LOG_CAPACITY` | <!-- fact:class_r1_max_sched_events -->64<!-- /fact --> | 256 |
| UDP datagrams queued per socket | `ASX_UDP_QUEUE_CAPACITY` | <!-- fact:class_r1_max_udp_queue -->2<!-- /fact --> | 4 |
| UDP datagram payload, bytes | `ASX_UDP_PAYLOAD_CAPACITY` | <!-- fact:class_r1_max_udp_payload -->1536<!-- /fact --> | 4096 (`ASX_BUF_CAPACITY`) |
| Unix datagrams queued per socket | `ASX_UNIX_DGRAM_QUEUE_CAPACITY` | <!-- fact:class_r1_max_unix_dgram_queue -->2<!-- /fact --> | 4 |
| Unix datagram payload, bytes | `ASX_UNIX_DGRAM_PAYLOAD_CAPACITY` | <!-- fact:class_r1_max_unix_dgram_payload -->1536<!-- /fact --> | 4096 (`ASX_BUF_CAPACITY`) |
| Cancel witnesses (one per task cancelled and not completed) | `ASX_MAX_CANCEL_WITNESSES` | <!-- fact:class_r1_max_cancel_witnesses -->16<!-- /fact --> | 64 |

With the first thirteen, the R1 kernel-only quickstart links with about 286
KiB of bss (293,120 B) instead of 910 KiB (931,904 B) (`make size-report`,
CORE, release, gcc 15 x86-64, before and after). The in-memory UDP and Unix
datagram tables were then most of the rest: 100,208 B, four datagrams of
`ASX_BUF_CAPACITY` bytes per socket. With the four datagram rows they are
two datagrams of 1,536 bytes: 12,784 B and 6,864 B at R1's socket counts,
80,576 B less in `net.o` (the refusals are the default's, `ASX_E_BUFFER_TOO_SMALL` for a larger datagram and
`ASX_E_WOULD_BLOCK` for a third queued one, reached sooner). They are linked
only by an application that uses sockets: since the network, file-system,
process and signal modules register their reset when first used (`bd-dkfs`),
the kernel-only quickstart does not link them.

### Capacity Macros

Every size limit (a macro named `ASX_MAX_*`, `ASX_*_CAPACITY`, or with a
`MAX`, `CAPACITY`, `LIMIT` or `CAP` word in its name, such as
`ASX_HTTP_SERVER_MAX_CONNS`, `ASX_HTTP_MAX_HEADERS` or `ASX_WS_MAX_MESSAGE`)
can be overridden at build time, e.g.
`make CFLAGS=-DASX_MAX_TCP_STREAMS=64u`. A capacity has a lower bound: a
value below it fails the build with `#error` (a count is at least 1, a
string buffer at least 2 for a byte and the NUL, and a few have the minimum
the code needs, such as `ASX_HTTP_CONN_HEAD_MAX` at 16 and
`ASX_WS_HANDSHAKE_MAX` at 128); `tests/gates/test_capacity_bounds.sh`
compiles every one a unit below its bound (it must fail with its own
message) and at its bound, at `-O2` under the strict warnings (it must
compile). The limits that are not capacities are in the second table. The
resource classes size the arenas the library owns (`ASX_MAX_REGIONS`,
`ASX_MAX_TASKS`, and the others in "Resource Classes"); the per-module
limits of this table size caller-owned structures and small tables, so they
keep their defaults in every class (a class that changed them would change
the layout of a public structure). The defaults below are a CORE build's,
without a resource class. `ASX_MAX_WORKERS` depends on the profile (1 for
FREESTANDING and BROWSER, 4 for EMBEDDED_ROUTER, 16 for HFT and AUTOMOTIVE,
else 64).
`make test-capacity-x4` runs the unit suite with each of these raised 4x.
`make test-stress` runs it under ASan+UBSan with room for 1024 tasks. The crowd tests
scale with `ASX_MAX_TASKS`, so in that build 1000 producers share a capacity-8 channel,
about 30% of them cancelled, and about 1000 waiters line up on a mutex and on a notify.
The table
is generated: `make capacity-table` prints it, and `make lint-docs` fails if
it drifts from the headers or a new capacity macro is missing.

<!-- capacity-table:begin -->
| Macro | Default | Defined in |
|---|---|---|
| `ASX_ACTOR_MAILBOX_CAPACITY` | 64 | `include/asx/asx_config.h` |
| `ASX_ACTOR_SYSTEM_LANE_CAPACITY` | 16 | `include/asx/actor/actor.h` |
| `ASX_AFFINITY_TABLE_CAPACITY` | 256 | `include/asx/asx_config.h` |
| `ASX_ANCILLARY_MAX_FDS` | 8 | `include/asx/asx_config.h` |
| `ASX_BARRIER_MAX` | 8 | `include/asx/asx_config.h` |
| `ASX_BROADCAST_MAX_CAPACITY` | 32 | `include/asx/asx_config.h` |
| `ASX_BUF_CAPACITY` | 4096 | `include/asx/asx_config.h` |
| `ASX_CANON_MAX_EVENTS` | 8192 | `src/conformance/canon.h` |
| `ASX_CANON_MAX_RESOURCES` | 4096 | `src/conformance/canon.h` |
| `ASX_CHANNEL_MAX_CAPACITY` | 64 | `include/asx/asx_config.h` |
| `ASX_CHANNEL_MAX_SENDERS` | 16 | `include/asx/core/channel.h` |
| `ASX_CLEANUP_STACK_CAPACITY` | 32 | `include/asx/asx_config.h` |
| `ASX_COMBINATOR_MAX_BRANCHES` | 8 | `include/asx/asx_config.h` |
| `ASX_CONTENDED_MUTEX_MAX` | 16 | `include/asx/asx_config.h` |
| `ASX_CX_MACAROON_MAX_CAVEATS` | 8 | `include/asx/asx_config.h` |
| `ASX_DB_CELL_MAX` | 128 | `include/asx/asx_config.h` |
| `ASX_DB_COLUMN_NAME_MAX` | 32 | `include/asx/asx_config.h` |
| `ASX_DB_DSN_MAX` | 128 | `include/asx/asx_config.h` |
| `ASX_DB_MAX_COLUMNS` | 16 | `include/asx/asx_config.h` |
| `ASX_DB_MAX_CONNECTIONS` | 4 | `include/asx/asx_config.h` |
| `ASX_DB_MAX_ROWS` | 64 | `include/asx/asx_config.h` |
| `ASX_DET_HASH_MAX_ENTRIES` | 64 | `include/asx/asx_config.h` |
| `ASX_DIST_MAX_NODES` | 8 | `include/asx/asx_config.h` |
| `ASX_DIST_MAX_PARTITIONS` | 16 | `include/asx/asx_config.h` |
| `ASX_DIST_MAX_SNAPSHOTS` | 8 | `include/asx/asx_config.h` |
| `ASX_DIST_NODE_NAME_MAX` | 32 | `include/asx/asx_config.h` |
| `ASX_DIST_SNAPSHOT_DATA_MAX` | 1024 | `include/asx/asx_config.h` |
| `ASX_DOCTOR_MAX_CHECKS` | 16 | `include/asx/asx_config.h` |
| `ASX_ERROR_LEDGER_TASK_SLOTS` | 64 | `include/asx/asx_config.h` |
| `ASX_EVENT_LOG_CAPACITY` | 512 | `include/asx/asx_config.h` |
| `ASX_EVIDENCE_SINK_CAPACITY` | 64 | `include/asx/asx_config.h` |
| `ASX_FS_FILE_CAPACITY` | 1024 | `include/asx/asx_config.h` |
| `ASX_FS_NAME_MAX` | 256 | `include/asx/asx_config.h` |
| `ASX_FS_NATIVE_MAX_DIRS` | 16 | `src/platform/posix/fs_posix.c` |
| `ASX_FS_NATIVE_MAX_FILES` | 64 | `src/platform/posix/fs_posix.c` |
| `ASX_FS_PATH_MAX` | 192 | `include/asx/asx_config.h` |
| `ASX_GHOST_BORROW_TABLE_CAPACITY` | 128 | `include/asx/asx_config.h` |
| `ASX_GHOST_DETERMINISM_CAPACITY` | 256 | `include/asx/asx_config.h` |
| `ASX_GHOST_LINEARITY_CAPACITY` | 256 | `src/core/ghost.c` |
| `ASX_GHOST_RING_CAPACITY` | 64 | `include/asx/asx_config.h` |
| `ASX_GRPC_MAX_HEALTH_ENTRIES` | 8 | `include/asx/asx_config.h` |
| `ASX_GRPC_MAX_METADATA` | 8 | `include/asx/asx_config.h` |
| `ASX_GRPC_MAX_METHODS` | 16 | `include/asx/asx_config.h` |
| `ASX_GRPC_MAX_SERVICES` | 8 | `include/asx/asx_config.h` |
| `ASX_GRPC_METADATA_KEY_MAX` | 64 | `include/asx/asx_config.h` |
| `ASX_GRPC_METADATA_VALUE_MAX` | 128 | `include/asx/asx_config.h` |
| `ASX_GRPC_METHOD_NAME_MAX` | 128 | `include/asx/asx_config.h` |
| `ASX_GRPC_MSG_MAX` | 4096 | `include/asx/asx_config.h` |
| `ASX_GRPC_SERVICE_NAME_MAX` | 128 | `include/asx/asx_config.h` |
| `ASX_HINDSIGHT_CAPACITY` | 256 | `include/asx/asx_config.h` |
| `ASX_HTTP_BODY_MAX` | 4096 | `include/asx/asx_config.h` |
| `ASX_HTTP_CONN_HEAD_MAX` | 8192 | `include/asx/asx_config.h` |
| `ASX_HTTP_DEFAULT_MAX_HEADER_BYTES` | 16384 | `include/asx/asx_config.h` |
| `ASX_HTTP_HEADER_NAME_MAX` | 64 | `include/asx/asx_config.h` |
| `ASX_HTTP_HEADER_VALUE_MAX` | 256 | `include/asx/asx_config.h` |
| `ASX_HTTP_MAX_HEADERS` | 16 | `include/asx/asx_config.h` |
| `ASX_HTTP_MAX_PATH_PARAMS` | 8 | `include/asx/asx_config.h` |
| `ASX_HTTP_MAX_ROUTES` | 16 | `include/asx/asx_config.h` |
| `ASX_HTTP_MAX_ROUTE_MIDDLEWARE` | 8 | `include/asx/asx_config.h` |
| `ASX_HTTP_MULTIPART_DATA_MAX` | 512 | `include/asx/asx_config.h` |
| `ASX_HTTP_MULTIPART_FILENAME_MAX` | 64 | `include/asx/asx_config.h` |
| `ASX_HTTP_MULTIPART_PARTS_MAX` | 8 | `include/asx/asx_config.h` |
| `ASX_HTTP_PARAM_NAME_MAX` | 32 | `include/asx/asx_config.h` |
| `ASX_HTTP_PARAM_VALUE_MAX` | 128 | `include/asx/asx_config.h` |
| `ASX_HTTP_PARSER_MAX_FIELDS` | 64 | `include/asx/asx_config.h` |
| `ASX_HTTP_POOL_MAX_CONNECTIONS` | 8 | `include/asx/asx_config.h` |
| `ASX_HTTP_SECURITY_PURPOSE_MAX` | 32 | `include/asx/asx_config.h` |
| `ASX_HTTP_SERVER_MAX_CONNS` | 16 | `include/asx/asx_config.h` |
| `ASX_HTTP_URI_MAX` | 256 | `include/asx/asx_config.h` |
| `ASX_IDEMPOTENCY_STORE_CAPACITY` | 16 | `include/asx/asx_config.h` |
| `ASX_JOIN_SET_MAX_TASKS` | 16 | `include/asx/asx_config.h` |
| `ASX_JSON_MAX_NODES` | 32768 | `src/conformance/json.h` |
| `ASX_JSON_MAX_TEXT` | 524288 | `src/conformance/json.h` |
| `ASX_LAB_MAX_STEPS` | 32 | `include/asx/asx_config.h` |
| `ASX_LANE_TASK_CAPACITY` | 64 | `include/asx/asx_config.h` |
| `ASX_LINK_CAPACITY` | 8 | `include/asx/link/link.h` |
| `ASX_MAX_ACTORS` | 16 | `include/asx/asx_config.h` |
| `ASX_MAX_BLOCKING_TASKS` | 16 | `include/asx/asx_config.h` |
| `ASX_MAX_BROADCASTS` | 8 | `include/asx/asx_config.h` |
| `ASX_MAX_CANCEL_WITNESSES` | 64 | `include/asx/asx_config.h` |
| `ASX_MAX_CHANNELS` | 16 | `include/asx/asx_config.h` |
| `ASX_MAX_DEADLINE_MONITORS` | 32 | `include/asx/asx_config.h` |
| `ASX_MAX_EPOCHS` | 16 | `include/asx/asx_config.h` |
| `ASX_MAX_EPOCH_OBSERVERS` | 8 | `include/asx/asx_config.h` |
| `ASX_MAX_FS_ENTRIES` | 16 | `include/asx/asx_config.h` |
| `ASX_MAX_IO_TOKENS` | 64 | `include/asx/asx_config.h` |
| `ASX_MAX_OBLIGATIONS` | 128 | `include/asx/asx_config.h` |
| `ASX_MAX_ONESHOTS` | 32 | `include/asx/asx_config.h` |
| `ASX_MAX_OPEN_DIRS` | 8 | `include/asx/asx_config.h` |
| `ASX_MAX_OPEN_FILES` | 16 | `include/asx/asx_config.h` |
| `ASX_MAX_PIPES` | 8 | `include/asx/asx_config.h` |
| `ASX_MAX_PROCESSES` | 8 | `include/asx/asx_config.h` |
| `ASX_MAX_QUIC_CONNECTIONS` | 4 | `include/asx/asx_config.h` |
| `ASX_MAX_QUIC_STREAMS` | 16 | `include/asx/asx_config.h` |
| `ASX_MAX_REGIONS` | 8 | `include/asx/asx_config.h` |
| `ASX_MAX_REGION_CHILDREN` | 8 | `include/asx/asx_config.h` |
| `ASX_MAX_RUNTIMES` | 1 | `include/asx/asx_config.h` |
| `ASX_MAX_SESSIONS` | 8 | `include/asx/asx_config.h` |
| `ASX_MAX_SIGNAL_SUBSCRIPTIONS` | 16 | `include/asx/asx_config.h` |
| `ASX_MAX_SUPERVISORS` | 8 | `include/asx/asx_config.h` |
| `ASX_MAX_SUSPECTS` | 4 | `include/asx/asx_config.h` |
| `ASX_MAX_TASKS` | 64 | `include/asx/asx_config.h` |
| `ASX_MAX_TCP_LISTENERS` | 4 | `include/asx/asx_config.h` |
| `ASX_MAX_TCP_STREAMS` | 16 | `include/asx/asx_config.h` |
| `ASX_MAX_TIMERS` | 128 | `include/asx/asx_config.h` |
| `ASX_MAX_TLS_STREAMS` | 8 | `include/asx/asx_config.h` |
| `ASX_MAX_UDP_SOCKETS` | 16 | `include/asx/asx_config.h` |
| `ASX_MAX_UNIX_DGRAM_SOCKETS` | 8 | `include/asx/asx_config.h` |
| `ASX_MAX_UNIX_LISTENERS` | 4 | `include/asx/asx_config.h` |
| `ASX_MAX_UNIX_STREAMS` | 16 | `include/asx/asx_config.h` |
| `ASX_MAX_WAKERS` | 64 | `include/asx/asx_config.h` |
| `ASX_MAX_WATCHES` | 16 | `include/asx/asx_config.h` |
| `ASX_MAX_WORKERS` | 64 | `include/asx/asx_config.h` |
| `ASX_MAX_WS_CONNECTIONS` | 8 | `include/asx/asx_config.h` |
| `ASX_MEM_TRANSPORT_MAX_CONNS` | 16 | `include/asx/asx_config.h` |
| `ASX_MEM_TRANSPORT_MAX_LISTENERS` | 4 | `include/asx/asx_config.h` |
| `ASX_METRICS_MAX_ENTRIES` | 32 | `include/asx/asx_config.h` |
| `ASX_METRICS_NAME_MAX` | 64 | `include/asx/asx_config.h` |
| `ASX_MONITOR_CAPACITY` | 8 | `include/asx/monitor/monitor.h` |
| `ASX_MSG_MAX_PAYLOAD` | 1024 | `include/asx/asx_config.h` |
| `ASX_MSG_MAX_SUBSCRIBERS` | 8 | `include/asx/asx_config.h` |
| `ASX_MSG_MAX_TOPICS` | 8 | `include/asx/asx_config.h` |
| `ASX_MSG_MAX_TOPIC_LEN` | 64 | `include/asx/asx_config.h` |
| `ASX_NAME_MAX_LEN` | 63 | `include/asx/actor/actor.h` |
| `ASX_NAME_REGISTRY_CAPACITY` | 16 | `include/asx/actor/actor.h` |
| `ASX_NATIVE_MAX_DETACHED` | 64 | `src/platform/posix/process_posix.c` |
| `ASX_NATIVE_MAX_PROCESSES` | 16 | `src/platform/posix/process_posix.c` |
| `ASX_NATIVE_MAX_SOCKETS` | 64 | `src/platform/posix/net_posix.c` |
| `ASX_NOTIFY_MAX` | 16 | `include/asx/asx_config.h` |
| `ASX_ONCE_MAX` | 16 | `include/asx/asx_config.h` |
| `ASX_ORACLE_SUITE_MAX` | 8 | `include/asx/asx_config.h` |
| `ASX_PIPELINE_MAX_STAGES` | 8 | `include/asx/asx_config.h` |
| `ASX_PLAN_MAX_CHILDREN` | 8 | `include/asx/asx_config.h` |
| `ASX_PLAN_MAX_LABEL` | 32 | `include/asx/asx_config.h` |
| `ASX_PLAN_MAX_NODES` | 64 | `include/asx/asx_config.h` |
| `ASX_PLAN_MAX_STEPS` | 32 | `include/asx/asx_config.h` |
| `ASX_POOL_MAX_RESOURCES` | 16 | `include/asx/asx_config.h` |
| `ASX_POOL_MAX` | 8 | `include/asx/asx_config.h` |
| `ASX_POSIX_BLOCKING_QUEUE_CAPACITY` | 8 | `src/platform/posix/hooks.c` |
| `ASX_POSIX_BLOCKING_WORKERS` | 4 | `src/platform/posix/hooks.c` |
| `ASX_POSIX_REACTOR_MAX_FDS` | 256 | `src/platform/posix/hooks.c` |
| `ASX_PROCESS_ARG_MAX` | 128 | `include/asx/asx_config.h` |
| `ASX_PROCESS_ENV_INHERIT_MAX` | 1024 | `src/platform/posix/process_posix.c` |
| `ASX_PROCESS_MAX_ARGS` | 16 | `include/asx/asx_config.h` |
| `ASX_PROCESS_MAX_ENV` | 16 | `include/asx/asx_config.h` |
| `ASX_PROCESS_OUTPUT_MAX` | 4096 | `include/asx/asx_config.h` |
| `ASX_PROCESS_PROGRAM_MAX` | 96 | `include/asx/asx_config.h` |
| `ASX_PROCESS_RESOLVE_MAX` | 1024 | `src/platform/posix/process_posix.c` |
| `ASX_PROCESS_WAIT_MAX_POLLS` | 10000 | `include/asx/asx_config.h` |
| `ASX_RECONNECT_TRANSPORT_MAX_ADDR` | 64 | `include/asx/asx_config.h` |
| `ASX_REGION_CAPTURE_ARENA_BYTES` | 16384 | `include/asx/asx_config.h` |
| `ASX_RESOLVER_CACHE_CAPACITY` | 8 | `include/asx/asx_config.h` |
| `ASX_RESOLVER_HOST_CAPACITY` | 256 | `include/asx/asx_config.h` |
| `ASX_RESOLVE_MAX_INFLIGHT` | 8 | `include/asx/asx_config.h` |
| `ASX_RESOLVE_MAX_RESULTS` | 4 | `include/asx/asx_config.h` |
| `ASX_RWLOCK_MAX` | 16 | `include/asx/asx_config.h` |
| `ASX_SAGA_MAX_STEPS` | 8 | `include/asx/asx_config.h` |
| `ASX_SCATTER_GATHER_MAX_ITEMS` | 8 | `include/asx/asx_config.h` |
| `ASX_SCHED_EVENT_LOG_CAPACITY` | 256 | `src/runtime/scheduler.c` |
| `ASX_SEMAPHORE_MAX` | 16 | `include/asx/asx_config.h` |
| `ASX_SERVER_MAX_CONNECTIONS` | 16 | `include/asx/asx_config.h` |
| `ASX_SERVICE_BUFFER_CAPACITY` | 8 | `include/asx/asx_config.h` |
| `ASX_SERVICE_BUILDER_MAX_LAYERS` | 8 | `include/asx/asx_config.h` |
| `ASX_SERVICE_LB_MAX_BACKENDS` | 8 | `include/asx/asx_config.h` |
| `ASX_SESSION_MAX_CAPACITY` | 16 | `include/asx/asx_config.h` |
| `ASX_SNAPSHOT_MAX` | 8 | `include/asx/asx_config.h` |
| `ASX_SPORK_PIPELINE_MAX_STAGES` | 8 | `include/asx/asx_config.h` |
| `ASX_STREAM_CHUNK_MAX` | 16 | `include/asx/asx_config.h` |
| `ASX_STREAM_WINDOW_MAX` | 16 | `include/asx/asx_config.h` |
| `ASX_SUPERVISOR_MAX_CHILDREN` | 8 | `include/asx/asx_config.h` |
| `ASX_SUPERVISOR_MAX_DEPS` | 4 | `include/asx/asx_config.h` |
| `ASX_SUPERVISOR_MAX_RESTARTS` | 32 | `include/asx/asx_config.h` |
| `ASX_SUPERVISOR_NAME_MAX` | 32 | `include/asx/asx_config.h` |
| `ASX_SYMBOL_REGISTRY_CAPACITY` | 256 | `include/asx/asx_config.h` |
| `ASX_TASK_GROUP_MAX` | 16 | `include/asx/asx_config.h` |
| `ASX_TLS_ALPN_MAX_LEN` | 16 | `include/asx/asx_config.h` |
| `ASX_TLS_MAX_ALPN` | 4 | `include/asx/asx_config.h` |
| `ASX_TLS_MAX_HOSTNAME` | 64 | `include/asx/asx_config.h` |
| `ASX_TRACE_CAPACITY` | 1024 | `include/asx/asx_config.h` |
| `ASX_UDP_PAYLOAD_CAPACITY` | 4096 | `include/asx/asx_config.h` |
| `ASX_UDP_QUEUE_CAPACITY` | 4 | `include/asx/asx_config.h` |
| `ASX_UNIX_DGRAM_PAYLOAD_CAPACITY` | 4096 | `include/asx/asx_config.h` |
| `ASX_UNIX_DGRAM_QUEUE_CAPACITY` | 4 | `include/asx/asx_config.h` |
| `ASX_WAIT_NODE_CAPACITY` | 256 | `src/sync/wait_queue.h` |
| `ASX_WEB_CORS_MAX_ORIGINS` | 8 | `include/asx/asx_config.h` |
| `ASX_WEB_CORS_ORIGIN_MAX` | 128 | `include/asx/asx_config.h` |
| `ASX_WEB_MAX_MIDDLEWARE` | 8 | `include/asx/asx_config.h` |
| `ASX_WEB_MAX_MULTIPART_PARTS` | 8 | `include/asx/asx_config.h` |
| `ASX_WEB_MAX_QUERY_PARAMS` | 16 | `include/asx/asx_config.h` |
| `ASX_WEB_MAX_ROUTES` | 32 | `include/asx/asx_config.h` |
| `ASX_WEB_MAX_SESSIONS` | 16 | `include/asx/asx_config.h` |
| `ASX_WEB_MAX_STATIC_FILES` | 16 | `include/asx/asx_config.h` |
| `ASX_WEB_MULTIPART_DATA_MAX` | 4096 | `include/asx/asx_config.h` |
| `ASX_WEB_MULTIPART_FILENAME_MAX` | 128 | `include/asx/asx_config.h` |
| `ASX_WEB_MULTIPART_NAME_MAX` | 64 | `include/asx/asx_config.h` |
| `ASX_WEB_PARAM_KEY_MAX` | 64 | `include/asx/asx_config.h` |
| `ASX_WEB_PARAM_VALUE_MAX` | 256 | `include/asx/asx_config.h` |
| `ASX_WEB_PATH_MAX` | 128 | `include/asx/asx_config.h` |
| `ASX_WEB_SESSION_MAX_DATA` | 512 | `include/asx/asx_config.h` |
| `ASX_WEB_SSE_DATA_MAX` | 256 | `include/asx/asx_config.h` |
| `ASX_WEB_SSE_EVENT_NAME_MAX` | 32 | `include/asx/asx_config.h` |
| `ASX_WEB_SSE_MAX_EVENTS` | 16 | `include/asx/asx_config.h` |
| `ASX_WORK_POOL_MAX_ITEMS` | 16 | `include/asx/asx_config.h` |
| `ASX_WS_HANDSHAKE_MAX` | 4096 | `include/asx/asx_config.h` |
| `ASX_WS_MAX_MESSAGE` | 16384 | `include/asx/asx_config.h` |
| `ASX_WS_PROTOCOLS_MAX` | 128 | `include/asx/asx_config.h` |
| `ASX_WS_TX_CAPACITY` | 16896 | `include/asx/asx_config.h` |
<!-- capacity-table:end -->

The size limits that are not capacities are in `tools/ci/capacity_fixed.txt`
and in the table below (generated the same way, checked by `make lint-docs`):
a constant Rust or the protocol fixes (with the pinned asupersync file and
line), an expression of capacities above, or a knob nothing reads. They are
not raised by `make test-capacity-x4` and have no lower bound.

<!-- fixed-limits:begin -->
| Macro | Default | Why it is not a capacity |
|---|---|---|
| `ASX_DB_QUERY_MAX` | 512 | Unused: no code reads it (only the configuration fingerprint names it) |
| `ASX_HTTP_CLIENT_MAX_INFORMATIONAL` | 8 | Rust fixes it: MAX_INFORMATIONAL_RESPONSES = 8 (asupersync src/http/h1/client.rs:33) |
| `ASX_HTTP_CLIENT_TX_MAX` | 10112 | Derived: ASX_HTTP_CONN_TX_MAX + ASX_HTTP_BODY_MAX + 64, so it scales with them |
| `ASX_HTTP_CONN_TX_MAX` | 5952 | Derived: an expression of ASX_HTTP_MAX_HEADERS, ASX_HTTP_HEADER_NAME_MAX, ASX_HTTP_HEADER_VALUE_MAX and ASX_HTTP_URI_MAX, so it scales with them |
| `ASX_HTTP_COOKIE_VALUE_MAX` | 128 | Unused: no code reads it (only the configuration fingerprint names it) |
| `ASX_HTTP_DEFAULT_MAX_BODY` | 16777216 | Rust fixes it: DEFAULT_MAX_BODY_SIZE = 16 MiB (asupersync src/http/h1/codec.rs:21) |
| `ASX_HTTP_DEFAULT_MAX_CHUNK_LINE` | 1024 | Rust fixes it: MAX_CHUNK_LINE_LEN = 1024 (asupersync src/http/h1/codec.rs:1154) |
| `ASX_HTTP_DEFAULT_MAX_START_LINE` | 8192 | Rust fixes it: MAX_REQUEST_LINE = 8192 (asupersync src/http/h1/codec.rs:27) |
| `ASX_PROCESS_ENV_MAX` | 128 | Unused: no code reads it (only the configuration fingerprint names it) |
| `ASX_QUIC_MAX_DGRAM` | 1200 | Protocol constant: QUIC's 1200-byte minimum datagram (RFC 9000 section 14.1); Rust: MAX_DATAGRAM_FRAME_SIZE = 1200 (asupersync src/net/quic_native/connection.rs:460) |
| `ASX_UNIX_PATH_MAX` | 108 | OS constant: the size of sockaddr_un.sun_path on Linux (108 bytes) |
<!-- fixed-limits:end -->

## Deployment Profiles

| Profile | Target | Key Properties |
|---|---|---|
| `ASX_PROFILE_CORE` | General-purpose (default) | Deterministic single-thread kernel, no OS assumptions |
| `ASX_PROFILE_POSIX` | Linux (CI-tested); other POSIX systems through the poll(2) fallback, untested | Live builds (`DETERMINISTIC=0`): epoll/poll(2) readiness reactor, pthread blocking pool, native sockets, files, processes and signals. Deterministic builds keep the in-memory backends |
| `ASX_PROFILE_WIN32` | Windows (MSVC) | BCrypt entropy in live builds (the default init installs it); QueryPerformanceCounter clock and debugger/stderr logging through `asx_win32_hooks_install`. No native I/O yet: no sockets or IOCP (the reactor is a timed sleep that reports no readiness), no blocking pool, and net/fs run on the in-memory backends |
| `ASX_PROFILE_FREESTANDING` | Bare-metal/embedded | User-supplied hooks, no FS/network assumptions |
| `ASX_PROFILE_EMBEDDED_ROUTER` | OpenWrt/router-class | 4-worker cap; the overload catalog lists reject-at-75% for it (advisory, see below). Arena sizes come from `RESOURCE_CLASS`, not the profile. No native OS I/O. CI runs its unit suite and the Rust fixtures under QEMU on five ISAs |
| `ASX_PROFILE_HFT` | High-frequency trading | 16-worker cap; the overload catalog lists shed-oldest for it (advisory, see below); pairs with the HFT instrumentation module (latency histograms, jitter), which the application feeds |
| `ASX_PROFILE_AUTOMOTIVE` | Safety-critical systems | 16-worker cap; the overload catalog lists backpressure for it (advisory, see below); pairs with the automotive instruments (deadline tracking, watchdog, degraded-mode audit, compliance gate), which the application feeds |
| `ASX_PROFILE_PARALLEL` | Multi-core (planned) | Deterministic logical worker-lane scheduler (64-worker generic cap) that runs every lane on the calling thread; observe-only admission by default |
| `ASX_PROFILE_BROWSER` | Browser/WebAssembly | Native-only surfaces compiled out, browser boundary diagnostics; builds and runs natively, links as a wasm32 module (`make build-wasm32`), and replays the v2 fixtures under node digest-identical to x86_64 (`make test-wasm32-replay`) |

The overload policies named above are entries in a catalog (`src/runtime/overload_catalog.c`, "Per-Profile Overload Policies" below), not behavior of the scheduler: spawn and the scheduler never consult it, and a policy takes effect only where the application evaluates it through the vertical adapters. The one code path that reads the catalog's forbid mask is `asx_channel_create_unbounded`.

Profiles are meant to control operational envelopes (limits, defaults, instrumentation), never semantic behavior. That is checked by executing the Rust-captured fixtures under every profile build (`make profile-parity`) and by the resource-pressure gate.

## Architecture

```text
                       ┌──────────────────────────────────────────┐
                       │                Inputs                    │
                       │  scenarios | API calls | trace files     │
                       └──────────────────────────────────────────┘
                                          │
                                          ▼
┌───────────────────────────────────────────────────────────────────────┐
│                      asx_core                                         │
│  IDs + generation counters | outcomes | budgets | cancel + witness    │
│  combinators | symbols + typed values | epochs | circuit breakers     │
│  ghost monitors | error taxonomy | codec schema                       │
└───────────────────────────────────────────────────────────────────────┘
                                          │
                                          ▼
┌───────────────────────────────────────────────────────────────────────┐
│                   asx_runtime_kernel                                  │
│  scheduler | builder | region/task/obligation lifecycle | cancel      │
│  timer wheel | waker | blocking pool | I/O driver | deadline monitor  │
│  telemetry | trace | replay | virtual time | event log | snapshot     │
│  HFT instrument | automotive instrument | diagnostics | config reload │
└───────────────────────────────────────────────────────────────────────┘
      │             │             │             │             │
      ▼             ▼             ▼             ▼             ▼
┌────────────┐┌────────────┐┌────────────┐┌────────────┐┌────────────┐
│  Channels  ││    Sync    ││   Actors   ││   Codecs   ││  Profiles  │
│ MPSC,1shot ││ Mutex,Sem  ││ Supervisor ││  JSON+BIN  ││ 9 targets  │
│ Bcast,Watch││ Barrier    ││ Mailbox    ││  Schema    ││ 3 platform │
│ Session    ││ Once,Notify││            ││  Equiv     ││  adapters  │
└────────────┘└────────────┘└────────────┘└────────────┘└────────────┘
      │             │             │             │             │
      └─────────────┴─────────────┴──────┬──────┴─────────────┘
                                         ▼
           ┌─────────────────────────────────────────────────────┐
           │         Observability + Evidence Layer              │
           │  evidence sinks | monitors | diagnostics | audit    │
           │  telemetry digests | conformance | inspection       │
           └─────────────────────────────────────────────────────┘
                      │                             │
                      ▼                             ▼
         ┌──────────────────────┐     ┌──────────────────────────┐
         │ Trace/Replay/Fuzz   │     │  Runtime Deployments      │
         │ digest-stable       │     │  server | router | edge   │
         │ evidence artifacts  │     │  HFT | automotive | Win32 │
         └──────────────────────┘     └──────────────────────────┘
```

## Repository Layout

```text
include/asx/                 Public C headers
  asx.h                      Umbrella header (single #include entry point)
  asx_status.h               Error codes with categories and recovery guidance
  asx_config.h               Profile, resource class, hook, and fault injection types
  asx_ids.h                  Handle types, type tags, lifecycle enums, cancel kinds
  core/                      Symbols, budgets, cancel, channels, combinators, epochs, circuit breakers
  runtime/                   Scheduler, builder, blocking, I/O, deadline, HFT, automotive
  sync/                      Sync primitives (mutex, rwlock, semaphore, barrier, once, notify)
  codec/                     Codec abstraction + equivalence checking
  ...                        + actor, cx, time, bytes, stream, security, net, fs, evidence, health, etc.

src/                         C sources, one directory per subsystem
  core/                      Status, cancel, combinators, symbols, epochs, circuit breakers
  runtime/                   Scheduler, lifecycle, builder, blocking, I/O, deadline, instruments
  channel/                   MPSC, oneshot, broadcast, watch, session
  platform/                  POSIX (hooks, net, fs, process, signal), Win32, freestanding adapters
  ...                        + sync, actor, time, bytes, cx, codec, security, net, fs, process, etc.

tests/                       C test programs across the verification lanes
  unit/                      Module unit tests, by subsystem
  e2e/                       End-to-end scenario programs (+ shell harnesses)
  invariant/                 Lifecycle/quiescence invariant suites
  vignettes/                 API ergonomics demonstrations
  conformance/               Rust parity + codec/profile equivalence suites
  fuzz/                      Differential fuzzing harnesses
  formal/                    Algebraic, CBMC-compatible (run natively), and litmus checks
  ...                        + ABI, bench, and embedded support programs under tests/abi, tests/bench, tests/embedded

examples/                    Example programs
fixtures/rust_reference_v2/  Fixtures captured from the Rust runtime (tools/twin_run), replayed by make conformance
tools/                       CI, capture, replay, fuzz, and minimization tooling
docs/                        Port architecture, parity tracking, deployment hardening
```

The tree holds <!-- fact:header_files -->130<!-- /fact --> public headers
(<!-- fact:headers_core -->22<!-- /fact --> in `core/`,
<!-- fact:headers_runtime -->31<!-- /fact --> in `runtime/`), <!-- fact:source_files -->140<!-- /fact -->
C sources (<!-- fact:sources_core -->18<!-- /fact --> in `core/`,
<!-- fact:sources_runtime -->43<!-- /fact --> in `runtime/`,
<!-- fact:sources_platform -->8<!-- /fact --> in `platform/`),
<!-- fact:test_programs -->238<!-- /fact --> C test programs and
<!-- fact:examples -->14<!-- /fact --> examples (`make lint-docs` checks these numbers
against `tools/count_inventory.sh`).

## Performance and Footprint

Design properties (these describe the code; none of them is a benchmark result):

- the default scheduler sweeps the task arena in index order each round, so a round costs O(arena size); that order is what makes it deterministic,
- O(1) timer cancel via generation-safe handles,
- no heap allocation in the kernel (regions, tasks, obligations, timers, channels, scheduler): its arenas are static and sized at build time. The fixture codec (`asx_codec_*`) is the exception; it grows its buffers with the C library's `malloc`/`realloc`,
- deterministic digest stability across repeated runs with identical seed/input (deterministic builds),
- deterministic exhaustion behavior at each resource class's limits.

### Measured footprint

`make size-report` builds the kernel-only archive (`make kernel-only`: the
library without the conformance interpreter, the CLI and the protocol models)
and `examples/ex_quickstart.c` linked against it, and reads text, data and bss
back from `size`. These figures are its report at `771d46c` (x86-64, gcc 15,
release; a cross-compiled target differs). Flash is text + data, RAM is bss;
the plan's targets are the kernel-only archive under 64 KiB for CORE and
128 KiB for EMBEDDED_ROUTER; the hard threshold is twice the target.

| Build | Kernel archive, flash | Quickstart, flash | Quickstart, bss | Target (hard) | Verdict |
|---|---|---|---|---|---|
| CORE, default class | 704,747 B (688 KiB) | 439,168 B (429 KiB) | 1,171,472 B (1,144 KiB) | 64 KiB (128 KiB) | over hard |
| CORE, R1 | 704,335 B (688 KiB) | 438,832 B (429 KiB) | 931,696 B (910 KiB) | 64 KiB (128 KiB) | over hard |
| EMBEDDED_ROUTER, default class | 703,875 B (687 KiB) | 438,400 B (428 KiB) | 1,167,856 B (1,140 KiB) | 128 KiB (256 KiB) | over hard |
| EMBEDDED_ROUTER, R1 | 703,463 B (687 KiB) | 438,064 B (428 KiB) | 928,080 B (906 KiB) | 128 KiB (256 KiB) | over hard |

Neither target is met: the CORE kernel archive is 5.4 times its hard
threshold and the EMBEDDED_ROUTER one 2.7 times. A resource class does not
change flash, only the arenas. R1 bss in the table predates `049f83b`, where
R1 began to size the network, actor, supervisor, capture, ledger and ring
arenas too; after it the CORE R1 kernel-only quickstart links with 293,120 B
(286 KiB) of bss, the figure the R1 table above gives. The footprint
reduction is tracked in `bd-dkfs`, and the report's per-object ranking
(`report.txt`, `--bss-top`) says where the remaining bss is. These are host
numbers: nothing here has been measured on a device.

The quickstart column has moved since that report (`bd-dkfs`; measured by
hand with `make kernel-only-quickstart BUILD_TYPE=release PROFILE=CORE
RESOURCE_CLASS=1` at `82d9677`, not by a new `make size-report`): 438,832 B at
`771d46c`, 410,223 B once the network, file-system, process and signal
modules were no longer linked unless used (they register their reset when
first used), 131,226 B with release builds compiling `-ffunction-sections
-fdata-sections` and linking `--gc-sections` (`-dead_strip` on Darwin), and
112,042 B without the host's unwind tables. That is 152,144 B of bss and a
flash figure under the 128 KiB hard threshold and over the 64 KiB target.
The kernel archive, the other figure in the table, is a sum of objects: it
does not move with a link flag.

**On bare-metal cores, under qemu** (`make test-baremetal-qemu`, measured at
`dec63cd` on worker B with arm-none-eabi-gcc 14.2.1 + newlib 4.6,
riscv64-unknown-elf-gcc 14.2.0 + picolibc 1.8.10 and qemu 10.2.1; `-O2
-DNDEBUG`, `--gc-sections`; not a device). Each image is the library, the
conformance interpreter, a harness and the 331 embedded fixtures
(`tests/baremetal/subset.txt`: every v2 fixture of at most 16 KiB), linked
for a Cortex-M4 (FREESTANDING, `mps2-an386`) or a RISC-V 32 core
(EMBEDDED_ROUTER, `rv32imac`, `virt`). Every digest line it prints equals the
host's on classes 2 and 3; class 1 differs from the host on exactly 18
fixtures, which need more arena slots than R1 has (4 regions, 2
supervisors; `tests/baremetal/exceeds_r1.txt`). Bytes; flash is text + data,
RAM is bss (it includes a 32 KiB stack and a 64 KiB heap reservation).
"Kernel" is the part of the library the interpreter links, not a kernel-only
application; "image" adds the interpreter (whose static buffers are most of
the bss) and 1.8 MB of fixtures.

| Core, class | Image flash | Image bss | Kernel flash | Kernel bss |
|---|---|---|---|---|
| Cortex-M4, R1 | 2,125,704 | 5,383,824 | 140,555 | 134,589 |
| Cortex-M4, R2 | 2,125,192 | 6,545,600 | 140,127 | 684,173 |
| Cortex-M4, R3 | 2,126,280 | 10,193,984 | 141,167 | 2,005,517 |
| RISC-V 32, R1 | 2,131,002 | 5,298,664 | 168,565 | 135,168 |
| RISC-V 32, R2 | 2,132,018 | 6,470,040 | 169,811 | 685,904 |
| RISC-V 32, R3 | 2,131,418 | 10,154,328 | 169,255 | 2,009,360 |

The kernel's flash is 137 KiB on the Cortex-M4 and 165 KiB on the RISC-V 32
core: over the 128 KiB target of EMBEDDED_ROUTER in the table above and
under its 256 KiB hard threshold (a different measure from that table's
kernel-only archive, which is a sum of objects, and from its linked
quickstart). Its bss grows with the class from about 130 KiB (R1) to 2 MiB
(R3). Nothing here was measured on a device, and the interpreter is not a
router workload: the run shows that the kernel gives the same digests on a
32-bit Cortex-M4 and a RISC-V 32 core as on x86-64, and what that part of
it costs there.

**On musl, under qemu-user** (`make test-musl-qemu`, measured at `c860b02` on
worker B; static binaries built by `zig cc` 0.14.1 (clang 19.1.7) against the
musl 1.2.5 sources it carries, `-Os -DNDEBUG --gc-sections` (`MUSL_OPT`),
EMBEDDED_ROUTER; run by qemu-user 10.2.1; not OpenWrt's own toolchain and not
a device). The targets are a big-endian MIPS32r2 (o32, soft float: the ABI
and endianness of OpenWrt's `mips_24kc`) and aarch64. The conformance runner
replays the same 331 fixtures and every line equals the host's on class 2,
and on class 1 except the same 18 fixtures; a one-byte corruption of one
fixture is caught. The footprint a router application pays is the kernel-only
static app (`tools/musl/kernel_min.c`: one region, one task, one channel,
linked against the `ASX_KERNEL_ONLY` sources with no interpreter, writing
with `write(2)`: a `printf` in it alone cost 20 KiB of musl's formatter and
soft-float helpers). Bytes, flash = text + data; the LTO columns are
`MUSL_LTO=-flto` (whole program at once), which the CI job holds to the same
digests:

| Target, class | Flash, -Os | bss | Flash, -Os -flto | bss, LTO | Runner text | Runner bss |
|---|---|---|---|---|---|---|
| mips (BE), R1 | 122,776 | 135,576 | 50,120 | 75,608 | 503,904 | 33,229,428 |
| mips (BE), R2 | 125,736 | 686,312 | 52,424 | 448,104 | 508,248 | 34,410,020 |
| aarch64, R1 | 90,332 | 148,688 | 37,488 | 82,928 | 394,948 | 33,362,860 |
| aarch64, R2 | 90,888 | 720,368 | 38,000 | 463,648 | 395,964 | 34,631,964 |

The kernel-only app's flash on the mips router target is 120 KiB at R1 and
123 KiB at R2: under the 128 KiB target of EMBEDDED_ROUTER (it was 168 KiB
with `printf` at `-O2`: 172,100 B, then 151,524 B with `write(2)`, then
122,776 B with `-Os`; `bd-dkfs`). aarch64 is 88 KiB. It is a different figure
from the kernel-only archive of the table above, which is a sum of objects,
and from the quickstart. In an attribution build of the same app at mips R1
(122,704 B of text, symbols kept), 102,283 are the kernel, 4,920 musl, 812 the app, 636 compiler runtime and 14,053 have
no symbol (literals, tables). Its bss is 132 KiB at R1 and 670 KiB at R2. The
runner's bss is the interpreter's static buffers. No device has run this:
`bd-9kll.15.8`'s physical-device half is open.

The perf workflow (`.github/workflows/perf.yml`, pushes to `main`) uses separate
`build/perf-core` and `build/perf-hft` directories. A CORE SLO failure no
longer suppresses HFT or CORE size/cold-start collection when their build
and benchmark prerequisites succeed. Size checks measure the CORE release
`libasx.a` against `tools/ci/size_cold_start_baselines.json`.
The dashboard (`tools/ci/run_evidence_dashboard.sh`) consumes the actual
CORE/HFT SLO and CORE size reports, verifies their bytes against the manifest
for the same workflow SHA and run, and checks the recorded step outcomes.
Failed or missing evidence yields `fail` or `incomplete`; passing this perf
scope still leaves full release readiness incomplete.

As of 2026-10-12, hosted revision `84ca5f40` passes 39/41 CORE and 38/41
HFT checks; both profiles execute. CORE's single-task p99.99 is 20,388 ns
against 15,000 ns. HFT's pressure and timer-cancel p99.9 exceed their limits,
and both baselines exceed the unchanged 120-day freshness limit.
Size/cold-start passes 3/10 checks. Baselines and budgets remain unchanged;
P2 remains in progress, including raw-sample/profile evidence, governed
baseline refresh and automotive acceptance. See
`docs/REALITY_CHECK_AND_BRIDGE_PLAN.md` for revision-bound results and limits.

### C against Rust

`make perf-compare` (one command, `rch exec -- make perf-compare` on a worker)
runs the same workloads on asupersync's current-thread runtime and on `asx`
in one process, one sample of each engine in turn so both see the same host
in the same minute (`tools/perf_compare`, the pinned asupersync rev linked as
a library, `asx` through its C ABI in the release build). It reports per
operation p50, p95, p99, the mean and the coefficient of variation, and flags
a row whose cv is above 5% as noise. The workloads are spawn plus join, yield,
an mpsc ping-pong, cancel latency, timer arm and cancel on a wheel, and region
open and close (asupersync's side of the last one is not reachable through
its public runtime API); TCP request/response and HTTP/1.1 keep-alive are not
run. `asx` holds its objects in fixed arenas, so its spawn, timer and region
workloads run in batches no larger than the arena and the report records the
batch sizes. No comparison figures are published here: the harness has not
been run on a recorded host yet, and this README states no number it has not
measured.

Recommended benchmark flow:

```bash
make bench
make bench-json
make parallel-parity
make test-e2e-parallel
rch exec -- make parallel-bench-json
rch exec -- make parallel-bench-gate
rch exec -- make wave-c-acceptance-demo
make bench PROFILE=EMBEDDED_ROUTER
make profile-parity
```

## Testing and Quality Gates

`asx` currently ships with <!-- fact:test_programs -->238<!-- /fact --> tracked C test programs across 7 categories in
the checked-in `tests/` tree. Individual assertion counts evolve over time; see
`tests/TEST.md` for the current indexed suite inventory and per-suite case
totals where tracked.

| Category | Files | Coverage |
|---|---|---|
| **Unit tests** | <!-- fact:test_unit -->174<!-- /fact --> | Broad public API and subsystem coverage across the current tree |
| **End-to-end scenarios** | <!-- fact:test_e2e -->24<!-- /fact --> | Core lifecycle, automotive, HFT, codec parity, continuity, network surfaces, POSIX adapter, HTTP server on real sockets, native record and lab replay (browser and CLI lanes are shell families) |
| **Invariant tests** | <!-- fact:test_invariant -->3<!-- /fact --> | Lifecycle transition legality, quiescence, obligation linearity |
| **API vignettes** | <!-- fact:test_vignettes -->12<!-- /fact --> | Ergonomics and usage pattern demonstrations |
| **Conformance** | <!-- fact:test_conformance -->6<!-- /fact --> | Codec round-trip equivalence, profile-variant fixture equivalence, parallel worker-count parity, API misuse, resource-pressure failure atomicity (the Rust parity runner is `tools/conformance/runner.c`) |
| **Fuzz** | <!-- fact:test_fuzz -->5<!-- /fact --> | C fuzz harness, minimizer, grammar vector generators (Rust-vs-C fuzzing is `make fuzz-differential`, driven by `tools/twin_run`) |
| **Formal verification** | <!-- fact:test_formal -->14<!-- /fact --> | Algebraic property suites, CBMC-compatible transition harnesses (run natively, not under CBMC), litmus tests |

Gate commands (the CI table below says which jobs run which):

```bash
make test               # Default local suites: unit + invariant + conformance-c + vignette
make test-unit          # Current unit test suite set in tests/unit/
make test-invariants    # Lifecycle and quiescence invariants
make test-conformance-c # The tests/conformance/*_test.c programs (codec, profile, parallel parity, misuse, pressure)
make test-vignettes     # API ergonomics demonstrations
make test-e2e           # Every e2e family (tests/e2e/run_all.sh)
make fixture-integrity  # Fixture schema, provenance, digest recompute, codec round trip
make test-gates         # Gate negative controls (bad fixtures rejected, planted bugs caught)
make conformance        # Rust parity: every v2 fixture executed in C and compared
make conformance-ghost  # The same corpus under the ghost monitors (zero violations)
make conformance-asan   # The same corpus under ASan+UBSan
make fuzz-differential  # Seeded Rust-vs-C fuzzing (needs Rust + pinned schema validator)
make test-fuzz-differential # Live Rust oracle, planted C mutation and minimizer controls
make codec-equivalence  # Rust fixtures executed in JSON/BIN builds, plus recorded legacy digests
make profile-parity     # Rust fixtures executed in eight host profiles, plus recorded legacy digests
make fuzz-smoke         # C determinism and crash checks only
make formal-check       # Transition harnesses + algebraic + litmus (native; no CBMC run)
make ci-embedded-matrix # Cross-target embedded builds (size/layout rows; not run)
make test-unit TARGET=mips-linux-gnu PROFILE=EMBEDDED_ROUTER BUILD_DIR=build/qemu-mips \
  LDFLAGS=-static TEST_EXEC=qemu-mips-static  # Unit suite under QEMU (also: make conformance ...)
make check              # Local gate: format, lint gates, build, make test, model check, ABI, formal
make check-ci           # Wider local approximation of CI (see "Local vs CI" below)
```

## Release Artifacts and Integrity

No release has been cut: the repository has no tag and no GitHub release. The
release workflow (`.github/workflows/release.yml`, triggered by pushing a `v*`
tag) has never run, so the bundle, checksum and Sigstore steps below are what it
is written to produce, not something a tagged build has demonstrated. The
`make release-artifacts` commands do run locally.

Per-target release contract of that workflow:

- `asx-<target>.tar.xz`
- `asx-<target>.tar.xz.sha256`
- `asx-<target>.tar.xz.sigstore.json`
- `asx-<target>.provenance.json`

Build artifacts locally:

```bash
# Binary package (libasx.a + public headers)
make release-artifacts RELEASE_VERSION=0.1.0 RELEASE_TARGET=linux-x86_64 PROFILE=CORE CODEC=BIN DETERMINISTIC=1

# Binary package install/quickstart smoke
make release-install-smoke RELEASE_INSTALL_SMOKE_VERSION=0.1.0 RELEASE_INSTALL_SMOKE_TARGET=linux-x86_64

# Source package
make release-artifacts RELEASE_VERSION=0.1.0 RELEASE_TARGET=source RELEASE_KIND=source
```

Notes:
- `ASX_ENABLE_SIGSTORE=1` enables keyless Sigstore bundle generation when `cosign` is available.
- `ASX_USE_RCH=auto` keeps local release builds compatible with remote build offload.
- Root `rust-toolchain.toml` pins `nightly-2026-08-31`, the fleet-wide nightly that asupersync also pins, so `rch` does not infer a machine-specific nightly snapshot for C-only `make` lanes.
- Operational release/rollback checklist: `docs/DEPLOYMENT_HARDENING.md` ("Release Verification and Rollback Runbook").

## How It Works: Internal Design

This section covers the algorithms, data structures, and design patterns behind the API surface. None of this is required to use the library, but it helps when reasoning about performance characteristics and failure modes.

### Generation-Safe Handles

Regions, tasks, obligations and channels are 64-bit opaque handles with a packed layout:

```
[16-bit type_tag | 16-bit state_mask | 16-bit generation | 16-bit slot_index]
```

Timers use a `{slot, generation}` struct handle instead, and cancel witnesses are numbered from a counter.

When a slot is recycled, its generation counter increments (channel, timer and witness counters skip zero to avoid sentinel collision). Old handles still carry the old generation, so a stale handle fails in O(1): `ASX_E_STALE_HANDLE` if the slot has been reused, `ASX_E_NOT_FOUND` if it is free. The check is a single `uint16_t` comparison, with no hash table lookups or reference counting.

Each handle also carries a 16-bit mask field. Its bits 0-5 record the entity's state when the handle was issued, one bit per state (`asx_handle_state_allowed`); it is not updated afterwards, and the runtime checks state from the arena slot. Bits 6-9 are the **runtime tag** (`asx_handle_runtime_tag`, `asx_handle_with_runtime_tag`): which live runtime issued the handle, 0 to 14 (at most 15 live runtimes; a build's capacity is 1 by default). The first runtime is tag 0, so its handles are byte-identical to handles issued before the tag existed and every recorded digest is unchanged. Bits 10-15 are reserved zero. Every lifecycle state fits in bits 0-5, and `asx_ids.h` fails the build if a state is added past bit 5. A handle names its runtime, so two runtimes that issue the same slot and generation issue different handles, and a handle is refused by a runtime that did not issue it instead of resolving to that runtime's coincident slot.

Region, task, obligation and channel lookups check the type tag, so type confusion across those entity families is caught at the handle layer, not deep inside business logic.

### Wake-Driven Deterministic Scheduler

`asx_scheduler_run(region, budget)` drives a whole region **subtree**. Within a round the cancel lane (tasks with a cancel request, by cleanup priority) is polled first, then the timed lane (the tasks a due wake timer woke, earliest deadline first), then the other tasks by budget priority, higher first; within one priority in ascending arena index, and after 16 cancel-lane polls in a row one timed or ready task goes next. `make bench-sched-ab` prints what this order costs against the arena order it replaced. The same tasks and seed produce identical event sequences across runs, platforms, and profiles. `ASX_OK` means every task in the subtree completed; the regions themselves stay open until `asx_region_close` or `asx_region_drain` closes them.

`asx_scheduler_use_lab_dispatch(seed)` switches to the dispatch model of Rust asupersync's `LabRuntime` (one worker): each step draws one value from a seeded xorshift64 and polls a single task. The task comes from the cancel lane (up to 16 in a row) before the ready lane, at the highest priority, the step's value picking among equal-priority entries in wake order. Due timers wake their tasks in timer-wheel order. Each task also gets Rust's per-task entropy stream (a DetEntropy fork keyed by the task's id in a shadow of Rust's task arena), from which a race picks its winner among members ready in the same round, as Rust's `race_all` does. The conformance oracle runs every scenario this way, and with the same scenario and seed the C and Rust runs dispatch identically (`make conformance`, `make fuzz-differential`).

Tasks are **wake-driven**, not busy-polled. A poll function that must wait calls `asx_task_park(self)` (directly, or through a primitive that does it for it: sleep, join, channel receive, mutex, socket read, actor mailbox, ...) and returns `ASX_E_PENDING`. The task is not polled again until something wakes it: `asx_task_wake`, a waker signal, a task timer, I/O readiness, a joined task completing, or cancellation. A task that returns `ASX_E_PENDING` without parking simply yields.

Each round:
1. Polls every live, non-parked task in the subtree in index order. Deadline and poll-quota budgets are enforced before each poll, consuming one poll unit per call.
2. Completes tasks that return a final status, recording the outcome by severity: PANICKED (`asx_task_panic`) > CANCELLED (a pending cancel dominates) > ERR > OK. A cancelled task's error is its acknowledgement and is not a fault.
3. Never force-completes a cancelled task (as in Rust): a spent cleanup budget only strengthens its cancel reason to `POLL_QUOTA`. The opt-in `asx_runtime_config.cleanup_hard_bound` force-completes tasks whose cleanup polls are spent (masked tasks exempt), a deviation from Rust for deployments that need a hard bound.
4. When nothing is runnable it **idles** instead of spinning: unpark cancelled tasks not yet polled since their cancel, drain wakers, fire due timers (the runtime timer wheel, in the order it wakes them), and otherwise block in the reactor until I/O, a cross-thread wake, or the next timer. In deterministic builds the virtual clock jumps straight to the next timer. When nothing can ever wake the parked tasks, it returns `ASX_E_WOULD_BLOCK`.
5. Returns `ASX_OK` at quiescence, `ASX_E_POLL_BUDGET_EXHAUSTED` when the caller's poll budget runs out, or `ASX_E_TIMED_OUT` when its deadline passes.

Tasks in the FINALIZING phase complete without consuming poll units, ensuring cleanup can finish even under tight budgets. Tasks can be joined (`asx_task_join_poll` parks until the target completes), watched (`asx_task_watch`, monitor semantics), or detached. Arena slots are recycled with generation bumps, so long-running servers do not exhaust the task, region, or obligation arenas.

### Budget Algebra

Budgets are composable resource constraints with four dimensions: **deadline** (absolute nanosecond timestamp), **poll quota** (max poll calls), **cost quota** (abstract cost units), and **priority** (scheduling weight).

The key operation is the **meet** (componentwise tightening):

```
meet(a, b).deadline   = min(a.deadline,   b.deadline)     // ASX_TIME_INFINITE = unconstrained
meet(a, b).poll_quota = min(a.poll_quota, b.poll_quota)
meet(a, b).cost_quota = min(a.cost_quota, b.cost_quota)   // UINT64_MAX = unconstrained
meet(a, b).priority   = max(a.priority,   b.priority)     // most urgent wins
```

A deadline of 0 is a deadline, due at once (Rust's `Some(Time::ZERO)`); only `ASX_TIME_INFINITE` means none. As in Rust asupersync's `Budget::combine`, priority meets upward: `asx_budget_infinite()` has priority 0 (the identity), `asx_budget_zero()` has 255 (absorbing), and ordinary budgets (`asx_budget_new()`, `asx_budget_from_polls()`) default to 128. Both the default sweep scheduler and lab dispatch order tasks by budget priority; a cancelled task goes by its cleanup priority.

This means budgets compose correctly: if a task has a 100-poll budget and its region has a 50-poll budget, the effective budget is 50. Cleanup budgets for cancellation follow the same rule: each cancel request's cleanup budget is met into the task's (severity 5, SHUTDOWN, gets 50 cleanup polls; severity 0, USER, gets 1,000). When the task acknowledges its cancel at a checkpoint, the cleanup budget replaces its budget (no deadline or cost quota, the cleanup priority), as Rust's `acknowledge_cancel` does; a later request during cleanup replaces it again with the met budget. Read it with `asx_task_get_cleanup_budget`.

Budgets are **enforced**, not advisory. Regions carry a budget that child regions (`asx_region_open_child_with_budget`) inherit through the meet, so a child can only tighten it. A task spawned from a task inherits its spawner's budget (or, spawned into a region the spawner opened, that region's); a task the host spawns takes only the budget it is given (`asx_task_spawn_with_budget`), as Rust's `create_task` does:

| Dimension | Enforcement | Cancel kind |
|---|---|---|
| deadline | checked before every poll and at every checkpoint; a parked task arms its deadline as a timer, so it wakes up in order to be cancelled | `DEADLINE` |
| poll quota | decremented per poll; at zero the task is cancelled | `POLL_QUOTA` |
| cost quota | `asx_task_consume_cost(self, n)` charges abstract cost, as Rust's `Budget::consume_cost`: a charge the quota cannot cover is refused (`ASX_E_COST_QUOTA_EXHAUSTED`, nothing changes); a checkpoint that finds the quota spent to exactly 0 cancels the task | `COST_BUDGET` |

Separate from that budget, a region and a Cx carry a **capability budget** (`asx_capability_budget`, Rust's `CapabilityBudget`): optional envelopes for memory, CPU, I/O, cleanup and artifact bytes. A child region's is the meet of its parent's and its own (a dimension only one side has is kept, both give the smaller), so it can only tighten; a Cx loads its region's at init and `asx_cx_apply_child_capability_budget` narrows it. Admission can require dimensions: a child opened with `asx_region_open_child_with_capability_budget`, `asx_scope_open_child`, or `asx_cx_open_child_region` is refused with `ASX_E_CAPABILITY_BUDGET_REFUSED` (and the dimension in `asx_capability_refusal`) when a required dimension is missing, spent, or masked off as `ASX_CAPABILITY_UNSUPPORTED` by a constrained build (`ASX_CAPABILITY_UNSUPPORTED_DIMENSIONS` or `unsupported_dimension_mask`), before any slot is taken. Bounded reservation, consumption, split/lend, cancellation revocation, and conservation accounting are provided by `<asx/cx/capacity_ticket.h>` (`asx_capacity_pool` and `asx_capacity_ticket`, porting Rust `cx/capacity_ticket.rs` with exact SplitMix64 sibling nonce folding and unit conservation `available + reserved + committed == limit`).

### Cancellation Protocol and Severity Lattice

Cancellation in `asx` is a structured protocol with 11 cancel kinds organized into a 6-level severity lattice:

| Severity | Kinds | Cleanup Budget |
|---|---|---|
| 0 | `USER` | 1,000 polls |
| 1 | `TIMEOUT`, `DEADLINE` | 500 polls |
| 2 | `POLL_QUOTA`, `COST_BUDGET` | 300 polls |
| 3 | `FAIL_FAST`, `RACE_LOST`, `LINKED_EXIT` | 200 polls |
| 4 | `PARENT`, `RESOURCE` | 200 polls |
| 5 | `SHUTDOWN` | 50 polls |

Cancellation strength can only increase, never decrease. If a task already has a pending `TIMEOUT` cancel (severity 1) and receives a `PARENT` cancel (severity 4), the stronger cancel wins. This monotonicity guarantee means cancel waves never weaken; the cleanup budget is the meet of every request's.

The cancellation state machine progresses through four phases:

```
Running → CancelRequested → Cancelling → Finalizing → Completed
```

A task that acknowledges its cancel and then returns finishes through `Finalizing`: the scheduler takes it Cancelling → Finalizing → Completed in the step that sees the return, as Rust's `cleanup_done` then `finalize_done` do, and the runtime trace records each transition. A task that panics completes straight from Cancelling. Canonical vocabulary v2 has no task-state event, so a Rust-captured fixture sees only a task's end state; `tests/unit/runtime/test_cancellation.c` asserts the traced transitions (`natural_return_after_acknowledge_completes_through_finalizing` and its three siblings); the sweep, lab-dispatch and parallel schedulers all take this path.

Each cancel carries an **origin attribution chain** (source region, source task, timestamp, message) so propagation can be traced across cancel waves. The chain is bounded as Rust's is: a descendant's reason keeps at most 15 causes (16 reasons, an estimated 4096 bytes), and a chain cut at the bound is flagged `truncated`. `asx_cancel_reason_chain_links` counts a reason's links.

Cancelling a region (`asx_region_cancel` with a reason, `asx_cancel_propagate` with a kind) reaches its whole subtree: the root's tasks get the requested reason, descendants get `PARENT`. Draining (`asx_region_drain`) closes the subtree parent-first, cancels with `PARENT` the tasks not cancelled yet, runs it to completion, then finalizes it deepest-first; to drain with a reason, as Rust's region close command does, call `asx_region_cancel` first. A parked task is woken by its cancel.

**Masking** (`asx_task_mask` / `asx_task_unmask`, nestable to `ASX_MAX_MASK_DEPTH` = 64, asupersync's `MAX_MASK_DEPTH`: a semantic bound a build cannot change) defers acknowledgement for a critical section, such as committing a transaction or a finalizer. While a task is masked, `asx_checkpoint` reports `masked = 1` instead of `cancelled`, the cancel can still strengthen, and even the opt-in hard cleanup bound neither consumes cleanup polls nor force-completes the task. The cancel becomes observable at the first checkpoint after the depth returns to zero.

`asx_task_masked(self, body, user_data)` runs a synchronous callback with one
extra mask and releases that level whenever the callback returns, including
an error or `ASX_E_PENDING`. Nested guards preserve the outer mask. Balance any
additional raw masks inside the callback and return normally; a pending return
does not hold the guard across polls, and `longjmp` cannot unwind it. Failed
admission invokes no callback. The API returns the callback's status unless
releasing the mask fails.

### Obligations: Holders and Leak Policy

An obligation (send permit, ack, lease, I/O op, semaphore permit, transaction) is a linear resource that must be committed or aborted exactly once. Each records its **kind** and its **holder task**, and there is no obligation without one, as Rust creates a token only through a task: `asx_obligation_reserve` binds the task being polled and is refused with `ASX_E_PERMISSION_DENIED` outside a poll (it creates nothing), and `asx_obligation_reserve_ex` takes an explicit kind and a live holder of the region, which is how the host reserves on a task's behalf (`ASX_INVALID_ID` is `ASX_E_INVALID_ARGUMENT`). Only the holder's own poll commits, aborts or drops it; the host, outside any poll, has no authority over it. When a holder completes with obligations still reserved, the runtime resolves them deterministically:

- A tracked **permit** (a send permit reserved with the task's Cx, a semaphore permit acquired with it) is dropped with its holder, as Rust drops the task body's locals: its channel slot or permits go back, and the obligation resolves as that permit's Rust `Drop` resolves it (a send permit aborts with `CANCEL`, a semaphore permit commits). The permit value is spent afterwards. Nothing leaks.
- The other obligations are **leaks**, whether or not the holder was cancelled: a Rust task body that ends holding an unresolved obligation token drops it, and the drop posts a leak. They are handled by the configured `leak_response`:
  - `PANIC` (the default, as in Rust) routes the leak through region fault containment, so FAIL_FAST surfaces `ASX_E_UNRESOLVED_OBLIGATIONS` from the scheduler. Code that leaks on purpose sets another response explicitly.
  - `LOG` warns.
  - `SILENT` records them.
  - `RECOVER` aborts them with reason `ERROR`, as Rust's Recover does; they still count as leaks.
- `leak_escalation` switches to a stricter response once the leak count reaches a threshold. As in Rust, the leak that reaches it is the first one escalated.

A region's close follows Rust's finalization order: its cleanup stack drains (LIFO), any tasks spawned for explicit cleanup finish, then any obligation of the region still reserved (none is left once its holder has completed, since that completion settles it, so this is a net under the completion path) is handled under the same leak policy as one batch, and the region closes. Under `PANIC` the close fails fast with `ASX_E_UNRESOLVED_OBLIGATIONS` first. `asx_region_get_close_outcome` reads a region's recorded close outcome, as Rust's `region_close_outcome` does: the outcomes of its tasks joined, including explicit cleanup tasks, or, if none completed, `CANCELLED` for a cancelled region and `OK` otherwise.

`asx_obligation_get_info` and `asx_obligation_leak_count` expose the results.

### Two-Phase Channel Protocol

MPSC channels use a two-phase send protocol to enable backpressure without blocking:

1. **Reserve**: Claims one slot in the bounded queue, returning a permit token. If `(queue_len + reserved_count) >= capacity`, returns `ASX_E_CHANNEL_FULL` immediately.
2. **Send** (via permit): Enqueues the value FIFO. The permit is consumed.
   **OR Abort** (via permit): Returns the slot without enqueuing. The permit is consumed.

This separation means a sender can check capacity before committing to a send, and can back out without data loss. The capacity invariant `queue_len + reserved_count <= capacity` is maintained atomically. Permit tokens are monotonic (skipping zero as a sentinel) to prevent token reuse.

Channel lifecycle flows through OPEN, SENDER_CLOSED, RECEIVER_CLOSED, and FULLY_CLOSED states with appropriate error codes (`ASX_E_DISCONNECTED`, `ASX_E_WOULD_BLOCK`) at each transition.

### Timer Wheel with Deterministic Ordering

The timer wheel (`src/time/timer_wheel.c`) is a port of Rust asupersync's `TimerWheel`: four levels of 256 slots (1 ms, 256 ms, 65.5 s and 4.66 h per slot), a ready list, and a deadline-ordered overflow heap for timers more than 24 hours out, all in a fixed arena with O(1) cancel via generation-safe handles. The scheduler's task timers (sleeps and lab budget deadlines) use one instance of it, sized for two timers per task; `asx_timer_wheel_global(rt)` is a second instance, one per runtime, for application code (`asx_deadline_arm(rt, ...)`, `asx_timer_register`).

What fires, and in which order, is a property of that structure, not of a sort by deadline:

- A timer is filed by its deadline's **1 ms tick**. Timers in one tick fire in the order they reached the slot: registration order for timers placed directly, and a timer that came down from a coarser level (one registered 256 ms or more ahead) follows those already in the slot. A timer 5.7 ms out registered before one 5.2 ms out fires first when both come due in one collect, and the same 300 ms deadline registered at time 0 fires after one registered at 100 ms.
- A deadline whose tick has already come goes straight to the ready list, behind the timers already there, so sub-millisecond deadlines fire in registration order.
- A timer that is due but beyond the caller's collect capacity stays registered, in order, for the next collect.

A registration more than the maximum timer duration (7 days, `asx_timer_set_max_duration`) past the wheel's time, measured in whole milliseconds, is **clamped** to that maximum as Rust's `register` does, not refused: the timer fires early and its owner registers again if the true deadline has not come (a sleeper re-polls and re-arms; a budget deadline is registered again for the real one). Deadline arithmetic saturates at the last representable time as Rust's does (`asx_deadline_after` never fails for overflow; `asx_sleep_*` and `asx_timeout_*` inherit it); `ASX_E_TIMER_DURATION_EXCEEDED` remains for an interval that has run out of ticks (`asx_interval_poll` once no later tick exists). A full arena returns `ASX_E_RESOURCE_EXHAUSTED` and changes nothing.

Differences from Rust that cannot change what fires or in which order: a cancelled timer leaves its slot at once (Rust discards it when the slot is visited), the arena is fixed (Rust's grows), and coalescing, off by default in Rust, is not modelled.

### DelayQueue and Interval

`asx_delay_queue` (`include/asx/time/sleep.h`) is Rust's `DelayQueue`: a caller-owned queue of 16 `uint64_t` values that each come due at their own deadline. Entries come out earliest deadline first with ties in insertion order, `asx_delay_queue_reset()` moves an entry and counts as a new insertion (it orders after peers already due at that time), and a key dies with its entry even when its slot is reused. `asx_delay_queue_poll_at()` takes the time; `asx_delay_queue_poll()` reads the runtime clock and waits on the task's traced sleep timer for the earliest deadline, sharing that one timer slot with the task's other sleeps. `asx_interval_tick_at()` is `Interval::tick` as a pure transition: one tick per call, and the deadline moves by the missed-tick behavior (Burst a period on, so a late interval is ticked once per missed tick; Delay a period after the tick's time; Skip to the first boundary after it) only when a tick is due. The queue also keeps what Rust's keeps for a waiting task: the deadline its timer is armed for and the waiter, which an insert or reset needing a re-arm wakes (the task is then polled once more at that instant). `asx_interval_deadline()`, `_remaining()`, `_is_ready()` and the `_reset` family complete `Interval`'s surface. Both are exercised against Rust by the DSL's `interval_*` and `delay_queue_*` steps; only `delay_queue_poll` suspends.

### Ghost Monitors (Debug-Mode Safety Net)

Ghost monitors are compile-time gated behind `ASX_DEBUG_GHOST`, with zero overhead in release builds. They provide four classes of runtime verification:

**Protocol Monitor**: Validates every region, task, and obligation state transition against precomputed transition tables. Invalid transitions (e.g., COMPLETED → RUNNING) are caught immediately and recorded in a ring buffer with entity ID, from-state, to-state, and sequence number. This catches state machine corruption that would otherwise manifest as subtle downstream bugs.

**Linearity Monitor**: Tracks obligation reserve/commit/abort lifecycle and detects double-resolution (calling both commit and abort on the same obligation) and leaks (reserved but never resolved). Each obligation gets exactly one resolution in a valid program; the linearity monitor enforces this at runtime in debug builds.

**Borrow Ledger**: Emulates Rust's borrow checker rules in C. Tracks shared and exclusive borrows per entity and enforces "multiple shared XOR one exclusive, never both." A borrow table of 128 entries records active borrows. `asx_ghost_borrow_shared()` checks for conflicting exclusive borrows; `asx_ghost_borrow_exclusive()` checks for any existing borrow. Violations are recorded with the conflicting entity and borrow type. Nothing in the runtime acquires a borrow yet: only the unit tests do, so the ledger holds nothing in a run and detects no misuse of the runtime today.

**Determinism Monitor**: Records scheduler event keys and flags ordering drift between runs (`asx_ghost_determinism_*`). The lab dispatch records its running schedule certificate at every pick; the runtime's reset between runs keeps a sealed reference (`asx_ghost_reset_run`), and `make conformance-ghost` seals each compared scenario's decisions, runs the scenario again and fails it if the second run's decisions drift, if the monitor saw fewer decisions than the certificate folded, or if the two runs' certificates or semantic digests differ. It sees lab-dispatch decisions only, and compares the first 256 of them one by one.

### Error Taxonomy and Recovery Guidance

Every error code carries structured metadata beyond the numeric value:

- **Category** (17 families): general, transition, region, task, obligation, cancellation, channel, timer, quiescence, resource, handle, hook, affinity, equivalence, replay, config, permission.
- **Recoverability**: `NONE` (not an error: `ASX_OK`, `ASX_E_PENDING`), `TRANSIENT` (retry may help), `PERMANENT` (logic error), `CONTEXT_DEPENDENT` (depends on usage).
- **Recovery action**: `RETRY_IMMEDIATELY`, `RETRY_WITH_BACKOFF`, `REINITIALIZE_CONTEXT`, `PROPAGATE`, `ESCALATE`, `INSPECT_CONFIGURATION`.
- **Backoff hints**: For transient errors, each code specifies initial delay, maximum delay, and maximum retry attempts.

The error ledger maintains a per-task ring buffer (16 entries deep, 64 task slots) that records recent errors with source location (`file:line`), operation name, and monotonic sequence number. This means when a task fails, you can inspect its recent error history without external logging infrastructure.

The `ASX_TRY(expr)` macro provides Rust-style `?` operator behavior in C: it evaluates `expr`, and if the result differs from `ASX_OK`, returns it immediately from the enclosing function.

### Trace, Replay, and Semantic Digests

Every scheduler round, lifecycle transition, and significant event is recorded in a bounded event journal (ring buffer, default 1,024 entries). Each event is a tuple of `(sequence, kind, entity_id, aux)`; the trace keeps a 64-bit emit counter, and each event stores its low 32 bits as `sequence`.

The **trace digest** (`src/runtime/trace.c`) uses FNV-1a mixing (64-bit). Every emitted event is folded in, in order, no later than the moment the ring would overwrite it (or the digest is read), so the digest covers events the ring has already dropped and a short run that never reads it pays no per-event fold cost:

```
hash = 0x517cc1b727220a95   // the asx digest seed, not the FNV-1a offset basis
prime = 0x00000100000001B3
for each emitted event, for each byte of
        sequence (u32 LE), kind (u32 LE), entity_id (u64 LE), aux (u64 LE):
    hash ^= byte
    hash *= prime
```

Two deterministic runs with the same scenario, profile, seed, and runtime version must produce identical trace digests; this is the C runtime's self-consistency check. The parity gates use other digests:
- Rust parity (`make conformance`) compares the canonical vocabulary-v2 trace, snapshot and observations of each scenario exactly (`src/conformance/`, SHA-256 over canonical JSON for digests).
- `make codec-equivalence` executes the v2 Rust captures in JSON and BIN builds and compares recorded legacy digests. Both builds still take JSON scenario input; this checks runtime build modes and trace encoding, not a binary v2 scenario transport. `make profile-parity` executes the same captures under eight host profiles.

A Rust parity mismatch is a semantic drift bug in the C port, not an acceptable variation.

The separate event log (`asx_event_emit`, `src/runtime/event_log.c`) stores the first 512 events of a run; its total count and rolling hash chain cover every event. `asx_event_replay_verify` takes the reference run's total and chain along with its stored events, so a run that matches the stored prefix but emits more, fewer or different events after it does not verify.

### Combinator Composition Model

The poll-based combinators (join, race, select, timeout, first_ok, quorum, race_timeout, retry, retry_timeout, bracket, pipeline, hedge, map_reduce) share the `asx_combinator_poll_fn` interface: each is a poll state machine that returns `ASX_E_PENDING` until terminal, then a final status. This uniformity means combinators compose naturally: a retry combinator can wrap a race combinator, which itself contains timeout-wrapped branches. Bulkhead and rate-limit are non-blocking admission counters (`asx_bulkhead_try_enter`, `asx_rate_limit_try_acquire`), not poll functions.

These combinators run their branches inline in the owner's task, like Rust's `Cx::race` / `Select` over futures, and like those they **drop** their losers rather than drain them. Once race, select or quorum is decided (or a race_timeout expires), every branch still pending is resolved as `ASX_E_CANCELLED` and never polled again. Rust's dropped future releases what it holds in its `Drop`; a C branch does it in its `drop_fn` (`asx_combinator_branch.drop_fn`, set after adding the branch), which the combinator calls exactly once, with the branch's `user_data`, for every branch it drops: race, select and quorum losers, a timed-out inner future, the first_ok branches after the chain ends, the hedge attempt that did not win (a backup never started included), the branches a map_reduce failure leaves pending, and a retry attempt a retry_timeout abandons (`asx_retry_state.drop_fn`). A branch that finished is not dropped. A race or select with no branches is pending until its owner task is cancelled. first_ok checkpoints the owner before each attempt and stops at a cancelled attempt, and a completed pipeline stage starts the next one in the same poll. retry is Rust's `retry` under a `RetryPolicy` (`asx_retry_policy`: attempts, initial and maximum delay, multiplier, jitter; `asx_retry_policy_new` gives Rust's defaults, `asx_retry_policy_immediate` no delay). Between attempts the owner sleeps on its traced timer for Rust's `calculate_delay` (`asx_retry_policy_delay`, bit-for-bit, the jitter seeded from the owner's entropy). A cancel before an attempt or during a delay ends the retry cancelled, and a cancelled attempt is not retried. retry_timeout is Rust's `timeout(retry(...))`. map_reduce stops at the first failing branch, as Rust's executing map-reduce does: the branches still pending are dropped and that failure is the result. Once every branch has succeeded, the reduce runs once over their statuses. A timeout combinator that is still pending arms its owner's wake at the deadline, so it fires even while the inner work is parked. A branch that returns `ASX_E_CANCELLED` is Rust's `Outcome::Cancelled`: join ranks it above any other failure, and a quorum that can no longer be met returns `ASX_E_CANCELLED` if a branch did, else the first failed branch's status (Rust's `InsufficientSuccesses`); a quorum threshold above the branch count is `ASX_E_INVALID_ARGUMENT` before any branch runs.

**Task groups** (`asx/runtime/task_group.h`) provide the full "losers are drained" guarantee over real spawned tasks, porting asupersync's `Scope::race_all` / `join_all` / `first_ok` / `quorum`. The owner drives the group with `asx_task_group_poll(&group, self)`; it parks, and members wake it as they complete. Once a race or quorum is decided, every unfinished member is cancelled with `RACE_LOST` and **awaited to completion** before the group resolves, so a loser's obligations, finalizers, and handles are resolved, never abandoned. Per mode, as in Rust:
- `join_all` awaits its members one by one, in order, and the owner's cancel does not reach them (joins are uninterruptible).
- `first_ok` runs registered attempts (`asx_task_group_add_attempt`) one at a time, in order, until one succeeds; the owner's cancel is passed to the running attempt and stops further attempts.
- `quorum` reports a member's panic even when met, and maps the rest of Rust's `QuorumError` cases onto statuses (see the header).

Ending early drains members the same way:

| Trigger | Members cancelled with | Group result |
|---|---|---|
| owner cancelled | the owner's own reason for race, quorum and first_ok; not at all for join_all | `ASX_E_CANCELLED` (race: or the status of the first member that panicked) |
| group deadline | `TIMEOUT` | `ASX_E_TIMED_OUT` (`ASX_E_THRESHOLD_TIMEOUT` for quorum) |
| `asx_task_group_cancel` | the requested kind | `ASX_E_CANCELLED` |

Under lab dispatch, a race selects among ready members using the owner's
per-task entropy, matching Rust's `race_all`; it draws even when only one
member is ready. Outside lab dispatch it selects the first ready member.

**Outcome aggregation** in join uses a severity lattice: `Ok < Err < Cancelled < Panicked`. The combined outcome of a join is the maximum severity across all branches. This means a join of (Ok, Ok, Err) produces Err, and a join of (Ok, Cancelled) produces Cancelled.

### Circuit Breaker State Machine

The circuit breaker implements the standard three-state pattern with explicit thresholds:

```
                  failure_count >= threshold
    CLOSED ──────────────────────────────────► OPEN
       ▲                                         │
       │  success_count >= threshold              │ manual half_open()
       │                                          ▼
       └──────────────────────────────────── HALF_OPEN
                                                  │
                                        any failure │
                                                  ▼
                                                OPEN
```

In CLOSED state, every successful call resets the consecutive failure counter. In HALF_OPEN state, traffic is limited to `half_open_max_calls` concurrent requests (default 1); additional attempts get `ASX_E_WOULD_BLOCK`. This prevents a thundering herd from overwhelming a recovering service. Once enough probe successes accumulate, the breaker closes and normal operation resumes.

### Epoch-Based Execution Phases

Epochs provide scoped execution phases with three advancement modes:

- **Manual**: The caller explicitly advances via `asx_epoch_advance()`. Useful for test orchestration and phased rollouts.
- **Barrier**: The epoch advances when the number of `asx_epoch_arrive()` calls reaches the number of registered observers (arrivals are counted, not matched to observers). Models N-way synchronization points.
- **Threshold**: The epoch advances when N arrivals occur (configurable threshold). Models quorum-based progression.

Each epoch tracks a monotonic phase counter, an arrival count that resets on advance, and up to 8 observer callbacks notified synchronously on phase transitions. An optional `max_phases` limit prevents unbounded phase growth.

### Adaptive Decision Engine

The adaptive subsystem provides expected-loss minimization for decisions a caller defines (e.g., "should we shed load or accept backpressure?"); the runtime itself routes no decision through it. For each candidate action, it computes:

```
E[Loss(action)] = sum over states: Loss(action, state) * P(state | evidence)
```

Loss values use 16.16 fixed-point arithmetic (no floating point). Posterior probabilities are 0.32 fixed-point. The engine selects the action with minimum expected loss, with fallback to a safe default when confidence is below a configurable threshold or the decision budget is exhausted.

An evidence ledger (ring buffer, 64 entries) records each decision with its selected action, the next-best (counterfactual) action, and contributing evidence terms, so you can reconstruct why a particular path was chosen after the fact.

### Profile Surface Gating

Each deployment profile declares which runtime surfaces are available. The browser profile, for example, gates out filesystem, process, signal, I/O driver, and blocking pool surfaces (and server, gRPC, messaging, TLS and database).

Surface gating works at two levels:
1. **Compile-time**: in a build with `ASX_PROFILE_BROWSER` the native-only surfaces are compiled out, so `asx_spawn_blocking()` is not declared at all and a call is a compile or link error.
2. **Runtime**: `asx_surface_available(profile, surface)` and `asx_surface_gate(surface)` report availability from the profile's table; `asx_surface_gate` returns `ASX_E_PERMISSION_DENIED` for a gated surface.

### Zero-Allocation Arena Design

The kernel subsystems use fixed-size static arenas instead of dynamic allocation (the fixture codec is the exception, see above). The sizes are build-time macros; the capacity table above lists the defaults of all but the error ledger's (16 entries for each of 64 task slots):

| Subsystem | Capacity macro | Slot Type |
|---|---|---|
| Regions | `ASX_MAX_REGIONS` | Region lifecycle state |
| Tasks | `ASX_MAX_TASKS` | Task state + poll function |
| Obligations | `ASX_MAX_OBLIGATIONS` | Reserve/commit/abort state |
| Timers | `ASX_MAX_TIMERS` (application wheel); the scheduler's wheel holds two per task (2 x `ASX_MAX_TASKS`) | Deadline + waker + generation + list links |
| Channels (MPSC) | `ASX_MAX_CHANNELS` | Ring buffer + permits |
| Blocking pool | `ASX_MAX_BLOCKING_TASKS` | Function + result + waker |
| I/O registrations | `ASX_MAX_IO_TOKENS` | fd + interest mask + waker |
| Deadline monitors | `ASX_MAX_DEADLINE_MONITORS` | Target + entity + callback |
| Epochs | `ASX_MAX_EPOCHS` | Policy + phase + observers |
| Ghost violations | `ASX_GHOST_RING_CAPACITY` | Ring buffer |
| Error ledger | `ASX_ERROR_LEDGER_DEPTH` x `ASX_ERROR_LEDGER_TASK_SLOTS` | Ring buffer per task |
| Trace events | `ASX_TRACE_CAPACITY` | Ring buffer |

Slots are reused via generation counters, never freed and reallocated. This design:
- eliminates malloc/free overhead and fragmentation,
- enables deterministic memory footprint (known at compile time),
- suits `ASX_PROFILE_FREESTANDING` targets with no system allocator (the mandatory allocator hook can be backed by a caller-supplied buffer, `asx_static_arena_init` / `asx_static_arena_bind_hooks`),
- allows the allocator to be sealed after initialization (`asx_runtime_seal_allocator()`).

Resource classes (R1/R2/R3, `make RESOURCE_CLASS=1|2|3`) resize the region, task, timer, obligation, channel and trace arenas without changing semantic behavior; the other sizes keep their defaults and can be overridden one macro at a time.

Per region, `asx_region_set_limits` caps live tasks, live child regions and pending obligations, as Rust's `RegionLimits` does: an admission past a cap is refused with `ASX_E_ADMISSION_LIMIT` and changes nothing (a new region is unlimited, `ASX_REGION_UNLIMITED`).

## Stackless Coroutines via Protothread Macros

`asx` implements cooperative multitasking without threads, fibers, or `setjmp`/`longjmp`. Instead, tasks use protothread macros that compile to a switch-case state machine (simplified from `include/asx/runtime/runtime.h`):

<!-- readme-c: excerpt, not compiled (simplified from include/asx/runtime/runtime.h) -->
```c
#define ASX_CO_BEGIN(state)   switch ((state)->line) { case 0u:
#define ASX_CO_YIELD(state)   do { (state)->line = (uint32_t)__LINE__; \
                                   return ASX_E_PENDING; \
                              case __LINE__:; } while (0)
#define ASX_CO_END(state)     } (state)->line = 0u; return ASX_OK
```

On first call, `line` is 0, so execution starts at `case 0u`. When `ASX_CO_YIELD` is hit, the current `__LINE__` is saved and the function returns `ASX_E_PENDING`. On the next poll, the switch jumps directly to that line number via the case label. This gives you checkpoint-like resumption with zero dynamic allocation; all state lives in a caller-provided struct.

Example usage:

```c
#include <asx/asx.h>

typedef struct { uint32_t line; int progress; } my_task_state;

asx_status my_task_poll(void *user_data, asx_task_id self) {
    my_task_state *s = (my_task_state *)user_data;
    (void)self;
    ASX_CO_BEGIN(s);

    s->progress = 0;
    while (s->progress < 10) {
        s->progress++;
        ASX_CO_YIELD(s);  /* return PENDING, resume here next poll */
    }

    ASX_CO_END(s);
}
```

The compiler sees a flat switch statement, with no hidden allocations, no platform-specific assembly, and no longjmp hazards. The same task code compiles for all 9 deployment profiles, since the macros need nothing beyond C99.

## Channel Families

`asx` provides five channel types for different communication patterns, all with fixed capacity. MPSC and session senders see backpressure when a queue is full; broadcast and watch senders never wait and overwrite older values:

### MPSC (Multi-Producer, Single-Consumer)

The primary message-passing channel. Uses the two-phase reserve/send protocol described in the internal design section. Capacity is set per channel at creation, up to `ASX_CHANNEL_MAX_CAPACITY` (64 unless overridden at build time); FIFO ordering, permit-token-based backpressure. Senders are counted as Rust's `Sender` clones are, and each has an identity: a channel starts with the creator's sender, `asx_channel_sender_clone()` adds a producer and returns its own `asx_channel_sender` handle (also how a Rust `WeakSender` is upgraded), and each sender is dropped once, a clone with `asx_channel_sender_drop()` and the creator's with `asx_channel_close_sender()`. A second drop of the same sender, by its handle or a copy, is refused with `ASX_E_INVALID_STATE` and cannot remove another producer's sender (up to `ASX_CHANNEL_MAX_SENDERS` live clones per channel, 16 unless overridden). The sender side closes when the last is dropped, and the receiver then drains the queue and sees `ASX_E_DISCONNECTED`. `asx_channel_seal()` is Rust's `Receiver::close` (later sends refused, the queue kept); `asx_channel_close_receiver()` is the receiver's drop (the queue discarded). `asx_channel_send_evict_oldest()` is the drop-oldest policy (a full channel gives up its oldest queued message, never a reserved slot), `asx_channel_recv_many()` takes a batch of up to `limit` messages, and `asx_channel_closed()` waits for the receiver to close without reserving anything; each matches Rust's `send_evict_oldest`, `recv_many` and `Sender::closed` against captured fixtures. `asx_channel_send_evict_oldest_where()` evicts the oldest queued message a predicate accepts. `asx_channel_create_unbounded()` is Rust's `unbounded_channel`: its senders never wait, and in a bounded-memory runtime "unbounded" means bounded only by the arena, the channel's `ASX_CHANNEL_MAX_CAPACITY` slots; using them up is `ASX_E_RESOURCE_EXHAUSTED`, failure-atomically, not a full channel to park on. A profile whose overload catalog entry forbids unbounded queues (FREESTANDING, EMBEDDED_ROUTER, HFT, BROWSER) refuses creation with `ASX_E_PERMISSION_DENIED`; the unbounded channel has no `send_evict_oldest` or `closed()`, as Rust's `UnboundedSender` has none. Payloads are `uint64_t` tokens. To carry a pointer, send it as `(uint64_t)(uintptr_t)p`, which fits on every supported target; the channel does not know it is a pointer, so a message it drops unreceived is not released for you, where a Rust `T` is dropped, unless you install `asx_channel_set_discard()`: its callback runs exactly once per such message, oldest first, when the receiver is dropped (also after a seal) or the runtime resets, and never for a received message. An eviction hands its message back through `*out_value`, so releasing it is the caller's. Oneshot, broadcast and watch have the same hook (`asx_oneshot_set_discard()`, `asx_broadcast_set_discard()`, `asx_watch_set_discard()`): a sent value nobody received, a message that falls off the broadcast ring or goes with the last receiver, and a watch value that a send replaces or that dies with its channel.

### Oneshot (Single-Value, Single-Use)

Exactly one send, exactly one receive. Optimized for request-reply and initialization signals:

```
EMPTY → (send) → FILLED → (receive) → CONSUMED
EMPTY → (sender dropped before sending) → SENDER_DROPPED
EMPTY or FILLED → (receiver dropped before receiving) → RECEIVER_DROPPED
```

No ring buffer needed, just a single value slot with a 5-state lifecycle. Useful for task spawn result delivery and one-time configuration handoff.

### Broadcast (Multi-Consumer, Lag-Tolerant)

Each receiver sees every message sent after it subscribed, unless it falls behind. Each receiver maintains its own cursor into a shared ring buffer, and a send into a full ring overwrites the oldest message. If a receiver falls behind the write position by more than capacity, it receives `ASX_E_LAGGED` (with the number of missed messages in `*out_value`) and its cursor advances to the oldest available entry. Applications must handle lag explicitly; `asx` reports it rather than hiding it. As in Rust, senders and receivers are counted (`asx_broadcast_sender_clone()`, `asx_broadcast_receiver_clone()`, which continues from the same cursor): the channel closes when the last sender drops, a send with no receiver left fails with `ASX_E_DISCONNECTED`, and a send reports how many receivers it reached. `asx_broadcast_reserve()` / `asx_broadcast_permit_send()` split a send into reserve and commit with a `SendPermit` obligation. Message indices are 64-bit.

Broadcast permits also hold a physical identity credit, independent of obligation admission. If a region's obligation quota refuses registration after a reserving poll, the genuine permit can still send or abort on a later poll, while a spent copy cannot publish again. Task-associated credits are dropped when that task completes. At most `ASX_MAX_OBLIGATIONS` broadcast permits may be outstanding across the runtime; exhaustion leaves the requested output unchanged, and sending or aborting releases a credit for reuse.

### Watch (Single-Value Observable)

Sender replaces a single value; receivers always see the latest. Unlike broadcast, there is no message history, only the current version. Each receiver tracks `last_seen_version` and `asx_watch_has_changed()` returns whether the value has been updated since last read. Ideal for configuration propagation and health-status monitoring.

The operations follow Rust's `watch` module one for one. `asx_watch_send_modify()` applies a callback to the current value and publishes it as one new version, even when the callback changed nothing. A read either marks the value seen (`asx_watch_recv()`, Rust's `borrow_and_update`) or does not (`asx_watch_borrow()`); `asx_watch_mark_seen()` acknowledges the latest version, so a send that arrived after an earlier borrow is skipped. `asx_watch_receiver_clone()` continues from the version its source had seen, where `asx_watch_subscribe()` starts at the current one. `asx_watch_poll_wait_for()` is `wait_for`: it tests the predicate on the current value first, with no cancellation check, and then waits for newer versions on a clone of the receiver, which `asx_watch_receiver_count()` counts while the wait is open. `asx_watch_receiver_is_closed()` is true once the sender is dropped, and `asx_watch_sender_is_closed()` once no receiver is left. Receivers are capped at `ASX_WATCH_MAX_RECEIVERS` (8), a resource limit Rust does not have.

### Session (Bidirectional with Obligation Tracking)

Two endpoints (initiator and responder) with independent queues in each direction (`i2r` and `r2i`). Each request the initiator sends increments an obligation counter, and each response it receives decrements it (`asx_session_obligations()`). The counter only tracks; backpressure comes from the per-direction queues, which refuse a send with `ASX_E_CHANNEL_FULL`. Lifecycle: `OPEN → HALF_CLOSED → CLOSED`.

## Actor Supervision

The actor subsystem has GenServers and managed supervisors, both ported from asupersync and checked against it (the `actor-*` and `supervision-*` fixtures).

GenServers are ported from Rust's `gen_server.rs`:
- A server is a task with an mpsc mailbox. It waits in the mailbox's receive, and every cast, call or stop wakes it. It serves eight messages per poll, then yields.
- `asx_actor_cast` and `asx_actor_call` take the caller's `asx_cx` and are polled like the Rust futures: a cast waits while the mailbox is full; a call reserves a mailbox slot and a reply permit (two SendPermit obligations held by the caller), then parks until the reply. Calls from a root-region task are refused, as in Rust. `asx_actor_try_cast` needs no task.
- `asx_actor_stop` lets the server serve what is queued and stop; `asx_actor_join` waits for its task.
- A cancelled server stops at its next loop check or receive. It seals its mailbox and drains it without handling the casts, drops the queued calls (their callers get no reply), then runs `terminate` with `ASX_E_CANCELLED`. A failing callback is the C form of a Rust panic: the server stops at once and its task completes PANICKED.
- The phases run under budgets, as Rust's `PhaseBudgetGuard` does: init under `on_start_budget`, met with the task's own and restored afterwards less what init consumed; the drain and `terminate` under `on_stop_budget` (default 100 polls, Rust's `Budget::MINIMAL`), met with the task's and never loosening it. A server a task spawns in its own region inherits the spawner's budget; a task the host spawns has the infinite one.
- `asx_actor_try_cast` follows the server's `cast_overflow_policy`. `REJECT` (the default) refuses a cast when the mailbox is full; `DROP_OLDEST` evicts the oldest queued cast and never a queued call, so no reply obligation is lost, and counts it (`asx_actor_evicted_count`; it traces `gen_server::cast_evicted_oldest` on the calling task). Both channel backends evict the same message.
- A server can hold a name: `asx_name_registry` is a caller-owned, bounded table with name leases, and `asx_actor_spawn_named`, `asx_named_actor_release_name` and `asx_named_actor_abort_lease` are Rust's `spawn_named_gen_server` and `NamedGenServerHandle`. Only Rust's default collision policy is ported (a taken name is refused); the Wait and Replace policies, waiter grants, name watchers and reserve/commit permits are not.
- `handle_info` receives two kinds of message. A user Info message (`asx_actor_send_info`, `asx_actor_try_info`) travels through the mailbox in arrival order with casts. System messages (DOWN, EXIT, TIMEOUT; `asx_actor_system_push`) go through a bounded lane outside the mailbox that the loop takes first, so a full mailbox never delays one; a stop serves what the lane holds before the mailbox, and a cancelled or failed server runs no handler for it. DOWN is produced by task monitors (`include/asx/monitor/monitor.h`: `asx_monitor_establish_server` registers one, `asx_monitor_task_finished` fires them by ascending reference as Rust's DownBatch does). The runtime calls it when a task completes. Under lab dispatch a monitor request (`asx_monitor_open_poll`, `asx_monitor_open_server_poll`) is a command of the region-command lane, applied by the next step as in Rust, and `asx_monitor_down_poll` waits for the DOWN. EXIT is produced by task links (`include/asx/link/link.h`): a trapping holder is sent an exit signal where a propagating one is cancelled with a LinkedExit reason, a link request goes through the same lane (`asx_link_open_poll`, `asx_link_open_server_poll`), and the runtime fires a task's monitors and then its links when it completes. The DSL specifies monitor steps (§3.10) and twin_run runs them; the C interpreter does not run them yet, and there is no link step (bd-9kll.3.13).

A managed supervisor (Rust's `ManagedSupervisor` in `supervision.rs`) is a controller task that runs each child as a series of generations: every generation is a task in a region of its own, below the supervisor's region. A supervisor of n children therefore holds up to n + 1 regions and n + 1 tasks at once, which counts against `ASX_MAX_REGIONS` (4 in resource class R1). `asx_supervisor_spawn` takes the children's specs (a start function that returns the generation's body, a restart mode, dependencies on other children) and a config; `asx_supervisor_join` waits for the controller's report, and `asx_supervisor_abort` cancels the controller, which then drains every generation.

| Strategy | When a child ends and may be restarted |
|---|---|
| **ONE_FOR_ONE** | Only that child is replaced |
| **ONE_FOR_ALL** | Every running child is cancelled, drained and replaced |
| **REST_FOR_ONE** | That child and the children started after it are replaced |

Each child has a restart mode, as Rust's `ManagedRestartMode` decides:
- **PERMANENT**: replaced after any end, success included.
- **TRANSIENT**: replaced after an error or a panic; not after success or a cancellation.
- **TEMPORARY**: never replaced, even when a ONE_FOR_ALL or REST_FOR_ONE restart drains it.

Restart intensity limits the restarts to `max_restarts` replacement batches in any `window_ns`, each after a backoff (none, fixed or exponential; the default, Rust's, starts at 100 ms and doubles up to 10 s). When the limit refuses a restart, the escalation policy decides: STOP leaves the child stopped, RESET_COUNTER forgets the history and retries, ESCALATE ends the supervisor with a RestartLimit error and cancels the region it was spawned in (FailFast). A panic in a child's body is caught inside its generation and reported as the child's panicked outcome.

The controller watches its generations' tasks (`asx_task_watch`) and sleeps until one ends, so a quiet tree costs no polls. Its restart decisions, drain order and `managed_supervisor_v1` user traces match Rust's under lab dispatch. Restart storm detection reports a restart intensity above a configured threshold and traces `restart_storm` once; Rust's e-process alert is not modelled, as it cannot alert before the intensity check does. A child may register a name in the supervisor's registry (`asx_child_spec.registration_name`): each generation takes it, under Fail, Replace or Wait, inside its own task before its start function and gives it up when drained; Wait is unit-tested only, as its grant polls cannot be named in a Rust capture. Dynamic supervisors with shared restart domains, per-child shutdown budgets and region cleanup outcomes are not ported, and Rust's legacy boot-only `CompiledSupervisor::spawn` path is excluded; the reason for each is in `include/asx/actor/supervisor.h`.

## Structured Concurrency and Capability Flow

The capability context (`asx_cx`) carries the authority a task needs to operate: region ID, task ID, capability bitmask, budget, clock source, and entropy state. Capabilities flow downward through explicit narrowing:

```c
#include <asx/asx.h>

/* A child context for a worker that may spawn and read the clock, and
 * nothing else the parent holds. */
asx_status worker_cx(const asx_cx *parent_cx, asx_cx *child_cx) {
    return asx_cx_narrow(parent_cx, child_cx, ASX_CAP_SPAWN | ASX_CAP_CLOCK_READ);
}

/* Or keep everything except the right to spawn. */
asx_status no_spawn_cx(const asx_cx *parent_cx, asx_cx *child_cx) {
    return asx_cx_attenuate(parent_cx, child_cx, (asx_cap_flags)~ASX_CAP_SPAWN);
}
```

Scopes bind a capability context to a region for spawning child tasks. The `ASX_CAP_SPAWN` capability is required to build a scope: `asx_scope_init()` refuses a context without it (`ASX_E_PERMISSION_DENIED`), and `asx_scope_spawn()` returns `ASX_E_INVALID_STATE` for a scope lacking it, so no task creates children through a scope unless its parent granted that capability. The plain `asx_task_spawn()` checks no capability. Observing cancellation is not a capability, as in Rust (`Cx::checkpoint` and `Cx::is_cancel_requested` need none): `asx_cx_checkpoint()` and `asx_cx_is_cancelled()` work on any Cx with a task, so narrowing a child's context cannot leave its channel and sync waits blind to a cancel. Six capability bits remain, and each has a checking site: `ASX_CAP_SPAWN`, `ASX_CAP_CLOCK_READ`, `ASX_CAP_ENTROPY` and `ASX_CAP_CHANNEL` (checked by the net layer) are Rust's SPAWN, TIME, RANDOM and IO; `ASX_CAP_BUDGET_READ` and `ASX_CAP_BUDGET_CONSUME` guard the C-only budget bound with `asx_cx_bind_budget()`. Rust has no REMOTE counterpart here. The timer, obligation, trace and cancel-request bits were removed: no API that takes a Cx creates timers, obligations, trace events or cancel requests, so nothing could check them, and Rust needs no capability for any of those. The raw kernel API (`asx_task_spawn`, `asx_timer_*`, `asx_obligation_reserve`, `asx_task_cancel`) takes no Cx and checks none.

`asx_scope_finish(scope, body, cancel_reason)` closes the scope's existing
region according to the body's outcome, then waits using the scope's budget.
An `OK` body lets children finish normally; `CANCELLED` uses the supplied
reason; `ERR` and `PANICKED` request `FAIL_FAST` for the root, with `PARENT`
reasons for descendants. `asx_region_close_with_outcome` exposes the request
and `asx_region_wait_closed` exposes the host-driven wait separately. Waiting
drives existing scheduler, finalizer and leak-audit paths without adding a
cancellation request. `asx_scope_drain` and `asx_region_drain` remain explicit
cancel-and-close operations.

Finish returns the closure operation's status and retains the first body
outcome in `scope->body_outcome`. Retries require the same severity, use the
scope's remaining budget and do not request cancellation again; a cancelled
retry may omit the original reason. Supply a reason only for a cancelled
body. That outcome selects the close path and is not joined into
`asx_region_get_close_outcome`, which aggregates completed child-task outcomes.
For child-region construction with a caller-owned typed result slot, use
`asx_scope_open_child`, `asx_scope_result_slot`, and `asx_child_scope_run`:
unsupported dimensions and capability requirements are validated before any
region slot is allocated, the body executes at most once across close retries,
non-OK bodies drop any partial value cleanly, and `asx_child_scope_body_outcome`
remains strictly separate from `asx_child_scope_cleanup_outcome` and
`asx_child_scope_finalization_report`. Async finalizers are registered on the
region with `asx_region_defer_async` (see Cleanup Stacks).

An `asx_cx` is a plain struct the caller owns; its budget, clock and entropy pointers borrow caller-owned storage, so creating or narrowing one allocates nothing. The design mirrors Rust's ownership-based authority model, adapted for C's manual lifetime management.

## Quiescence: When Is a Region Truly Done?

Quiescence is defined by four conditions on a CLOSED region:

| Condition | Check | Status from `asx_quiescence_check()` |
|---|---|---|
| **Q1** | All region-local tasks completed (`region.task_count == 0`) | `ASX_E_QUIESCENCE_TASKS_LIVE` |
| **Q2** | All child regions closed | none: `asx_quiescence_check()` does not test it, and finalization waits in DRAINING until children close (see `q2_children_closed`) |
| **Q3** | No reserved obligations remain (`obligations_reserved == 0`) | `ASX_E_OBLIGATIONS_UNRESOLVED` |
| **Q4** | Cleanup stack fully drained | `ASX_E_QUIESCENCE_NOT_REACHED` (also returned when the region is not CLOSED) |

`asx_quiescence_check_detailed()` reports a region quiescent when it is CLOSED and Q1-Q4 all hold, with one flag per condition (`q1_tasks_complete` ... `q4_cleanup_drained`), so you know exactly what's still alive.

This region-local `task_count` is not the same as `asx_runtime_task_count()`. The runtime-wide count APIs report arena-resident slot occupancy, so completed tasks and resolved obligations may still contribute there until the next runtime reset or reclaim path. Runtime-wide quiescence therefore uses a stricter live-work check rather than raw slot counts.

Poisoning (`asx_region_poison`) is a flag, not a lifecycle state: opening a child region, spawning, reserving an obligation and closing then return `ASX_E_REGION_POISONED`, existing tasks keep running, and the region is not finalized automatically when its tasks finish. Nothing is notified, and the quiescence checks do not read the flag.

## Virtual Time and Anomaly Injection

For deterministic testing of timing-sensitive code, `asx` provides a virtual time source with three anomaly types:

| Anomaly | Effect | Use Case |
|---|---|---|
| **Jitter** | Add/subtract nanosecond delta at trigger point | Test deadline sensitivity to clock noise |
| **Stall** | Freeze time for N queries (time stops advancing) | Test stall detection and watchdog recovery |
| **Jump** | Instantly advance by N nanoseconds | Test timeout handling and timer wheel edge cases |

Virtual time is installed via the clock hook system:

```c
#include <asx/asx.h>
#include <asx/runtime/rt.h>
#include <asx/runtime/virtual_time.h>

/* A runtime whose logical clock is `vtime`, starting at 0 with 1 µs ticks */
asx_status runtime_on_virtual_time(asx_runtime *rt, asx_vtime_state *vtime) {
    asx_runtime_config cfg;
    asx_runtime_hooks hooks;
    asx_status st;

    asx_vtime_init(vtime, 0, 1000);
    st = asx_runtime_config_init(&cfg);
    if (st != ASX_OK) return st;
    st = asx_runtime_hooks_init(&hooks);
    if (st != ASX_OK) return st;
    hooks.clock.logical_now_ns_fn = asx_vtime_now_ns;
    hooks.clock.ctx = vtime;
    return asx_runtime_init(rt, &cfg, &hooks);
}
```

On a runtime that is already up, `asx_vtime_install(&vt)` makes `vt` its
clock (wall and logical, through `asx_runtime_set_hooks`, so the hook
contract is still validated) and `asx_vtime_uninstall(&vt)` restores the
clock it replaced. A vtime advances on every read; the lab runtime instead
uses a frozen clock (below).

Combined with fault injection (`ASX_FAULT_CLOCK_SKEW`, `ASX_FAULT_CLOCK_REVERSE`, `ASX_FAULT_ENTROPY_CONST`, `ASX_FAULT_ALLOC_FAIL`), this lets you reproduce production timing anomalies in a deterministic test environment. Every injected fault has a trigger-after count and a duration, so you can say "after the 50th clock read, add 100ms of skew for the next 10 reads."

## Hot Config Reload

`asx_runtime_reload_config()` accepts changes to some `asx_runtime_config` fields without a restart:

**Reloadable at runtime** (no restart needed):
- `leak_response`, `leak_escalation` — panic, log, silent, or recover on detected leaks
- `wait_policy` — busy-spin, yield, or sleep (resource-plane only)
- `finalizer_poll_budget` — poll quota of an async finalizer's task
- `finalizer_time_budget_ns` — its deadline, after its spawn
- `finalizer_escalation` — soft, bounded-log, or bounded-panic

Today the leak fields and the `finalizer_*` fields (read when a finalizer is spawned, so a reload applies to finalizers spawned afterwards) change behavior; `wait_policy` is validated and stored, but nothing reads it yet.

**Rejected** (require restart):
- `max_cancel_chain_depth`, `max_cancel_chain_memory` — existing in-flight chains may exceed new limits
- `io_backend`, `cleanup_hard_bound`, `storage`, `storage_size`, and the struct `size`

Validation compares each field with the active config and rejects a change to a non-reloadable one, naming it; the old config then remains in effect. The copy itself takes no lock: call it from the scheduler thread (between scheduler calls or inside a task). Tasks run only on that thread and blocking-pool workers never read the config, so no task sees a half-applied config.

## Telemetry Tiers

Events emitted through `asx_telemetry_emit()` are filtered at three levels, set with `asx_telemetry_set_tier()` and effective immediately:

| Tier | Events Retained | Digest Computed | Overhead |
|---|---|---|---|
| **FORENSIC** | All events in ring buffer | Yes | Full |
| **OPS_LIGHT** | Lifecycle + terminal events only | Yes | Moderate |
| **ULTRA_MIN** | None (digest only) | Yes | Minimal |

The telemetry digest (FNV-1a mixing, `asx_telemetry_digest()`) is updated regardless of tier, so an `ULTRA_MIN` run's digest is comparable with a `FORENSIC` run's. The tiers apply only to `asx_telemetry_emit()`: the runtime's own events go through the trace (`asx_trace_emit(rt, ...)`) and are recorded whatever the tier.

## Regression Localization

When a trace digest changes between versions, `asx_regression_localize()` points at the subsystem that diverged. It partitions the trace ring's retained events by subsystem (scheduler, lifecycle, obligation, channel, timer; other kinds count as unknown), counts events and sums auxiliary data per partition, then compares a baseline snapshot with the current one. A snapshot also records the exact number of events emitted and the rolling trace digest, which cover the whole trace; the per-subsystem figures cover only the ring's most recent `ASX_TRACE_CAPACITY` events (`window_events`), so a divergence that happened before the window shows as a digest change with no blame split. The result is an `asx_regression_report`: whether it regressed, the first divergent trace event, and up to `ASX_MAX_SUSPECTS` suspects, each with an event delta, an aux delta and a 0-100 blame score. For example, a report might read:

```
regressed: 1
suspects[0]: scheduler  (event_delta +2, blame_score 50)
suspects[1]: channel    (event_delta +2, blame_score 50)
```

This narrows a digest mismatch from "something changed somewhere" to "the scheduler emitted 2 extra events," giving you a concrete starting point for investigation.

## Hindsight Logging

The hindsight ring buffer (256 entries) records the runtime's nondeterministic inputs: clock reads, entropy draws, and reactor wait/poll results (ready or timed out). Each entry carries the trace sequence number at which it occurred and the observed value. (Event kinds for timers, signals and tie-breaks exist in the enum but nothing logs them yet.)

When a replay diverges from the expected path, the hindsight log shows where nondeterminism entered. `asx_hindsight_check_divergence()` compares the log's digest with an expected one; flush the log (`asx_hindsight_flush_json()`) and compare it with the baseline run's to read something like "at trace sequence 847 the entropy draw returned 0x1f3a, where the baseline shows 0x7c2b."

The ring is flushed on two failures. A ghost FAIL in `make conformance-ghost` prints it as a `hindsight:` line after the FAIL line. A diverged `asx_journal_replay` (`DIVERGED` or `EXHAUSTED`) carries it in `asx_replay_report.hindsight` as JSON, read when the program returns and before the runtime's shutdown clears it: a divergence found after that (a recorded request the program never made) has none, and neither does a replay whose ring is empty.

The log has its own digest (FNV-1a mixing from the asx digest seed) for that comparison. Like the trace digest it is rolling: each entry is folded in when it is logged, so the digest covers every entry since the last reset, including those the 256-entry ring has already overwritten.

## Native Boundary Journal

The hindsight ring is a diagnostic: 256 entries, one `u64` each, not persisted. For a live run's boundaries, `asx_journal` (`include/asx/runtime/journal.h`) records the *results* a later replay would need, as a versioned, hash-chained byte stream that goes to a sink you provide (a file, a RAM ring, flash). It records: clock reads, entropy draws, reactor wait and poll results (with their events), TCP and UDP accept/connect/read/write/receive/send results (the bytes read, or their length and hash in SHAPE mode), name resolution, child spawn and exit statuses, signal arrivals, filesystem results (the `FS` record: each call the native file adapter makes to the OS, with its path or handle, inputs and status, and the bytes a read returned), and blocking-pool completions.

Clock, entropy and reactor results are recorded by wrapping the hook table before the runtime is initialized with it (`asx_journal_wrap_hooks`), so every consumer is covered, including ones that read the table directly; the native network, filesystem, process, signal and blocking adapters call one-branch taps. Recording never fails or blocks the application: a sink error or a record that cannot fit is counted and sticks in `asx_journal_status()`, and the stream is then incomplete. `asx_journal_reader_*` walks a stream and verifies its chain, its sequence and its END totals; a truncated or edited stream is reported, not trusted.

A stream is replayed through `include/asx/runtime/journal_replay.h`. `asx_replay_open` refuses a stream before it serves anything, and says where: a `rust_rev_hash` or `build_hash` that is not the caller's is `ASX_REPLAY_E_BUILD_MISMATCH`; a truncated stream, a missing END, or a recorder that dropped records or failed is `ASX_REPLAY_E_INCOMPLETE` with the first missing seq; a broken chain, sequence or END total is `ASX_REPLAY_E_CORRUPT` with the seq of the chain that caught it and the first record of that chain's window, so an edited record is named to within `chain_every` records (1 names it exactly); a record of a kind the replay cannot serve is `ASX_REPLAY_E_UNSUPPORTED` with its seq. `asx_replay_hooks` overlays a hook table with a clock, entropy source and reactor wait/poll that answer from the stream in order; once `asx_replay_activate` has been called the POSIX adapters do the same for signal drains, name resolution, TCP and UDP (`asx_replay_serve_net_*`, `asx_replay_serve_udp_*`), child processes (`asx_replay_serve_process_*`), the filesystem (`asx_replay_serve_fs`: a replayed file or directory handle is a table entry holding no descriptor, a request naming another path, handle, flags, offset or length is a divergence, and no file is opened, created or removed) and blocking jobs. A replay opens no socket and starts no process: a replayed socket or child is a table entry on a virtual descriptor that answers to the name the recording gave it (a handle's generation is process history, so it need not be equal), a result that was `PENDING` parks the task on that descriptor and the recorded reactor poll wakes it, and a blocking job is run again, on the runtime thread, where its completion was recorded, with its name resolution served from the records the pool thread noted. A request whose kind or shape differs from the next record (a different wait timeout, a poll with less room, another host, a socket handle or buffer length, a spawn's command) stops the replay with `ASX_REPLAY_E_DIVERGED`, that record's seq, the kind it held and the kind asked for; a request after the last record is `ASX_REPLAY_E_EXHAUSTED` at the END's seq; `asx_replay_finish` reports the first record the program never asked for. Later requests fail the same way and the report keeps the first.

`asx_journal_replay()` does the whole sequence for a program you supply: it opens the stream (identity, integrity, replayability), starts a runtime over the replay's hooks, activates the adapters, runs your function, shuts the runtime down and finishes, returning the first error and its report. The `asx replay <journal>` command validates a journal file without running a program: it prints the header, the record counts by kind and a verdict, `ACCEPTED` (exit 0) or `REFUSED <error> at seq N` (exit 1; exit 2 for a file it cannot read), and `--rust-rev=<text>` / `--build=<text>` hold the header's hashes to the build's (`--format=json` for a machine form). `asx doctor --journal=<path>` records a diagnostic run's boundary results to such a file.

A run that is killed leaves a stream with no END. With `persist = ASX_JOURNAL_PERSIST_CHAIN` every `commit_every_chains`th chain is a commit point: the journal hands the staged bytes, chain included, to the sink and then calls `commit_fn` with the length of the verified prefix, so a crash loses at most `chain_every * commit_every_chains` data records (the default, `ASX_JOURNAL_PERSIST_BUFFER`, hands bytes over only when the buffer fills, on flush and at finish). What `commit_fn` does is the profile's persistence policy (`asx_journal_profile_store()` names it): on POSIX the sink is a file and the commit is `fsync(2)` (`asx_posix_journal_file_*`; the file is created exclusively and never overwritten), on EMBEDDED_ROUTER a RAM ring in front of flash (`asx_journal_flash`) that writes only whole committed prefixes, only when `min_flush` bytes wait, and never more than its `wear_budget` (once the budget is spent the stream stays in RAM until the ring is full, then the journal marks itself incomplete and flash keeps the prefix it had), on AUTOMOTIVE a RAM ring in front of a log (`asx_journal_wdog`) that writes only at watchdog checkpoints (`asx_journal_wdog_checkpoint()` services the watchdog, then flushes): at most once per watchdog period and never more than `max_tick_bytes` of the committed prefix, so persistence costs the supervised loop a bounded write per period (the final commit at shutdown drains the rest in writes of the same bound; a producer that outruns the bound fills the ring and the journal marks itself incomplete), and on every other profile the caller's own sink and `commit_fn` (a hand-off to a flusher on HFT). A SIGKILL loses only what was not yet given to the sink (the page cache keeps the rest); the fsync or the flash write is what a kernel crash or power loss needs. Each chain also carries the run's trace position and rolling digest as of the window's last record, covered by the chain's hash. `asx_replay_open_prefix()` and `asx_journal_replay_prefix()` replay a cut stream: they serve the committed prefix (every record through the last chain that verifies), check each window's trace checkpoint as the run reaches it (`ASX_REPLAY_E_DIVERGED`, "trace checkpoint", at that window's last record, if the run's trace differs), and end at the cut with `ASX_REPLAY_E_CUT` and the seq of the first record that was not committed; `asx replay` prints the prefix of a stream it refuses. A failed replay also ends the scheduler run it is driving at its next round, so a program that retries a refused call does not spin. `tests/e2e/native_crash_continuity.sh` (`make test-e2e-native-crash-continuity`) kills a recorded HTTP server with SIGKILL at 50 seeded random offsets of its stream, torn records included, replays each survivor as a recovery replay, and holds the last trace checkpoint the replay verified to the one the recorder logged as it committed that chain; what it cannot inflict is a kernel crash or power loss, which is what the fsync is for.

What is not done: running an arbitrary program from the command line (the command validates, and a program is replayed through `asx_journal_replay()` from code that links it); a blocking job that calls the filesystem (its records would carry no trace position; only calls on the runtime thread are recorded); a program that learns a blocking job finished by polling its state with no boundary call in between (completions are delivered at boundary requests), and a job that calls the hook-wrapped clock or entropy, are not replayable; a stream recorded without a blocking submit hook (jobs run inline) is not either. The 10% throughput budget on the HTTP keep-alive bench is measured by `make bench-journal-overhead` (`tests/bench/bench_journal_http.c`: the same keep-alive workload with the journal off, recording to a sink that does no I/O, and persisting to a file with fsync, interleaved, printing each mode's requests per second, its ratio to the journal-off throughput, the loss that implies and the records and bytes per request, then one line naming the journal-off and journal-on throughputs and their ratio); no figure from a worker run is claimed here yet. The unit tests check batching (sink calls per record) and bounded per-record work, not wall-clock overhead. The replay tests (`tests/unit/runtime/test_journal_replay.c`) drive the hook table and the adapters' serving directly, and on a live POSIX build record a small program (clock, entropy, a pipe's readiness, a sleeping task; a TCP round trip between two tasks; UDP over loopback; a child's output, exit and stdin/stdout; a blocking job that resolves a name) and replay it into a fresh runtime comparing its results and its trace digest, and asserting that the adapters' real-call counters do not move while the replay runs.

## Per-Profile Overload Policies

The overload catalog (`src/runtime/overload_catalog.c`) records an overload policy per profile:

| Profile | Strategy | Threshold | Safety Constraints |
|---|---|---|---|
| CORE, POSIX, WIN32, PARALLEL | Reject | 90% capacity | No silent drops, no nondeterminism |
| FREESTANDING | Reject | 80% | No silent drops, no nondeterminism, no unbounded queues |
| EMBEDDED_ROUTER | Reject | 75% | No silent drops, no nondeterminism, no unbounded queues, no latency spikes |
| HFT | Shed oldest | 85% | No nondeterminism, no latency spikes, no unbounded queues |
| AUTOMOTIVE | Backpressure | 90% | No silent drops, no nondeterminism, no deadline misses |
| BROWSER | Reject | 80% | No silent drops, no nondeterminism, no unbounded queues |

The constraints are a bitmask of forbidden behaviors (`ASX_FORBID_SILENT_DROP`, `ASX_FORBID_NONDETERMINISTIC`, `ASX_FORBID_UNBOUNDED_QUEUE`, `ASX_FORBID_LATENCY_SPIKE`, `ASX_FORBID_DEADLINE_MISS`). Only one path reads the mask: `asx_channel_create_unbounded` refuses with `ASX_E_PERMISSION_DENIED` where `ASX_FORBID_UNBOUNDED_QUEUE` is set (DEC-008). The strategies and thresholds are applied through the vertical adapters (below); spawn and the scheduler do not consult the catalog, and no code checks a configuration against the other bits.

## ABI Stability Contract

`asx` uses a three-part versioning scheme for binary compatibility:

- **MAJOR**: Incremented on ABI-breaking changes (enum reorder, handle layout change, hook signature change). Requires recompilation.
- **MINOR**: Backward-compatible additions (new error codes, new profiles, new functions). No recompilation needed.
- **PATCH**: Bug fixes with no API or ABI change.

Five surfaces are ABI-critical (changes require a MAJOR bump):
1. Handle layout: the 64-bit `[type_tag:16][state_mask:16][gen:16][slot:16]` format, with the mask field split into state bits 0-5, runtime tag bits 6-9 and reserved zero bits 10-15 (`ASX_ABI_HANDLE_STATE_BITS`, `ASX_ABI_HANDLE_RT_TAG_SHIFT`, `ASX_ABI_HANDLE_RT_TAG_BITS`; the consumer shim checks them against `asx_ids.h`). The tag took bits no handle used, so tag 0 is the old encoding and the unreleased major 3 needs no second bump.
2. Enumeration values: numeric assignments for all lifecycle state enums are frozen.
3. Status code families: error code numbers are permanent. New codes are appended.
4. `asx_runtime_hooks` struct: field order and function signatures are frozen.
5. Binary wire formats: trace and codec formats are versioned independently.

Config structs carry a size field (`cfg.size = sizeof(cfg)`; the `*_init()` functions set it). Today a size that does not match the library's struct is rejected with `ASX_E_INVALID_ARGUMENT`; older layouts are not read yet, so a caller built against different headers fails cleanly instead of being adapted.

## Plan DAG: Declarative Concurrency Patterns

The plan module describes structured concurrency as a directed acyclic graph. It builds, validates, hashes and rewrites the graph; nothing in `asx` executes a plan yet:

```c
#include <asx/plan/plan.h>

asx_status startup_plan(asx_plan_dag *dag) {
    asx_plan_id children[3];
    asx_plan_id join;

    asx_plan_dag_init(dag);
    children[0] = asx_plan_dag_leaf(dag, "fetch-config");
    children[1] = asx_plan_dag_leaf(dag, "fetch-secrets");
    children[2] = asx_plan_dag_leaf(dag, "health-check");

    /* All three must complete... */
    join = asx_plan_dag_join(dag, children, 3);

    /* ...but give up after 5 seconds (the duration is in microseconds). */
    asx_plan_dag_set_root(dag, asx_plan_dag_timeout(dag, join, 5000000u));
    return asx_plan_dag_validate(dag); /* missing children, empty groups, cycles */
}
```

DAG node types: **leaf** (unit of work), **join** (all children), **race** (first child), **timeout** (child with deadline). `asx_plan_dag_validate()` rejects any child ID not lower than its parent's, so a validated DAG has no cycle (the node constructors themselves do not check). `asx_plan_hash_compute()` gives a structural hash, and `asx_plan_rewrite()` flattens nested joins/races and collapses nested timeouts, recording each step and the before/after hashes in a rewrite certificate.

## Cleanup Stacks: Deterministic RAII in C

C has no destructors, so `asx` provides deterministic cleanup stacks, the closest analog to Rust's `Drop` or C++ RAII available in plain C99. Each region owns a fixed-size cleanup stack (32 entries). Handlers are pushed in registration order and executed in strict LIFO (reverse) order during region drain:

```c
#include <asx/asx.h>

void release_file(void *file);
void release_lock(void *lock);

asx_status hold_both(asx_region_id region, void *file, void *lock) {
    asx_status st = asx_region_defer_sync(region, release_file, file);
    if (st != ASX_OK) return st; /* the caller still owns file and lock */
    /* From here the region owns file: it releases it when it finalizes, and
     * an entry cannot be taken back (Rust's Scope::defer_sync has no such
     * operation). If this registration fails, the caller still owns lock. */
    return asx_region_defer_sync(region, release_lock, lock);
    /* Region finalization calls release_lock(lock), then release_file(file). */
}
```

`asx_region_defer_sync` is the one way to register a handler on a region (and `asx_region_defer_async` the one for an async finalizer). Only code that holds the region can register: the host, or a task of that region, as in Rust where `Scope::defer_sync` needs the region's own `Scope` and the runtime state. A task of another region gets `ASX_E_PERMISSION_DENIED` and the stack is left as it was. A standalone `asx_cleanup_stack` (below the region API) still hands out generation-counted handles: each entry carries a generation counter so stale cleanup handles cannot accidentally fire against a recycled slot, and `asx_cleanup_pop` takes an entry back. A region's registration requires an Open region and is bounded by `ASX_CLEANUP_STACK_CAPACITY`; exhaustion leaves the stack unchanged. When the region reaches Finalizing, its callbacks run, each as a task of the region, before its leak-policy audit, so a finalizer can resolve a reservation before closure. A callback is a task poll: a drain or a wait from it is refused with `ASX_E_INVALID_STATE`, as from any task. Traversal uses call-local handles and validates them again, so a callback may cancel an unrelated region without corrupting the outer walk. A standalone `asx_cleanup_stack` also supports deterministic reuse; callback-time pushes are rejected and recursive stack drains are no-ops. Quiescence condition Q4 checks that no cleanup entries remain.

Ordinary `asx_task_spawn` and `asx_task_spawn_captured` accept only Open regions. A finalizer can use `asx_task_spawn_cleanup` or `asx_task_spawn_cleanup_captured` to start required cleanup in Finalizing. Those tasks bypass the region's live-task quota in Finalizing, remain bounded by the task/capture arenas, and delay closure until they complete. Resuming region drain runs them without issuing another drain cancellation. Work spawned from a task already executing cancellation cleanup keeps the inherited deadline, cost quota and priority, with an unbounded inherited poll quota.

`asx_region_defer_sync(region, fn, user_data)` registers a handler on a region's own stack, as Rust's `Scope::defer_sync` does. It is accepted while the region is OPEN and refused (`ASX_E_REGION_CLOSED`) once it is closing. The region's handlers run once, LIFO, when it finalizes, after its tasks and child regions are done and before its leak audit and close: each is called in one poll of its own cleanup task, masked, one at a time, as Rust's drain promotes a sync finalizer (`async move { f() }`). A handler may spawn cleanup work into the region; the close then waits for it. For a stack you own, `asx_cleanup_drain()` gives the same deterministic order, and `asx_cleanup_take()` hands each entry back to be run as a task.

`asx_region_defer_async(region, poll_fn, user_data)` registers an async finalizer, as Rust's `Scope::defer_async` does: `poll_fn` is a task poll function, and it shares the stack and the LIFO order with the sync handlers. When the region is FINALIZING the runtime spawns each entry, sync or async, as the region's cleanup task, **one finalizer at a time**: the next is spawned only after the previous task completed. A finalizer's task holds a task slot, and a completed one's slot is reclaimed when the arena is full, so a region's whole stack (`ASX_CLEANUP_STACK_CAPACITY` = 32 entries) runs in the tightest resource class (R1: 16 task slots). If every task slot is occupied by live tasks, the entry stays at the top of the LIFO stack and finalization reports an explicit `ASX_E_RESOURCE_EXHAUSTED` / `ASX_FINALIZE_SLOT_DENIED` disposition via `asx_region_get_finalization_report()` until a slot is freed and close is retried. The task is masked from its first poll to its end, so the region's cancellation never interrupts it, and its outcome is whatever its poll returned. The lab spawns it in the step that finds the region FINALIZING, after that step's timers and before its pick (Rust's `schedule_async_finalizers`); the sweep scheduler and `asx_parallel_run()` both spawn and execute it once no task is left to run, with `asx_parallel_get_shutdown_report()` exposing any remaining deferred finalizers, unresolved obligations, or terminal disposition after `asx_parallel_run()` returns. Its advisory budget is `finalizer_poll_budget` polls at priority 128 with a deadline `finalizer_time_budget_ns` after the spawn, the defaults being Rust's constants (100, 5 s): `ASX_FINALIZER_BOUNDED_LOG` (the default) notes its first excess poll in the log and `ASX_FINALIZER_SOFT` stays silent, while `ASX_FINALIZER_BOUNDED_PANIC` is a C-only hard-limit opt-in that retires the finalizer PANICKED at that poll. When a region carries a shutdown ceiling (from `asx_region_cancel_with_budget()` or a supervisor child's `shutdown_budget`), `BudgetedFinalizer` semantics enforce that ceiling (deadline before poll quota, checked before and after each poll) and record `ASX_FINALIZE_CEILING_EXHAUSTED` with `ASX_OUTCOME_ERR` in the region's close outcome. A poisoned region cannot spawn cleanup tasks: draining or re-entering close while finalizers or unresolved obligations remain returns `ASX_E_REGION_POISONED` with `ASX_FINALIZE_POISONED` instead of stalling or claiming successful closure.

## Outcome Severity Lattice

The outcome join operation is the algebraic heart of result aggregation. When multiple branches complete (as in a join combinator or a task group), their outcomes are merged using a **max-severity join**:

```
Ok(0) < Err(1) < Cancelled(2) < Panicked(3)
```

The join rule: `join(a, b) = max_severity(a, b)`, with left-bias on equal severity. This means:
- `join(Ok, Ok) = Ok` — everything succeeded.
- `join(Ok, Err) = Err` — the error propagates.
- `join(Err, Cancelled) = Cancelled` — cancellation is more severe.
- `join(anything, Panicked) = Panicked` — panic always wins.

This is a bounded semilattice with `Ok` as the bottom element and `Panicked` as the top. It composes associatively: `join(join(a, b), c) = join(a, join(b, c))`, so you can fold over any number of branch outcomes in any grouping order and get the same result.

An outcome also carries what its variant carries in Rust. `Cancelled` holds the cancel reason (`asx_outcome.cancel_reason`) and `Panicked` the panic message (`asx_outcome.panic_message`, borrowed: the string `asx_task_panic` was given). A task's outcome (`asx_task_get_outcome`, `asx_task_join`), the outcomes of a task group's members and a region's close outcome carry them; a cancelled region that closes with no task outcome reports `Cancelled` with the region's own reason, as Rust's `complete_close` does. The join keeps the winner's payload whole. For two `Cancelled` outcomes it keeps the left reason unless the right one's kind is strictly more severe, which replaces it (Rust's `Outcome::join` strengthens only then: a tie in kind severity stays left, whatever the timestamps say). `asx_outcome_make` builds a payload-free outcome for the lattice alone; `asx_outcome_cancelled` and `asx_outcome_panicked` build one with its payload.

## Affinity Domains: Send/Sync for C

In Rust, `Send` and `Sync` prevent data races at compile time. `asx` offers opt-in runtime affinity checks instead (compile-time gated behind `ASX_DEBUG_AFFINITY` for zero overhead in release):

An affinity table (256 entries) maps entity IDs to domain bindings. Three special domains: `ANY` (unrestricted), `NONE` (sentinel), and numeric domain IDs (representing threads or execution contexts). Operations:

- **Bind**: Associate an entity with a domain. Fails if already bound elsewhere.
- **Check**: Verify the current execution context matches the entity's domain. Raises `ASX_E_AFFINITY_VIOLATION` on mismatch.
- **Transfer**: Move an entity from one domain to another. Requires the caller to be in the entity's current domain (`ASX_E_AFFINITY_VIOLATION` otherwise).

The runtime does not bind or check its own entities yet, and the current domain is one process-wide value rather than per-thread, so these checks catch misuse only in code that calls `asx_affinity_set_domain()`, `asx_affinity_bind()` and `asx_affinity_check()` itself. Tasks all run on the scheduler thread; only blocking-pool jobs run elsewhere.

## State Transition Tables: O(1) Lifecycle Validation

Every lifecycle transition in `asx` is validated against precomputed boolean tables:

```c
#include <asx/asx.h>

/* ASX_OK, or ASX_E_INVALID_TRANSITION for a move the table forbids. */
asx_status finish_task(asx_task_state from) {
    return asx_task_transition_check(from, ASX_TASK_COMPLETED);
}
```

A transition check is a single array lookup, `allowed[from][to]`, in the tables of `src/core/transition_tables.c`. No switch statements, no iteration, no hash maps. Explicit region close/drain and obligation commit/abort use this check in every build and are refused on failure. Cancellation can also move an Open region to Closing after checking its current state, and leak policy resolves only Reserved obligations. Task lifecycle transitions after allocation also use one checked operation, which refuses a move the table forbids, or a state word outside the enum, and leaves the state as it was. Fresh allocation and raw reset initialize the slot directly to Created. The scheduler, cancellation or admission path that tried a refused transition stops and reports the error (`asx_scheduler_run` returns it). The ghost protocol monitor (`ASX_DEBUG_GHOST`) also records the violation.

Helper functions classify states: `asx_task_is_terminal()`, `asx_region_is_closing()`, `asx_region_can_spawn()`. The transition tables are the authoritative specification of lifecycle legality. If the table says a transition is forbidden, no code path may perform it.

## Waker System: Bridging I/O to Scheduling

Wakers carry readiness from outside the scheduler: the I/O driver, the blocking pool and `src/net` signal a waker for the waiting task, which marks it ready for the next scheduler poll. Channels, sync primitives and timers wake parked tasks directly (`asx_task_wake`, task timers) instead.

The waker arena holds 64 slots, each binding a task ID to a signaled/alive state with generation stamping. Key properties:

- **Wakers are cloneable**: Multiple I/O sources can hold references to the same waker slot.
- **Wakers are generation-safe**: Stale wakers (from a previous task that used the same slot) fail with `ASX_E_NOT_FOUND` rather than waking the wrong task.
- **Drain collects signaled tasks**: `asx_waker_drain_signaled()` collects up to `max_tasks` signaled task IDs (oldest signal first) under one lock hold and clears their flags, ready for the scheduler to poll them.

Wakers are also the **cross-thread** path. Blocking-pool workers (`asx_spawn_blocking`, which native DNS lookups use; they are threads only in live builds) signal a completion waker from their own thread. The waker arena is lock-protected, and the scheduler publishes "about to block" under the same lock: a wake that lands after its last drain calls the reactor's `notify_fn` (a self-pipe in the POSIX epoll/poll set), so a scheduler blocked in the reactor wakes within milliseconds and no wake is lost.

## Synchronization Primitives

All sync primitives are cooperative (no OS-level blocking), async-friendly (begin/poll/cancel; Once uses `get_or_init` called again while pending, plus `wait_cancel`), and cancel-safe (cancellation removes the waiter without corrupting shared state). They are meant for tasks on the scheduler thread, not for cross-thread use.

Waiters of every primitive and channel are nodes in one runtime-wide pool (`ASX_WAIT_NODE_CAPACITY`, four per task slot by default), so no primitive has a waiter limit of its own; as in Rust, whose waiter queues are unbounded, every task of the runtime can wait on one mutex and is served in arrival order. Only an exhausted pool is reported (`ASX_E_RESOURCE_EXHAUSTED` from a `*_begin`; a channel waiter yields and is re-polled instead), after the nodes of dead tasks have been reclaimed.

**Mutex**: Cooperative mutual exclusion implemented as a semaphore with count 1. `try_lock()` returns immediately; `lock_begin()`/`poll_lock()` yield until available. `lock_until_begin()` is Rust's `Mutex::lock_until`: past its deadline the poll gives up with `ASX_E_TIMED_OUT` (checked before the lock, so even a free mutex times out then), passing on a lock already handed to it, and a waiting task is woken at the deadline. No priority inheritance: a waiting task does not raise the lock holder's priority. Releasing the guard with `asx_mutex_unlock_poisoned()`, the analog of Rust's guard dropped during a panic, poisons the mutex: every later lock fails with `ASX_E_INVALID_STATE`, as Rust's `LockError::Poisoned`.

**Semaphore**: Counting permit system with configurable initial count, following Rust's `Semaphore`. An acquire takes one permit, or `n` at once with `asx_semaphore_acquire_many_begin` / `asx_semaphore_try_acquire_many` (all or nothing; the permit returns all `n` on release). Waiters queue in arrival order (a waiter joins the line at its first poll that has to wait), and only the front of the line takes permits: a release wakes the front waiter if it can now run, and that waiter, taking its permit, wakes the next. `try_acquire()` is non-blocking and fails while anyone is queued. `asx_semaphore_add_permits` grows the pool (saturating) and wakes the front waiter if it can now run; `asx_semaphore_forget` drops a permit without returning its permits, aborting its obligation. A permit value is released once (C cannot consume a permit the way Rust's drop does), and a second release or forget is refused with `ASX_E_INVALID_STATE`: the runtime recognizes a mutex guard whose hold of the lock ended (so a stale guard cannot unlock a later holder's lock), a permit whose obligation its release committed or its forget aborted, and any release that would return permits nobody holds. Integrates with the obligation system for permit tracking. (The mutex instead hands the lock straight to the front waiter on unlock, as Rust's `Mutex` does.)

**RwLock**: Many readers or one writer, following Rust's `RwLock` and its bounded writer-preference policy. A read or write takes the lock at its first poll if it can (a read when no writer holds or waits for it, a write when nobody holds it and no writer is queued); otherwise it joins the line and waits for a grant. A writer's release serves the oldest queued writer unless readers queued before it, who go first; the last reader's release serves the oldest queued writer; after 16 writer hand-offs in a row while a reader waits, the oldest queued reader gets a turn. Grants go to the front of the line even when its task has a cancel request pending; that waiter gives the lock back at its next poll. `try_read` / `try_write` fail while a writer waits. A write guard released with `asx_rwlock_write_unlock_poisoned()` (Rust's write guard dropped during a panic) poisons the lock: it wakes every queued waiter, and every later read or write fails with `ASX_E_INVALID_STATE`; read guards never poison. `asx_rwlock_downgrade()` turns a write guard into a read guard with no window in between, as Rust's `downgrade`: the readers queued before the first queued writer are admitted with it.

**Barrier**: N-way rendezvous with leader election, following Rust's `Barrier`. A waiter arrives at its first `poll_wait` (not at `wait_begin`), after the Cx checkpoint that every poll starts with, so an already-cancelled task never arrives. All N must arrive before any proceed; the arrival that completes N trips the barrier and is elected leader (`is_leader = 1`), and the next arrival starts a new round. Cancel-safe: a cancelled waiter withdraws its arrival without tripping the barrier, unless its round already tripped, in which case release wins and the wait succeeds.

**Once**: Compute-once cell storing a 64-bit value. `get_or_init(init_fn)` caches the first successful result and later calls return it; a failed or cancelled initialization leaves the cell empty and the next caller retries. Deterministic initialization order (first caller wins).

**Notify**: Async event signaling supporting `notify_one()` (FIFO single-waiter wake) and `notify_all()` (broadcast). Close wakes all waiters with `ASX_E_DISCONNECTED`.

## Evidence Collection and Verdict Derivation

The evidence system provides structured diagnostic output for lab, oracle, and doctor tools. Evidence entries carry:

- **Source**: Emitter name (e.g., `"oracle:leak"`, `"doctor:utilization"`)
- **Level**: `INFO`, `PASS`, `WARN`, or `FAIL`
- **Message**: Human-readable description
- **Entity ID**: Related entity (task, region, etc.)
- **Sequence**: Monotonic within each sink

An evidence sink accumulates entries and derives a verdict using simple max-severity logic:
- Any `FAIL` entry → verdict is **FAIL**
- No fails but any `WARN` → verdict is **WARN**
- Otherwise → **PASS**

Evidence can be rendered as NDJSON for machine consumption or human-readable text. The `asx_inspect_to_evidence()` pipeline captures a full runtime inspection and automatically records one evidence entry per subsystem with appropriate severity based on utilization thresholds.

## Runtime Health: Continuous Health Checks

The health module (`include/asx/observability/health.h`) provides threshold-based health evaluation. It runs when the caller invokes `asx_health_evaluate()` (the scheduler does not call it). It is a C-only evaluator, not asupersync's `monitor` module (task monitors and DOWN notifications):

| Metric | Default Threshold | Level If Exceeded |
|---|---|---|
| Region utilization | 75% | WARN |
| Task utilization | 75% | WARN |
| Obligation utilization | 75% | WARN |
| I/O registration utilization | 75% | WARN |
| Blocking pool utilization | 75% | WARN |
| Ghost violations | 0 | FAIL |
| Deadline miss rate | 1% | WARN |
| Watchdog violations | 0 | FAIL |

The evaluator queries the runtime inspection report, computes utilization percentages, and sets a triggered bitmask for each threshold exceeded. Results are recorded as evidence entries, feeding into the verdict system for automated health reporting.

## Doctor: Runtime Health Diagnosis

`asx_doctor_run()` checks a runtime you pass it, and `asx_doctor_probe()` then exercises the platform behind it. The `asx doctor` command of the in-tree CLI (`make cli`) runs both on the default runtime of its build (`asx_runtime_init_default`, which on a live POSIX build means the real clock, entropy, reactor and worker threads):

1. Is the runtime initialized?
2. Region/task/obligation/IO/blocking utilization: OK up to 75%, WARN above 75%, FAIL at capacity. The I/O and blocking checks report SKIP when the profile has no such surface.
3. Safety profile (debug, hardened or release).
4. Containment policy (fail-fast, poison-region or error-only).
5. Which network backend is active (`net`: native OS sockets or the in-memory transport).
6. Platform probes (`asx_doctor_probe`):
   - `clock`: reads never go backwards, and a real clock advances.
   - `entropy`: two draws differ.
   - `socket`: a TCP listener binds on loopback.
   - `reactor`: a loopback TCP echo between two tasks completes, each task parked on its socket until the reactor wakes it.
   - `blocking_job`: a task parks on a blocking-pool job and gets its result.

   A probe the build cannot run reports SKIP. A deterministic build has no OS sockets or readiness, so there `socket` and `reactor` are SKIP and the blocking job runs inline. The probe tasks run under a scheduler run bounded by `ASX_DOCTOR_PROBE_TIMEOUT_NS` (2 s), so a reactor that never delivers readiness FAILs `reactor` rather than hanging.

A SKIP never makes a report unhealthy: `asx_doctor_is_healthy` counts FAILs only. Ghost violations, deadline misses and watchdog violations are monitor checks (above), not doctor checks. The report renders as text or JSON (`asx_report_doctor_text`, `asx_report_doctor_json`, `asx doctor --json`). Each check produces a named finding with severity, message, current value, and capacity.

## Native I/O: Sockets, DNS, Files, Processes, Signals

Native I/O exists only in live (non-deterministic) builds of the POSIX profile; the other profiles compile it out. There, `asx_posix_hooks_install()` supplies a real readiness reactor (epoll with one-shot arming on Linux, poll(2) elsewhere) and a pthread blocking pool; `asx_runtime_init_default()` and the app runner install these hooks for you. When `asx_runtime_init` finds a live reactor, it switches the net, fs, process, and signal surfaces to their **NATIVE** backends. A runtime initialized with plain `asx_runtime_hooks_init()` hooks, deterministic builds, and `*_reset()` keep the in-memory **MEMORY** backends, so lab, replay, and conformance runs never touch the OS. There is no kqueue, IOCP or io_uring backend (selecting `ASX_IO_BACKEND_IO_URING` is refused with `ASX_E_PERMISSION_DENIED`). Every native operation that would block parks the polling task on readiness and returns `ASX_E_PENDING`, and the reactor wakes exactly that task:

| Surface | Native behaviour |
|---|---|
| TCP / UDP | Non-blocking BSD sockets. A read returning `ASX_OK` with 0 bytes is EOF, writes may be partial, and `ASX_E_DISCONNECTED` means reset or refused. |
| DNS | Literals (IPv4, full RFC 4291 IPv6, `localhost`) resolve deterministically. Other names run `getaddrinfo` on the blocking pool through `asx_resolve_poll`, and the task parks until the lookup's completion wakes it. |
| HTTP/1.1, WebSocket | Sans-IO engines (`asx/net/http.h`, `asx/net/websocket.h`) plus server/client connection drivers over the stream API. Keep-alive and RFC 6455 framing are included. The HTTP server (`asx_http_server_poll` over an `asx_server`) follows Rust's `Http1Listener` defaults: an idle timeout (60 s) bounds keep-alive idling, reading a whole request and stalled writes, so slow clients cannot hold a slot; at most 1000 requests per connection; at the connection limit (16 slots, `ASX_HTTP_SERVER_MAX_CONNS`) extra clients are accepted and closed at once instead of hanging; a graceful shutdown closes what is left at the drain deadline (`drain_timeout_ms`, 30 s); `listen_addr` binds any IPv4/IPv6 address, including `0.0.0.0` and `::`. `tests/e2e/http_robustness.sh` checks this on real sockets. |
| Files | Real files and directories (open/read/write/seek/sync/metadata, `mkdir -p`, rename, directory iteration). Regular-file I/O runs synchronously. |
| Processes | fork/execve with PATH lookup, env, and cwd. Exec failures come back through an error pipe. Non-blocking stdio pipes park on readiness, exit waits park on a pidfd on Linux, and children are always reaped. |
| Signals | Refcounted `sigaction` handlers feed a self-pipe, and each subscriber parks on its own duplicate. The app runner turns SIGTERM/SIGINT into a `SHUTDOWN` cancel of the server region. |

Real sockets need a live POSIX build. A plain `make build` is CORE and
deterministic, so its server listens on the in-memory transport below,
not on the OS:

```bash
make build PROFILE=POSIX DETERMINISTIC=0 LDFLAGS="-lpthread -lrt"
```

With CMake, configure the same build, or pull the library into your own
project (the `asx` target carries its include path and thread library):

```bash
cmake -S . -B build-posix -DASX_PROFILE=POSIX -DASX_DETERMINISTIC=OFF
cmake --build build-posix
```

```cmake
set(ASX_PROFILE POSIX CACHE STRING "" FORCE)
set(ASX_DETERMINISTIC OFF CACHE BOOL "" FORCE)
set(ASX_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(asupersync_ansi_c)
target_link_libraries(my_server PRIVATE asx)
```

Once `asx_runtime_init` has run, `asx_net_get_backend()` reports which
backend is active (`ASX_NET_BACKEND_MEMORY` or `ASX_NET_BACKEND_NATIVE`), and
`asx doctor` lists it as its `net` check.

## In-Memory Network Transport

The MEMORY backend provides a deterministic in-memory transport that mirrors real socket semantics without touching the OS network stack. This enables network-aware scenarios to run deterministically in lab mode:

**TCP**: Listener with an accept queue `ASX_MAX_TCP_STREAMS` deep (16 by default), stream handles each with one receive buffer of `ASX_BUF_CAPACITY` bytes (4,096 by default); a write copies into the peer's buffer. `listen()` → `accept()` → `connect()` → `send()`/`recv()` → `close()`. The port namespace behaves like the OS's: port 0 takes an ephemeral port (from 49152, deterministic), and an address already listening is refused with `ASX_E_ALREADY_EXISTS`. An accept with no client, a read of an empty stream, or a write to a full peer parks the polling task until a connection, data, the peer's close, or inbox space wakes it, so an idle server costs no polls.

**UDP**: Socket with a 4-deep datagram queue, each datagram up to `ASX_BUF_CAPACITY` bytes (larger sends return `ASX_E_BUFFER_TOO_SMALL`, a full queue `ASX_E_WOULD_BLOCK`). `bind()` → `sendto()`/`recvfrom()` → `close()`.

**Address handling**: IPv4 dotted-quad parser, IPv4/IPv6 loopback constructors, address equality. Connecting to an address with no in-memory listener succeeds with an unconnected stream whose reads and writes return `ASX_E_PENDING` indefinitely (a read parks the polling task); a UDP send to an address with no bound socket returns `ASX_E_PENDING`.

**Happy eyeballs ordering**: Resolution results are ordered by address-family preference (IPv6 first by default), with a small per-resolver cache. `asx_tcp_connect_host` connects to the first ordered endpoint; racing several endpoints is a task-group `RACE` away.

## Buffer and Byte Slice Primitives

The bytes subsystem provides zero-allocation buffer management:

**`asx_buf`** (immutable slice): Pointer + length over `const uint8_t*`. Constructors from raw pointer, C string, or empty. Supports slicing with bounds validation and equality comparison.

**`asx_buf_mut`** (mutable buffer): Fixed-capacity buffer with read/write position cursors. Supports sequential write (append), sequential read (consume), clear (reset cursors), and remaining-capacity queries. All operations are bounds-checked: writes beyond capacity return `ASX_E_RESOURCE_EXHAUSTED`, and reads past the readable bytes return `ASX_E_INVALID_ARGUMENT`.

Both types are stack-allocable and designed for cursor-based I/O patterns: write into a `buf_mut`, then hand off an immutable `buf` slice for consumption.

## Stream Combinators: Async Iterators

The stream subsystem provides poll-based async iterators with zero dynamic allocation:

```c
#include <asx/stream/stream.h>
#include <stdio.h>

static int g_doubled;

static void *double_it(void *item, void *user_data) {
    (void)user_data;
    g_doubled = *(const int *)item * 2;
    return &g_doubled;
}

int main(void) {
    static const int numbers[] = {1, 2, 3};
    asx_stream source;
    asx_stream doubled;
    asx_stream_iter_state source_state;
    asx_stream_map_state map_state;
    void *item;

    /* An array source, mapped through double_it */
    asx_stream_iter_init(&source, &source_state, numbers, sizeof numbers[0], 3);
    asx_stream_map_init(&doubled, &map_state, source, double_it, NULL);

    /* ASX_STREAM_READY (item available) | ASX_STREAM_PENDING | ASX_STREAM_DONE;
     * the waker argument is accepted but no source uses it yet */
    while (asx_stream_poll_next(&doubled, NULL, &item) == ASX_STREAM_READY) {
        printf("%d\n", *(const int *)item); /* 2, 4, 6 */
    }
    return 0;
}
```

Sources and combinators include:
- **Iter source**: Iterate over a fixed array.
- **Channel/Watch/Broadcast adapters**: Bridge channel receives into the stream interface.
- **Transforming**: map, filter, filter_map, scan, inspect, enumerate, dedup, flatten, flat_map.
- **Slicing and combining**: take, skip, take_while, skip_while, chain, merge, zip, peekable, fuse, chunks, window, throttle.
- **Terminal**: fold, count, for_each, any, all, collect, nth, last.

No stream source uses the waker argument yet. The channel and broadcast adapters use waiting receives, so inside a scheduler poll a pending stream parks the polling task until a send or close wakes it; the watch adapter returns `ASX_STREAM_PENDING` without parking.

## Security Audit: Ambient Authority Catalog

The security subsystem tracks ambient authority, meaning hidden global state or implicit capabilities that bypass the explicit `asx_cx` capability flow.

The **audit runner** (`asx_ambient_audit`) walks a hand-maintained catalog of ambient-authority uses, records an evidence entry per catalog entry plus a pass/fail verdict, and fails if a non-exempted entry is added (violation ceiling 0):
- **Exempted**: the clock and entropy providers (capability boundaries by design).
- **Pristine list** (`asx_audit_pristine_modules`): modules meant to use no ambient authority.

The catalog exempts the clock and entropy providers: the POSIX and Win32 runtime hooks (`src/platform/*/hooks.c`), which deterministic builds and the lab replace with a virtual clock and a seeded PRNG, and the test-log helper's wall-clock timestamps. `make lint` scans the source (`tools/ci/check_ambient_authority.py`): it fails on an ambient clock or entropy call (`clock_gettime`, `time`, `rand`, `getrandom`, `/dev/urandom`, `QueryPerformanceCounter`, `BCryptGenRandom` and the like) in any file the catalog does not exempt, and on a catalog or pristine-list path that does not exist.

### Secrets Need Real Entropy

WebSocket client keys and frame masks, web session IDs and CSRF tokens protect something, so they are drawn with `asx_runtime_random_secure_u64()`, not the general `asx_runtime_random_u64()`. In a deterministic build both read the seeded stream, which replay needs. In a live build (`DETERMINISTIC=0`) the secure draw never answers from the default hook table's built-in PRNG, whose seed is a public constant: it fails closed with a status and writes nothing.

| Live-build hook table | Secure draw |
|---|---|
| POSIX default (`asx_runtime_init_default`): `getrandom(2)` / `getentropy(3)` / `/dev/urandom` | served |
| WIN32 default: `BCryptGenRandom` | served |
| A source the application installs (hook table or builder entropy hooks) | served; the application vouches for it |
| CORE, FREESTANDING, EMBEDDED_ROUTER, HFT, AUTOMOTIVE defaults, a runtime built by the builder without entropy hooks | `ASX_E_HOOK_INVALID` |
| No entropy hook, or the OS source failed | `ASX_E_HOOK_MISSING` |

An OS failure is reported, not papered over: `asx_entropy_hooks.try_u64_fn` is the fallible form of the source, and the platform hooks have no pid-and-clock fallback. The WebSocket engine, `asx_web_session_create()` and `asx_web_csrf_init()` return the draw's status with nothing created (no handshake request, no queued frame, no session, an empty CSRF token).

## Lab Runtime: Deterministic Test Execution

The lab runtime wires together virtual time, seeded PRNG, and scenario execution into a single convenient testing harness:

```c
#include <asx/asx.h>
#include <asx/runtime/lab.h>
#include <stdio.h>

static asx_status open_and_tick(asx_lab *lab, void *user_data) {
    asx_region_id region;
    (void)user_data;
    asx_lab_advance_time(lab, 5000000); /* 5 ms of virtual time */
    return asx_lab_open_region(lab, &region);
}

int main(void) {
    asx_lab_config cfg;
    asx_lab lab;
    asx_lab_scenario scenario;
    asx_lab_result result;
    asx_status st;

    st = asx_lab_config_init(&cfg);
    if (st != ASX_OK) return 1;
    cfg.seed = 42;
    cfg.max_polls = 100; /* per scenario step */
    st = asx_lab_init(&lab, &cfg);
    if (st != ASX_OK) return 1;

    /* A scenario is a sequence of step functions */
    asx_lab_scenario_init(&scenario, "open-and-tick");
    st = asx_lab_scenario_add_step(&scenario, open_and_tick, NULL);
    if (st == ASX_OK) {
        st = asx_lab_run_scenario(&lab, &scenario, &result);
        printf("%u/%u steps, %llu ns, %llu polls\n", result.steps_completed, result.steps_total,
               (unsigned long long)result.elapsed_ns, (unsigned long long)result.polls_total);
    }
    asx_lab_shutdown(&lab);
    return st == ASX_OK ? 0 : 1;
}
```

The lab provides:
- **Seeded entropy**: `asx_lab_random_u64()` uses a deterministic PRNG seeded at init.
- **Seeded dispatch**: `asx_lab_init` turns on Rust's `LabRuntime` dispatch with one worker, seeded from `config.seed` (`asx_scheduler_use_lab_dispatch`). Each scheduler step draws one value from a seeded xorshift64 and polls one task, chosen by lane (cancel before ready), priority and wake order, ties broken by the draw. Tasks that are ready together can therefore run in a different order under another seed, and run in the same order under the same seed; `asx_scheduler_record_dispatches()` reads the order back and `asx_scheduler_schedule_certificate()` gives Rust's schedule certificate for it. A lab scenario that mirrors a captured fixture dispatches in the capture's recorded order (`tests/unit/runtime/test_lab.c`, from `scheduler-yield-interleave-001`). The model differs from the sweep in what a caller can observe: `asx_lab_run` runs every live task (its `region` argument only has to be valid), its budget counts steps, a task spawned from a poll is admitted at the next step, and obligation trace events are posted to the end of the poll. `config.scheduler = ASX_LAB_SCHEDULER_SWEEP` selects the sweep scheduler instead (every runnable task polled each round, in arena order), which is what `asx_scheduler_run` does for a live host; the seed then reaches only entropy.
- **Virtual time**: the clock is frozen, as in Rust's `LabRuntime`: reading it never moves it. `asx_lab_advance_time(lab, ns)` moves it; `asx_lab_advance_to_next_timer()` moves it to the earliest armed timer and fires the timers then due; `asx_lab_next_timer_deadline()` reports that deadline. `asx_lab_run(lab, region, &budget)` runs the scheduler until idle, leaving the clock alone, unless `config.auto_advance` is set (off by default, like Rust's), in which case it jumps the clock to the next timer whenever every task waits on one.
- **Bounded execution**: a step whose scheduler polls exceed `max_polls` (default 1,024) fails with `ASX_E_POLL_BUDGET_EXHAUSTED`; the check runs after the step returns, so it cannot interrupt a step that never returns.
- **Region convenience**: `asx_lab_open_region()` opens a region after checking the lab is initialized.

This is a mechanism for writing tests that are reproducible across platforms: no real clocks, no real entropy, no real I/O. (The Rust parity oracle, `tools/conformance/runner.c`, drives the same dispatch through its scenario interpreter and compares the order and the schedule certificate with Rust's captures.)

## Vertical Adapters: Profile-Specific Admission Evaluators

Vertical adapters (`include/asx/runtime/vertical_adapter.h`) are overload-admission evaluators for the HFT, Automotive and Embedded Router profiles. `asx_adapter_evaluate(id, mode, used, capacity, &out)` applies that profile's overload-catalog policy (above). ACCELERATED mode returns the same decision plus annotations:

| Adapter | Profile | Policy | ACCELERATED annotations |
|---|---|---|---|
| HFT | `ASX_PROFILE_HFT` | Shed oldest | p99 and overflow from the scheduler latency histogram |
| Automotive | `ASX_PROFILE_AUTOMOTIVE` | Backpressure | Deadline miss rate and audit count |
| Router | `ASX_PROFILE_EMBEDDED_ROUTER` | Reject | Queue depth, headroom, reject streak |

`asx_adapter_isomorphism_builtin()` / `asx_adapter_isomorphism_check()` compare the two modes' decision digests over a range of loads. Both modes share one policy, so this confirms that the annotations do not change the decision. The adapters do not change scheduling, wait policy or tracing.

## Examples, Vignettes, and End-to-End Scenarios

The test and example suites serve as executable documentation:

### Examples (<!-- fact:examples -->14<!-- /fact --> programs in `examples/`)

`make examples` builds them with the warnings-as-errors policy into `build/examples/`; `make test-examples` (part of `make test`, and run in CI for the core and browser profiles) also runs each and fails if any scenario fails. `ex_browser_boundary` builds only with `PROFILE=BROWSER`, and `ex_quickstart`, which uses the blocking pool, only without it. To discard the status of an `ASX_MUST_USE` call on purpose, use `ASX_IGNORE_RESULT(expr)`: GCC does not let a `(void)` cast silence `warn_unused_result`.

| Example | Demonstrates |
|---|---|
| `ex_quickstart.c` | Kernel lifecycle: region open, task spawn, scheduler run, quiescence, drain |
| `ex_actor_supervision.c` | Actor mailbox, cast+call semantics, graceful stop, one-for-one restart |
| `ex_channel_flow.c` | MPSC channel two-phase send (reserve, then send or abort), FIFO receive, sender close then `ASX_E_DISCONNECTED` |
| `ex_cancel_drain.c` | Cancellation protocol and region drain semantics |
| `ex_timeout_deadline.c` | Timer wheel register / collect-expired / cancel, poll-budget exhaustion, budget meet |
| `ex_encoding_decoding.c` | Encoding/decoding pipelines, wire-format round-trips, progress tracking |
| `ex_evidence_monitoring.c` | Evidence collection, health policies, NDJSON rendering, observability snapshots |
| `ex_gen_server.c` | A counter GenServer: a client task's polled call, cast, stop and join |
| `ex_join_set.c` | Dynamic JoinSet task collection and completion-order polling |
| `ex_lab_replay.c` | Trace capture and digest, identical digests across repeated runs, ghost determinism monitor |
| `ex_browser_boundary.c` | Browser profile surfaces, fail-closed gating, browser-safe operations |
| `ex_browser_replay.c` | Browser profile combined with replay verification |
| `ex_network_surface.c` | Resolver, dual-stack discovery, happy-eyeballs, TCP/UDP ghost contracts |
| `ex_pipe_io.c` | Anonymous pipe I/O, buffered reads/writes, disconnect handling |

### API Vignettes (<!-- fact:test_vignettes -->12<!-- /fact --> walkthroughs in `tests/vignettes/`)

Vignettes are self-contained programs that demonstrate one API pattern each with detailed comments. They serve as both documentation and regression tests:

| Vignette | Pattern |
|---|---|
| `vignette_lifecycle.c` | Region/task/scheduler/quiescence basics |
| `vignette_hooks.c` | Freestanding custom hook installation |
| `vignette_obligations.c` | Obligation reserve/commit/abort flow |
| `vignette_replay.c` | Event capture and deterministic replay |
| `vignette_network.c` | Network resolver and socket operations |
| `vignette_budgets.c` | Task budget algebra and exhaustion |
| `vignette_encoding_decoding.c` | Encode/decode pipeline walkthrough with artifact summaries |
| `vignette_session_link.c` | Long-lived request/response coordination over a session pair |
| `vignette_observability.c` | Snapshot capture and inspection |
| `vignette_security.c` | Authenticated symbols, derived-context rejection, security negative-test suite |
| `vignette_console.c` | Doctor and inspection rendering |
| `vignette_plan.c` | Plan DAG and rewrite certificates |

### End-to-End Scenarios (<!-- fact:test_e2e -->24<!-- /fact --> programs in `tests/e2e/`)

E2E programs exercise full runtime paths. Each has a shell family script; `tests/e2e/run_all.sh` (`make test-e2e`) runs all of them except the POSIX adapter smoke, which CI's compiler-matrix job runs on its POSIX legs:

| Scenario | What It Tests |
|---|---|
| `e2e_core_lifecycle.c` | Region lifecycle, task spawn/complete, obligations, cancellation, quiescence, timers, MPSC two-phase send |
| `e2e_nested_regions.c` | Parent/child/grandchild shutdown order and Q2 quiescence evidence |
| `e2e_foundational_contracts.c` | IDs, outcomes, cancellation, budgets and policies working together |
| `e2e_actor_supervision.c` | Actor and supervision semantics |
| `e2e_native_host.c` | Filesystem, process and signal surfaces (smoke lane) |
| `e2e_network_surface.c` | Resolver, TCP and UDP surfaces on the deterministic in-memory transport |
| `e2e_posix_adapter_smoke.c` | POSIX hook installation: clock, entropy, runtime init |
| `e2e_server_shutdown.c` | Native server bootstrap and shutdown |
| `e2e_http_robustness.c` | A live HTTP server on real sockets, driven by `http_robustness.sh` (needs a live POSIX build) |
| `e2e_native_record_replay.c` | A live HTTP server run (keep-alive, half request, connection reset, SIGTERM drain) recorded to a boundary journal and replayed with no socket opened, driven by `native_record_replay.sh`; the replay must reproduce the trace digest bit for bit. Built with `-DASX_TEST_RACE` it plants an order dependence (a lookup that fails unless a register came first), which the same script records under a racing pair of clients until it triggers and replays, requiring the same trace position every time, with a serial control that never triggers. `native_crash_continuity.sh` drives the same binary to kill the recording at random stream offsets and replay each survivor's committed prefix |
| `e2e_hft_microburst.c` | HFT admission under load, overload handling, fairness, mass cancellation |
| `e2e_market_open_burst.c` | HFT market-open admission spike and recovery |
| `e2e_automotive_watchdog.c` | Checkpoints under deadlines, degraded mode, watchdog containment |
| `e2e_automotive_fault_burst.c` | Fault-injection cascades under the automotive profile |
| `e2e_router_storm.c` | Region churn and task exhaustion under the router profile |
| `e2e_parallel_swarm.c` | Large-swarm PARALLEL-profile waves: tasks, cancellation, MPSC pressure, timers, blocking work |
| `e2e_codec_parity.c` | JSON and BIN round trips and cross-codec equivalence |
| `e2e_continuity.c` | Binary trace export/import, replay verification, divergence detection across simulated restarts |
| `e2e_continuity_restart.c` | Trace persistence across a simulated restart, corrupted-trace detection, snapshots |
| `e2e_raptorq_erasure.c` | RFC 6330 encode, symbol loss, decode and object reassembly |
| `e2e_robustness.c` | Exhaustion, stale handles, region poisoning, fault containment, allocator seal |
| `e2e_robustness_endian.c` | Endian round trips and unaligned access |
| `e2e_robustness_exhaustion.c` | Arena, channel, timer and obligation limits and failure-atomic rollback |
| `e2e_robustness_fault.c` | Clock anomalies, entropy, allocator failure paths under injected faults |

The browser (`browser_smoke.sh`), CLI (`cli_smoke.sh`), examples, install and OpenWrt packaging lanes are shell families without a C driver of their own.

## Build System and Compiler Policy

The Makefile enforces strict compilation standards across all targets:

**Compiler flags** for the library and its tests (warnings-as-errors, always on):
```
-std=c99 -Wall -Wextra -Wpedantic -Werror
-Wconversion -Wsign-conversion -Wshadow
-Wstrict-prototypes -Wmissing-prototypes
-Wswitch-enum -Wformat=2
-Wno-unused-parameter
```

Every enabled warning is an error. One warning is switched off, unused parameters (`-Wno-unused-parameter`; MSVC builds use `/W4 /WX /wd4100`, its equivalent). The benchmark and fuzz harnesses relax a few more (`-Wno-conversion`, `-Wno-sign-conversion`, `-Wno-unused-result`). Sign conversions, implicit truncations, missing prototypes, and unhandled enum values are all caught at compile time. Debug builds add `-O0 -g -DASX_DEBUG=1`; release builds use `-O2 -DNDEBUG`.

**Lint gates**:

| Gate | What It Catches | Run by CI |
|---|---|---|
| `format-check` | clang-format violations (deterministic formatting) | yes (`check`) |
| `lint` | cppcheck static analysis across src/ | yes (`check`) |
| `lint-docs` | Public API doc coverage; the README's C samples compile, its inventory numbers and capacity table match the tree | yes (`check`) |
| `lint-checkpoint` | Kernel loops missing `asx_checkpoint()` calls | yes (`check`) |
| `lint-anti-butchering` | Semantic-sensitive changes without a complete "Guarantee Impact" block and linked evidence | yes (`check`) |
| `lint-static-analysis` | cppcheck and clang-tidy with curated flags and explicit waivers | yes (`check`) |
| `lint-scenarios-v2` | The oracle's JSON schemas and every DSL v2 scenario validate | yes (`conformance`) |
| `lint-evidence` | Closed beads missing evidence linkage | no (`make check`, `make check-ci`) |
| `lint-semantic-delta` | Semantic behavior changes exceeding the delta budget (default: 0) | no (`make check`, `make check-ci`) |
| `lint-schema-validation` | JSON fixture files violating schema contracts | no (`make check`, `make check-ci`; nightly runs `validate_schemas.sh --strict`) |

**Size and performance gates**:
- `make size-gate`: Measures library size and cold-start time against the budgets in `tools/ci/size_cold_start_baselines.json`; exceeding a budget fails the gate.
- `make slo-gate`: Evaluates performance SLOs against `tools/ci/slo_baselines.json`. Latency or throughput regressions fail the gate.
- The perf workflow (`.github/workflows/perf.yml`) runs the same evaluators on pushes to `main`, not on pull requests.

**Local vs CI**: the gate of record is `.github/workflows/ci.yml` (table below). The two make aggregates approximate it:
- `make check`: format-check, every lint gate except `lint-scenarios-v2`, build, `make test`, model check, ABI checks, `formal-check`.
- `make check-ci`: the lint gates except `lint-docs`, build and browser builds/suites, `make test`, the 4x-capacity unit suite, model check, the vertical e2e lanes, fixture-integrity, test-gates, codec-equivalence, profile-parity, parallel-parity, fuzz-smoke, the embedded matrix and bare-metal builds. It does not run `make conformance`, `lint-docs`, `formal-check`, the full e2e suite or Rust-vs-C fuzzing.

Neither aggregate runs the sanitizer, QEMU, MSVC, `-m32` or compiler-matrix jobs.

## Formal Verification

Beyond conventional testing, `asx` includes exhaustive state-machine checks and algebraic property tests. None of them runs a model checker today.

**Transition harnesses** (`tests/formal/cbmc/`) are written so CBMC could run them (`-DCBMC` selects `__CPROVER_assert` / `__CPROVER_nondet_*` through `cbmc_compat.h`), but neither the Makefile nor CI invokes `cbmc`: `make formal-cbmc` builds them with the normal C compiler, and each enumerates its state space exhaustively:
- Task transition legality: all 36 cells of the 6x6 state matrix are checked. Out-of-range states are rejected. Terminal states have no outgoing transitions. Cancel phase progression is monotonic.
- Region transition legality: close/drain constraints checked for all state combinations.
- Obligation linearity: only RESERVED has outgoing transitions; COMMITTED, ABORTED and LEAKED are absorbing, so the table admits no double resolution. A leak is a legal RESERVED → LEAKED transition that is detected, not ruled out.

**Algebraic property tests** (`tests/formal/algebraic/`) check, over fixed sample sets (six representative budgets; every cancel kind):
- Budget lattice laws: identity (`meet(infinite, x) = x`), absorption (`meet(exhausted, x) = exhausted`), commutativity, associativity, idempotence, and the narrowing property (meet can only tighten, never loosen).
- Outcome lattice: join operator associativity and commutativity.
- Cancel monotonicity: severity is non-decreasing across kinds and `asx_cancel_strengthen` never lowers it (idempotent, associative); cleanup budgets only tighten.

**Litmus tests** (`tests/formal/litmus/`) are single-threaded checks of type layout, integer and enum assumptions, and the atomics, seqlock and EBR contracts, each built with `ASX_LOCKFREE_SINGLE_THREAD=1` and `=0`; no concurrent threads run.

Run all formal verification: `make formal-check` (includes `formal-cbmc`, `formal-algebraic`, `formal-tv`, `formal-litmus`, `formal-codegen`).

## Differential Fuzzing

The C fuzz harness (`tests/fuzz/fuzz_differential.c`) generates random operation sequences and checks on every iteration:

1. **Self-consistency**: Running the same scenario with the same seed produces identical semantic digests.
2. **Mutant robustness**: each scenario is mutated (remove, duplicate, swap, change kind, tweak argument, insert, change index) and run twice; both runs must match, and a crash aborts the run. The fuzz build (`-O2 -DNDEBUG`) has no sanitizers, so undefined behavior that does not crash goes undetected (CI's `sanitizers` job runs the unit suite, not the fuzzer, under ASan/UBSan).

These C checks do not measure Rust parity. `make fuzz-differential` runs
generated DSL v2 scenarios in asupersync itself (`tools/twin_run`) and in C,
then compares the same canonical outputs exactly. The target first validates
generated inputs against the normative scenario schema with
`check-jsonschema==0.38.2` (or its pinned `uvx` invocation); missing validation
tooling or invalid inputs fail before capture. Generated IDs and filenames
include the required three-digit suffix without limiting the requested count.

`make test-fuzz-differential` checks live Rust captures against both the clean
C runtime and a budget-priority mutant, then requires a reduced counterexample
to pass the clean runtime and fail the mutant. The old
`tools/rust_fuzz_target` crate is retained as historical source and deliberately
refuses to compile: its digest used a different projection from C and could
not establish semantic parity.

The fuzzer covers cancellation, timers, channels, obligations, budget exhaustion, region lifecycle, and quiescence. A companion minimizer (`fuzz_minimize.c`) performs delta-minimization on failing cases to produce minimal reproducing scenarios.

```bash
make fuzz-smoke          # 100 iterations (CI gate)
make fuzz-counterexample-replay
make fuzz-nightly        # 100,000 iterations (nightly)
```

Durable counterexamples live in `fixtures/fuzz_counterexamples/` with schema
`asx.fuzz_counterexample.v1`. Add minimized C sanitizer crashes or determinism
failures there after triage; every fixture records the deterministic input
seed, expected C exit and summary counters, and minimization metadata.
`make fuzz-minimize` retains live DSL v2 counterexamples under
`build/fuzz_v2/seed-<seed>/minimized/` (the nightly workflow uploads that
tree; unpack it under `build/fuzz_v2/` to work from a night's divergences).
After fixing a divergence, one command promotes its minimized counterexample
into the corpus every push runs:

```bash
make fuzz-minimize FUZZ_V2_SEED=9
make fuzz-promote FUZZ_V2_SEED=9 PROMOTE_ID=gen-9-017   # [PROMOTE_NAME=<slug>-NNN]
```

`fuzz-promote` renames `gen-9-017-min.scenario.json` to the schema's id
pattern (`gen-9-017-min-001` by default), validates it, captures its Rust
fixture with `twin_run` at that moment (never hand-written or edited), requires
the C runtime to pass it, writes the scenario to
`tests/conformance/scenarios_v2/` and the fixture to
`fixtures/rust_reference_v2/`, and runs `lint-scenarios-v2` and
`fixture-integrity` over the corpus. It never overwrites a corpus file;
`PROMOTE_ALLOW_FAILING=1` lands a divergence the C runtime still fails, which
leaves `make conformance` red until it is fixed. Afterwards update the README
`rust_fixtures` fact (`sh tools/count_inventory.sh --facts`) and commit both
files with the divergence's bead. `tests/gates/test_fuzz_promotion.sh` plants
each refusal (an existing file, a bad name, an invalid scenario, a failed or
foreign capture, a failing C runtime) against stub tools.

The step has been run on a real divergence: `make fuzz-differential
FUZZ_V2_SEED=16 FUZZ_V2_COUNT=200` against the runner built from `73681a0`
(a past commit, before `2c1ac9d`) fails 10 of its 199 captures, the same
captures pass on the current runner, `fuzz-minimize` reduces `gen-16-10-001`
from 34 elements to 3, and `fuzz-promote` installed it as
`gen-16-10-001-min-001`. That fixture fails the `73681a0` runner (its
`obligation.leaked` lacked the `duration_ns` Rust emits) and passes the
current one.

Resource-pressure scenarios live in `fixtures/resource_pressure/` with schema
`asx.resource_pressure.failure_atomic_scenarios.v1`. Each listed scenario must
have a matching record from `make resource-pressure-gate`; the gate emits
profile/resource-class evidence under `build/resource-pressure/` and fails if a
resource-exhausted operation mutates its pre-operation snapshot or if CORE and
the constrained lane disagree on canonical semantic digest.

## Conformance Fixture Format

The Rust parity fixtures live in `fixtures/rust_reference_v2/` (schema `asx.fixture.v2`). Each one is the unmodified output of `tools/twin_run`, which runs an `asx.scenario.v2` scenario in asupersync's LabRuntime at the pinned rev. Abridged:

```json
{
  "schema": "asx.fixture.v2",
  "scenario_id": "obligation-reserve-commit-001",
  "scenario": {
    "schema": "asx.scenario.v2", "unit": "obligation", "seed": 42,
    "regions": [{"name": "r.main", "parent": "root", "budget": null}],
    "tasks": [{"name": "t.a", "region": "r.main", "budget": null, "program": [
      {"op": "reserve", "kind": "Lease", "as": "o.lease"},
      {"op": "yield"},
      {"op": "commit", "obligation": "o.lease"}]}],
    "expect": {"kind": "ok"}
  },
  "schedule": {"forced_schedule": "...", "certificate_hash": "...", "dispatches": ["1@0 t.a ready", "..."], "decisions": "..."},
  "trace": [[{"k": "region.created", "region": "root", "parent": null}], "..."],
  "snapshot": {"regions": {}, "tasks": {}, "obligations": {}, "channels": {}, "timers_pending": 0, "now_ns": 0, "quiescent": true},
  "observations": [{"step": 1, "task": "t.a", "op": "reserve", "status": "ASX_OK", "value": null}],
  "trace_digest": "sha256:...", "snapshot_digest": "sha256:...", "semantic_digest": "sha256:...",
  "vocabulary": "asx.vocab.v2",
  "provenance": {"producer": "tools/twin_run", "rust_baseline_commit": "5e60b1c4c...",
                 "rust_toolchain_release": "...", "cargo_lock_sha256": "...", "capture_run_id": "<uuid>"}
}
```

`make conformance` runs each scenario through the C runtime (`build/bin/asx-conformance`, lab dispatch, same seed) and compares the trace (Foata layers), snapshot, observations and dispatch order canonically. A FAIL is a C/Rust divergence and an ERROR a capability the C side lacks; either is fixed on the C side, never by editing the fixture.

The older corpus in `fixtures/rust_reference/` (units `core_budget`, `core_cancel`, `core_channel`, `core_combinator`, `core_lifecycle`, `core_timer`, `smoke`, with profile and codec variants) is not executed. Only `fixture-integrity`, `codec-equivalence` and `profile-parity` read it. Its `*.codec_bin.json` variants are JSON text that differ from their JSON twins in the `codec` field and run ID, and its capture tool (`tools/fixture_capture`) largely wrote the expected events itself rather than running asupersync; the `core_combinator` fixtures are hand-written (see `docs/REALITY_CHECK_AND_BRIDGE_PLAN.md`).

## Portability Layer

`include/asx/portable.h` provides alignment-safe, endian-aware load/store functions for cross-platform binary I/O:

```c
#include <asx/portable.h>

void rewrite_port(const uint8_t *wire, uint8_t *out, uint16_t port) {
    /* Alignment-safe little-endian load (works on any address) */
    uint32_t header = asx_load_le_u32(wire);
    (void)header;

    /* Big-endian store for network byte order */
    asx_store_be_u16(out, port);
}
```

Byte order is detected at compile time from `__BYTE_ORDER__` (little-endian is assumed when the compiler does not define it, as with MSVC); the load/store helpers do not depend on it. Byte-order canaries (`0x04030201` for little-endian, `0x01020304` for big-endian) can be stored in a buffer and verified to catch producer/consumer mismatches. All functions use byte-by-byte access, with no pointer casts, no platform intrinsics, and no undefined behavior from misaligned reads. CI runs the unit suite, codec tests included, on little- and big-endian MIPS, ARMv7, AArch64 and RISC-V under QEMU as well as on x86.

Wire format conventions: binary fixture codec uses big-endian (network byte order); binary trace persistence uses little-endian.

## WASM ABI Contract

The ABI module (`include/asx/abi/wasm_abi.h`) defines type contracts for a future boundary between `asx` and a host environment (primarily WebAssembly). `make build-wasm32` links the library for wasm32 and `make test-wasm32-replay` runs the conformance fixtures through it under node, but no host binds these types (the replay entry passes fixture bytes through plain linear memory), so this contract has not run under WebAssembly:

**Feature flags** (8 bits defined in a `uint32_t`): deterministic mode, channels, timers, obligations, symbols, JSON codec, BIN codec, ghost monitors. Channels, timers, obligations and symbols are always set; the others follow the build. The host reads them from `asx_abi_version_current().feature_flags`.

**Compatibility classification** (`asx_abi_check_compat`): `COMPATIBLE` (full feature parity), `DEGRADED` (this build's minor version is older than the remote's, or it lacks features the remote wants; `missing_features` lists them and the host must not use them), or `INCOMPATIBLE` (major version mismatch; the host should not proceed). The function only classifies.

**Bootstrap phases** (9): `UNINITIALIZED → ABI_CHECK → HOOKS_BIND → PROVIDER_INIT → RUNTIME_INIT → READY → SHUTDOWN → TERMINATED`, plus `FAILED`, reachable from the init and shutdown phases. `asx_boot_transition_check(from, to)` is a lookup the host can call: skipping a phase returns `ASX_E_INVALID_TRANSITION`, while TERMINATED and FAILED may return to UNINITIALIZED. The runtime itself does not track a boot phase.

**Boundary types**: `asx_abi_bytes` (opaque byte span), `asx_abi_request` (method + payload + timeout), `asx_abi_response` (status + payload + recoverability), C type definitions for that future boundary.

## Lane-Based Parallel Scheduler

The parallel subsystem (`include/asx/runtime/parallel.h`) implements a
deterministic lane-based scheduler with logical workers (up to 64 in generic
PARALLEL builds). It does not use multiple cores today: `asx_parallel_run`
executes every lane on the calling thread, no platform adapter runs worker
lanes on separate OS threads, and the commit-authority report always shows
`native_live_enabled = 0`. The `parallel-parity` gate compares worker counts
1, 2, 8, and 64 for canonical digest stability. The shipped guarantee is
replay-stable event commitment and resource-plane equivalence; concurrent
execution of lanes is future work that must preserve that commit order.

**Three lane classes**:
- **READY**: Tasks with pending work (normal polling).
- **CANCEL**: Tasks in CancelRequested or Cancelling phase (priority drain).
- **TIMED**: Tasks the caller assigns there (`asx_inject_timed`); a task there is dispatched once its deadline (its armed wake timer or budget deadline, whichever is earlier) is due, earliest first, and the dispatch consumes the entry. Automatic classification only produces READY or CANCEL.

**Fairness policies**:
- `ROUND_ROBIN`: Equal poll share per lane per round.
- `WEIGHTED`: Proportional distribution per configurable lane weights.
- `PRIORITY`: Cancel lane drains first, then Timed, then Ready.

**Locality policies**:
- `COMPACT`: Legacy flat arena routing for constrained profiles and
  single-worker fallback.
- `WORKER_SHARDED`: Contiguous task-slot shards seed logical worker ownership
  while preserving generation-safe handles and replay-stable commit order.
- `NUMA_DOMAIN_SHARDED`: Explicit shard count for larger deployment domains;
  shard placement remains a resource-plane hint, not semantic behavior.

Cancel-streak limiting (default: 16) prevents starvation. If the cancel lane runs 16 consecutive polls without yielding, the scheduler forces a fairness yield to other lanes. Per-lane starvation detection reports when any lane goes unpolled for too many rounds.

The injector functions (`asx_inject_ready`, `asx_inject_cancel`, `asx_inject_timed`) are aliases for `asx_lane_assign(tid, lane)`. Nothing in the runtime calls them yet (the I/O driver and timer wheel do not route through them), and they are not safe to call from another thread.

Operator rule: treat `worker_count` as a capacity knob, not a semantic knob.
After changing worker count, locality mode, admission mode, queue backend, or
platform hooks, rerun `make parallel-parity` and
`rch exec -- make parallel-bench-json`; for release-facing claims also run
`rch exec -- make parallel-bench-gate` and
`rch exec -- make wave-c-acceptance-demo`. Preserve the emitted reports if the
change is used to justify a production-scale claim. The benchmark artifact
includes scheduler throughput, cancel latency, MPSC roundtrip throughput,
steal/commit/timed-wake telemetry, locality shard metadata, and observe-only
threshold status for worker counts 1, 2, 8, 32, and 64 where the active profile
supports them. The Wave C acceptance bundle adds the rerun command, profile
report, benchmark summary, incident evidence, and fail-closed unsupported-live
diagnostic in one artifact directory.

## Browser Developer Experience Diagnostics

A gated surface still reports a bare `ASX_E_PERMISSION_DENIED` (or is compiled out, see Profile Surface Gating). The browser diagnostic module lets a caller look up guidance for it: `asx_browser_dx_for_surface()` / `asx_browser_dx_lookup()` map each blocked surface to a DX (developer experience) class with a suggestion. Some of them:

| Blocked Surface | DX Class | Suggestion |
|---|---|---|
| Filesystem | `NATIVE_FS` | Use IndexedDB or channel-based I/O |
| Process spawn | `NATIVE_PROCESS` | Use Web Workers |
| OS signals | `NATIVE_SIGNAL` | Use the cancellation protocol |
| Native I/O (epoll/kqueue) | `NATIVE_IO` | Use timer wheel + channels |
| Blocking thread pool | `NATIVE_BLOCKING` | Use cooperative scheduling |

Server, gRPC, messaging, TLS, database and allocator-unseal have classes of their own. The diagnostic also checks allocator sealability and reports a surface availability matrix showing how many surfaces are available vs blocked in the current profile configuration.

## Tracing Integration Bridge

The tracing compatibility layer (`src/tracing_compat/`) exports `asx` trace-ring events, one line per event, to a sink you supply, for an external collector (there is no OpenTelemetry or journald integration in the tree):

```c
#include <asx/tracing_compat/tracing_compat.h>
#include <stdio.h>

/* Called once per event with one formatted line */
static void write_line(const char *json_line, void *user_data) {
    fprintf((FILE *)user_data, "%s\n", json_line);
}

/* Export every event in a runtime's trace ring, one line each */
asx_status export_trace(const asx_runtime *rt, FILE *out, uint32_t *exported) {
    return asx_tracing_compat_export_current(rt, write_line, out, exported);
}
```

Each event is formatted as one JSON line with `sequence`, `kind`, `entity` and `aux` fields, for example `{"sequence":7,"kind":"task_spawn","entity":"0x0000000000000024","aux":"0x0000000000000099"}`; `entity` and `aux` are hex strings.

## Structured Test Logging

Test programs that include `tests/test_log.h` before the harness (a handful of unit and invariant suites today; the rest log to stderr only) also emit machine-readable JSONL records. They append to `$ASX_TEST_LOG_DIR/<layer>-<suite>.jsonl` (default `build/test-logs`), and only if that directory exists:

```json
{"ts":"2026-03-18T06:30:00Z","run_id":"unit-20260318T063000Z","layer":"unit","suite":"core_cancel","test":"severity_monotone","status":"pass","event_index":7}
{"ts":"2026-03-18T06:30:00Z","run_id":"unit-20260318T063000Z","layer":"unit","suite":"core_cancel","test":"strengthen_equal","status":"fail","event_index":8,"error":{"file":"test_cancel.c","line":42,"assertion":"sev_a >= sev_b"}}
```

Summary records include aggregate metrics (count, passed, failed). Log files accumulate across runs (append mode, one file per layer and suite), so historical pass/fail rates are preserved; CI's `unit-invariant` job checks them with `tools/ci/validate_test_logs.sh --strict`.

## Documentation Suite

The top-level `docs/` directory holds the port's architecture, decision,
verification, and risk documents, among them:

| Category | Key Documents |
|---|---|
| **Semantic baseline** | `EXISTING_ASUPERSYNC_STRUCTURE.md` — authoritative lifecycle tables, cancellation protocol, budget algebra, channel semantics, timer ordering |
| **Parity tracking** | `FEATURE_PARITY.md` — semantic units with implementation/conformance status (last updated 2026-05-08, before the executed v2 conformance landed); `SCENARIO_DSL_V2.md` §6-7 — what Rust parity covers and the open C-side gaps; `REALITY_CHECK_AND_BRIDGE_PLAN.md` — the bridge program |
| **Architecture** | `PROPOSED_ANSI_C_ARCHITECTURE.md` — layering boundaries derived from semantics |
| **Decisions** | `OPEN_DECISIONS_ADR.md`, `OWNER_DECISION_LOG.md` — architecture decision records |
| **Safety** | `FORMAL_ASSURANCE_LADDER.md`, `GUARANTEE_SUBSTITUTION_MATRIX.md` — Rust-to-C safety mechanism mapping |
| **Profiles** | `HFT_PROFILE.md`, `AUTOMOTIVE_PROFILE.md`, `EMBEDDED_TARGET_PROFILES.md` — per-profile constraints |
| **Quality** | `QUALITY_GATES.md`, `TEST_COMPLETENESS_MATRIX.md` — gate definitions and coverage |
| **Risk** | `RISK_REGISTER.md`, `SEMANTIC_GAP_RISK_RANKING.md` — risk catalog and mitigation |
| **Deployment** | `DEPLOYMENT_HARDENING.md`, `OPENWRT_PACKAGING.md` — operational checklists |
| **Traceability** | `PLAN_EXECUTION_TRACEABILITY_INDEX.md` — machine-readable requirement-to-test mapping |

## CI Pipeline Architecture

The primary CI workflow (`.github/workflows/ci.yml`) runs <!-- fact:ci_jobs -->20<!-- /fact --> top-level jobs on
pushes and PRs:

| Job | Runs |
|-----|------|
| `check` | format, cppcheck, API docs and README facts (`lint-docs`), checkpoint coverage, anti-butchering proof block, static analysis, strict build, browser profile build and suites, bounded state-machine model check (a native program, not a model checker) |
| `unit-invariant` | unit, invariant and vignette suites; C conformance suites; ABI check; formal harnesses (natively compiled, see Formal Verification); the unit suite with every capacity macro raised 4x and built for each resource class; the resource-pressure gate |
| `e2e` | every e2e family (`tests/e2e/run_all.sh`, including HTTP on real sockets, browser, CLI and examples smoke), then the vertical lanes (HFT, automotive, continuity, router/market/fault bursts) |
| `conformance` | oracle schemas, fixture integrity, gate negative controls, recorded codec digests, and the Rust-captured fixtures executed in C and compared, the compare pass also running the kernel-state oracles (`CONFORMANCE_ORACLES`, `docs/LAB_ORACLE_CATALOG.md`) over each run's arenas |
| `profile-parity` | every v2 Rust fixture executed under eight host profiles, recorded legacy digests, and parallel-worker parity scenarios executed at worker counts 1, 2, 8 and 64 |
| `fuzz-parity` | fuzz smoke and artifact validation |
| `fuzz-rust-differential` | 200 generated scenarios (a fixed seed, so a regression gate) executed by asupersync's LabRuntime (`tools/twin_run`) and by the C runtime, which must match each one exactly; divergences are reduced by `twin_run minimize` and uploaded. The nightly workflow explores new seeds daily |
| `fuzz-metamorphic` | the metamorphic relations M1 to M4 (`make fuzz-metamorphic`) over scenarios `tools/twin_run` generates on the run, 10000 compared cases per relation at a fixed seed; a violation is reduced by ddmin to a minimal scenario (uploaded), and a stream that ended short of the cases (exit 2) fails the job, with a control step showing it does |
| `compiler-matrix` | GCC and Clang × CORE/POSIX/FREESTANDING/EMBEDDED_ROUTER, plus Clang 21 on CORE and POSIX; the POSIX legs also run the live unit suite and native I/O |
| `sanitizers` | the unit suite under ASan+UBSan (deterministic and live POSIX) and TSan (live POSIX) |
| `cross-qemu` | the unit suite and the Rust fixture replay, cross-compiled for mipsel, big-endian mips, armv7, aarch64 and riscv64 (Debian glibc, static) and run under QEMU user mode |
| `m32` | the unit suite and the Rust fixture replay on 32-bit x86 |
| `wasm32` | `make build-wasm32` (four freestanding wasm32 modules linked with wasm-ld) and `make test-wasm32-replay` (every v2 fixture under node on CORE, FREESTANDING and BROWSER, digest lines compared with the native runner's) |
| `baremetal-qemu` | `make test-baremetal-qemu`: the 331 fixtures of at most 16 KiB cross-built for FREESTANDING on Cortex-M4 (qemu mps2-an386) and EMBEDDED_ROUTER on RISC-V 32 (qemu virt) at resource classes 1 to 3, compiled in as arrays, replayed, and their semantic and projection digests compared with the host runner's (class 1 must differ exactly on the 18 listed fixtures its arenas are too small for); a planted one-byte corruption must be caught |
| `musl-qemu` | `make test-musl-qemu`: the library and the conformance runner built against musl 1.2.5 by `zig cc` for big-endian mips32r2 and aarch64 (EMBEDDED_ROUTER, classes 1 and 2), the same 331 fixtures replayed under qemu-user with digests equal to the host's (class 1 differing exactly on the 18 listed), a planted-corruption control, and a kernel-only static app (one region, task and channel, no interpreter) whose sections are the router footprint |
| `msvc` | the library and the unit suite built by MSVC (x64, `/W4 /WX /wd4100`, via CMake) and run with CTest, for CORE and WIN32 (deterministic builds) |
| `embedded-matrix` | router-class cross builds with size and layout rows (built, not run) |
| `size-report` | the release library and the kernel-only archive built for CORE and EMBEDDED_ROUTER, resource classes default and 1, each quickstart linked and the kernel archive's link closure checked; a build, link or closure failure fails the lane, the sizes are reported and not gated |
| `gcc-analyzer` | GCC 15.2 `-fanalyzer` over `src/` in CORE and POSIX live; every diagnostic is fixed or carries a reasoned waiver (`docs/STATIC_ANALYSIS_TRIAGE.md`) |
| `gate-scripts` | the integration tests and smoke lanes no other job runs: the fuzz gates' integration tests (counterexample replay, controls, minimizer pipeline, the harnesses under ASan+UBSan), the foundational contract evidence script, the combinator and actor-supervision harnesses, the POSIX adapter smoke, strict schema validation, the embedded portability proof, and the installer smoke |

None of the <!-- fact:ci_jobs -->20<!-- /fact --> jobs is marked `continue-on-error`, so a failure in any of
them fails the workflow. A nightly workflow (`nightly.yml`) runs the C fuzzer
for 100K iterations, Rust-vs-C differential fuzzing on a new seed each day,
the metamorphic relations over 250000 generated cases each (five shards of
50000, new seeds daily), the full e2e suite with the conformance and parity
gates, and strict fixture schema validation. The perf workflow (`perf.yml`,
pushes to `main`) runs the benchmarks and the SLO and size gates. The release
workflow is tag-triggered (`v*`) and is written to build `linux-x86_64` binary
and source bundles with SHA-256 checksums, provenance files and Sigstore
(cosign) signatures; it has not run, because no tag exists.

## Troubleshooting

### `ASX_E_RESOURCE_EXHAUSTED` during normal load

Your resource contract is too tight for the current workload.

Use `asx_inspect()`, `asx_doctor_run()`, or the console helpers in
`include/asx/console/console.h` to identify which gauge is saturated. Arena
limits are fixed at build time, not in the runtime config: rebuild with a
larger class (`make RESOURCE_CLASS=2` or `3`) or raise the specific
`ASX_MAX_*` / `*_CAPACITY` macro (see Capacity Macros).

### `profile-parity` fails between `core` and `embedded_router`

`make profile-parity` executes the Rust-captured v2 fixtures under eight host
profiles and also compares recorded legacy digests in `fixtures/rust_reference/`.
Inspect the failing lane to distinguish runtime drift from inconsistent legacy
records. To isolate executed router behavior, run `make conformance PROFILE=EMBEDDED_ROUTER`.

```bash
make profile-parity
```

### JSON and BIN outputs differ

`make codec-equivalence` executes the v2 Rust captures in both JSON and BIN
builds and compares recorded legacy digests. Inspect the failing lane to
identify runtime, trace-encoding or legacy-record differences. Fixture codec
round trips are checked by `make fixture-integrity` and `make test-conformance-c`.

```bash
make codec-equivalence
```

### Runtime init fails on missing platform hooks

Common with freestanding or custom embedded integration. `asx_runtime_init`
returns an error (it does not abort) when the hooks are incomplete: an
allocator (`malloc_fn` and `free_fn`) is always required; deterministic builds
need a logical clock and refuse unseeded entropy (`ASX_E_DETERMINISM_VIOLATION`);
live builds need a wall clock. The log hook is optional.

Provide the required hook families through `asx_runtime_hooks`,
`asx_runtime_builder_set_*_hooks()`, or the freestanding patterns exercised in
`tests/vignettes/vignette_hooks.c`.

### Runtime init returns `ASX_E_INVALID_STATE`

Another runtime object is still initialized and this build cannot host a
second one: `ASX_MAX_RUNTIMES` is 1 (the default), or the second runtime has no
storage block of its own, its hooks, io backend or cancel chain limits differ
from the live runtime's (they are process-wide), or a process-wide subsystem
(channels, synchronization tables, actors, the lab, an adapter) already holds
state. `asx_runtime_last_refusal_reason()` names which. The call refuses and
changes nothing. Shut the live runtime down first (`asx_runtime_shutdown`;
tests may use `asx_runtime_reset(&rt)`). Initializing the live runtime object
itself again also returns `ASX_E_INVALID_STATE`, preserving its active work and
hooks.

### Non-deterministic replay mismatch

Determinism can be broken by non-seeded entropy or profile mismatch.

Ensure `ASX_DETERMINISTIC=1`, keep `PROFILE`/`CODEC` aligned across runs, and
re-run the replay/conformance-focused suites (`make conformance`,
`make profile-parity`, `tests/unit/runtime/test_replay.c`).

### Circuit breaker stuck in OPEN state

The breaker tripped due to failure threshold exceeded. Transition to half-open for probing, or reset.

```c
#include <asx/asx.h>

/* Move an OPEN breaker to HALF_OPEN to probe recovery; once
 * config.success_threshold probes record success it closes again. */
asx_status probe_recovery(asx_circuit_breaker *cb) {
    return asx_breaker_half_open(cb);
}
```

### Deadline monitor reports unexpected misses

Check whether `asx_deadline_monitor_check()` is being called frequently enough in your poll loop. Misses are only detected when `check()` evaluates pending deadlines against the current time.

## Limitations

- `asx` is intentionally strict: undefined behavior in callers (invalid pointers, lifetime misuse outside API contract) is not masked. Ghost monitors (`ASX_DEBUG_GHOST`) catch some protocol misuse in debug builds; they do not detect memory errors.
- One thread runs every task: whichever thread calls the scheduler. The only
  other threads are the POSIX blocking pool's workers (`ASX_POSIX_BLOCKING_WORKERS`,
  default 4) in live POSIX builds; they run `asx_spawn_blocking` jobs such as
  DNS lookups and wake tasks through the lock-protected waker arena.
  Deterministic builds run blocking jobs inline. Call the rest of the API from
  the scheduler thread.
- `ASX_PROFILE_PARALLEL` runs its logical worker lanes on the calling thread;
  nothing executes lanes on multiple cores yet (`native_live_enabled` is
  always 0). Its parity gates, atomics/lock-free litmus coverage and
  large-swarm e2e lanes cover that logical model. Concurrent execution would
  have to preserve the deterministic commit order and pass the parallel gates
  first.
- Native I/O ships only in live builds of the POSIX profile: an epoll reactor on Linux with a poll(2) fallback elsewhere (only Linux runs in CI), a pthread blocking pool, sockets, files, processes and signals. There is no kqueue, IOCP or io_uring backend (`ASX_IO_BACKEND_IO_URING` is refused with `ASX_E_PERMISSION_DENIED`). The other profiles, EMBEDDED_ROUTER, HFT and AUTOMOTIVE included, compile the native backends out: their net, fs, process and signal surfaces use the in-memory backends, and their reactor is the ghost reactor unless you install reactor hooks of your own.
- WIN32 builds and passes its unit suite under MSVC in CI (deterministic builds), but has no native I/O: no sockets, no IOCP reactor (the reactor is a timed sleep), no blocking pool. See the win32 row of `docs/DEFERRED_STUBS_REGISTER.md` (`bd-v12u.3`).
- TLS needs a provider, and none is built in. The core carries no cryptography: `asx_tls_connect` and `asx_tls_accept` refuse a configuration that names no `asx_tls_provider` (`ASX_E_HOOK_MISSING`), so nothing is sent in the clear under the name of TLS by default. The one provider in the tree, `asx_tls_null_provider()`, is a plaintext passthrough for tests and simulations: it performs no handshake, authenticates no peer and encrypts nothing, and a caller must select it with `asx_tls_config_set_provider`. A real TLS stack plugs in through the provider callbacks (handshake, read, write, shutdown, peer certificate); no such adapter ships yet (`bd-9kll.17.2`). Nothing else in the tree opens a TLS stream: the HTTP server and client speak plain TCP.
- The database, QUIC, gRPC, messaging, distributed, transport and remote surfaces (`src/net/db.c`, `quic.c`, `grpc.c`, `messaging.c`, `distributed.c`, `src/transport/`, `src/remote/`) are deterministic in-memory models (DEC-010), listed under "Lab Models". They open no socket and speak no wire protocol: a database statement is refused (the model implements none), a QUIC connect stays in `HANDSHAKE` until an in-process accept pairs it, and a gRPC channel is a link between structures in the same process. A successful status means the model accepted the call, not that anything reached a database, broker or peer. Use them as test doubles for the API shapes, not as clients.
- WebAssembly runs the conformance fixtures, not an application. `make build-wasm32` compiles the library for `wasm32` with clang `-ffreestanding` under the strict warning set and links four modules with `wasm-ld`, `build/wasm32/{core,freestanding,browser,browser-minimal}/asx.wasm`, each about 0.9 to 1.0 MB with every function exported and no imports. There is no sysroot: the lane supplies exactly the C library functions the library calls from `tools/wasm/wasm32_libc.c` (string and memory functions, `snprintf`, `sscanf` with `%[`, `strtoul`, `strtoull`, `tolower`, and `malloc`, `realloc` and `free` over the static arena; `getenv` finds nothing), and `src/cli` and `src/console` are left out. `make test-wasm32-replay` runs every v2 fixture under node (V8) on CORE, FREESTANDING and BROWSER with the R3 arenas, and requires each fixture's semantic digest and projection digest to equal the x86_64 CORE runner's (`asx-conformance replay`); the two fixtures that require an unbounded queue are skipped on FREESTANDING and BROWSER, as `asx-conformance compare` skips them (DEC-008). BROWSER minimal has no lab and is link-validated only. The replay needs node 20 or later and is a CI job (`wasm32`). There are no JavaScript bindings: the replay entry exchanges fixture bytes and a result line through linear memory, and wasm32 has no live clock, socket or file: the scenarios run on the lab's virtual time. `tools/ci/wasm32_oracle_probe.sh` (`docs/WASM32_ORACLE_EVALUATION.md`) predates the lane and CI does not run it.
- Rust parity covers what the DSL v2 scenarios can express (see `make conformance`). Networking, files, processes, HTTP and live builds are not compared with Rust, and `docs/SCENARIO_DSL_V2.md` §7 lists the open C-side gaps.
- Deterministic guarantees assume matching scenario, profile, seed, and compatible runtime version.
- The footprint targets are not met. On the build host the CORE kernel-only archive is 688 KiB of flash against a 64 KiB target (128 KiB hard), and a class changes the arenas, not the code (see "Measured footprint"). Nothing has been measured on a device.
- Binary codec schema compatibility follows explicit versioning; cross-major interoperability is not guaranteed without migration tooling.

## FAQ

### Is this a rewrite or a semantic port?

Semantic port. The C implementation is not transliterated Rust; it preserves behavior contracts through explicit state machines, parity fixtures, and replay checks. The public API is idiomatic C, not Rust-shaped.

### Does embedded mode remove features?

Not the kernel. Embedded profiles and resource classes change operational envelopes (limits/defaults), not kernel semantics: `R1` on a router runs the same combinators, cancellation protocol, and obligation tracking as `R3` on a server. The executed evidence is that the Rust-captured fixtures pass in an EMBEDDED_ROUTER build on five ISAs under QEMU, and that the resource-pressure gate gets the same digests from CORE/R3 and EMBEDDED_ROUTER/R1 lanes. What an embedded build does lack today is native OS I/O, which only the POSIX profile compiles in (see Limitations).

### Why both JSON and binary codecs?

JSON is ideal for diagnostics, debugging, and diffing; binary is the compact encoding. Both encode the same canonical fixture model. The C codec round trips are checked by `make fixture-integrity` and `make test-conformance-c`; `make codec-equivalence` also executes the Rust captures in JSON and BIN builds. Those builds still consume JSON scenarios; binary v2 scenario transport remains open (`bd-9kll.2.9`).

### Can I run this on cheap routers?

The kernel, yes. `ASX_PROFILE_EMBEDDED_ROUTER` plus `R1/R2` resource classes target OpenWrt/BusyBox-class systems, but that profile has no native socket, file, process or signal backend yet (only PROFILE=POSIX compiles them). CI cross-compiles the whole unit suite and the Rust fixture replay for mipsel, big-endian mips, armv7, aarch64 and riscv64 and runs both under QEMU user mode (Debian glibc cross compilers, static). No real device runs in CI, and the OpenWrt musl toolchains are used only when present.

### How do I validate parity against Rust asupersync?

Two ways, both blocking in CI:

- `make conformance` runs every Rust-captured scenario in
  `fixtures/rust_reference_v2/` through the C runtime and compares trace,
  snapshot, observations and dispatch order exactly (see Conformance Fixture
  Format).
- `make fuzz-differential FUZZ_V2_SEED=<n> FUZZ_V2_COUNT=<k>` generates
  scenarios, runs them live in asupersync's LabRuntime through
  `tools/twin_run` (needs the pinned Rust toolchain) and in C, and compares
  each one. CI runs seed 9 with 200 scenarios on every push; the nightly job
  tries a new seed.

Both cover what the scenario language can express (`docs/SCENARIO_DSL_V2.md`
§6 lists what it cannot, §7 the open C-side gaps). `make fuzz-smoke` is
different: it checks C self-determinism and crashes only, with no Rust comparison.

### Is deterministic mode slower?

It has not been benchmarked against live builds here, and the two differ in more than speed: deterministic builds use a logical clock, a seeded PRNG, the in-memory I/O backends and inline blocking jobs. In exchange you gain reproducibility and easier debugging. `make bench` measures a given build, and the HFT instrumentation module can record latencies your application measures.

### Can I embed this as a library without the CLI?

Yes. The C API is first-class: <!-- fact:api_declarations -->2,254<!-- /fact --> exported `ASX_API` declarations across <!-- fact:header_families -->38<!-- /fact -->
public header families in the current `include/asx/` tree, and one umbrella
`#include <asx/asx.h>`. The repository is library-first: `make install`
installs only `libasx.a` and the headers. The `asx` CLI (`version`, `info`,
`doctor`, `replay`) is an in-tree convenience binary built separately by
`make cli` (`build/bin/asx`) and is never installed.

### How big is the compiled library?

The x86_64 CORE release archive measured **1,595,190 bytes** at `841946a7`, exceeding
the unchanged 1,250,000-byte archive limit in
[hosted run 38220166433](https://github.com/Dicklesworthstone/asupersync_ansi_c/actions/runs/38220166433).
That is the complete static archive; a linked application's footprint depends on the
objects it uses. The perf workflow checks archive, `.text`, `.data`, `.bss` and cold-start
budgets on every push to `main`; run `make size-gate` for your own build. What a
kernel-only application pays is measured by `make size-report` (see "Measured footprint"):
at `771d46c` the CORE kernel-only archive is 688 KiB of flash and the linked quickstart
429 KiB, against the plan's 64 KiB target (128 KiB hard), so that target is not met
(`docs/REALITY_CHECK_AND_BRIDGE_PLAN.md`, V31). RAM use per resource class has been
measured on the build host only, not on a device.

### What about thread safety?

All tasks run on one thread, the one that calls the scheduler, and most of the
API expects to be called from it. The cross-thread paths are narrow: in live
POSIX builds the blocking pool's worker threads run `asx_spawn_blocking` jobs
and signal completion through the lock-protected waker arena, which wakes a
scheduler blocked in the reactor through its self-pipe; CI runs the live unit
suite under TSan. `ASX_PROFILE_PARALLEL` adds a logical-worker scheduler and
atomic/lock-free building blocks (checked by single-threaded litmus tests),
but its lanes also run on the calling thread. Any future multi-threaded
execution must preserve the same semantic digest as the single-worker lane.

### What formal verification is included?

Exhaustive state-machine checks for task, region and obligation transitions (written to be CBMC-compatible, but compiled and run natively; nothing invokes CBMC), algebraic property tests for the budget and outcome lattices and cancel monotonicity over fixed sample sets, and single-threaded litmus checks of the atomics and lock-free building blocks. Run `make formal-check` to execute them all.

### Why not just use `setjmp`/`longjmp` for async?

`setjmp`/`longjmp` gives you stackful coroutines but destroys determinism (stack layout varies by compiler/platform), makes cancellation cleanup fragile (no destructor-like guarantees), and is invisible to static analysis. `asx` uses explicit poll-based state machines (`ASX_CO_BEGIN`/`ASX_CO_YIELD`/`ASX_CO_END` protothread macros) that compile to switch statements. Every state transition is visible, auditable, and deterministically replayable.

### How does the HFT instrumentation work?

The HFT instrumentation module (`include/asx/runtime/hft_instrument.h`, compiled into every profile) provides three instruments. The runtime does not feed them: the application records its samples (e.g. `asx_hft_record_poll_latency`).
- **Latency histogram**: 16 fixed-boundary log2 bins covering [0, 32768) nanoseconds. No floating point; bin index is `floor(log2(sample + 1))`. Records min, max, sum, and per-bin counts for O(1) percentile approximation.
- **Jitter tracker**: Streaming mean absolute deviation (MAD) computed from histogram bin midpoints. Recomputed every N samples (configurable) to bound overhead.
- **Overload policy**: Deterministic admission decisions with three modes: reject (hard fail), shed-oldest (reports how many of the oldest tasks to shed; the caller sheds them), and backpressure (return WOULD_BLOCK). The decision is a pure function of the policy (mode, threshold, shed cap), the load and the capacity, making overload behavior replayable.

A metric gate evaluates pass/fail against configurable p99, p99.9, p99.99, and jitter thresholds for CI integration.

### How does the automotive instrumentation work?

The automotive instrumentation module (`include/asx/runtime/automotive_instrument.h`, compiled into every profile) provides four instruments. As with HFT, the application feeds them (`asx_auto_record_deadline`, `asx_auto_record_checkpoint`, `asx_auto_audit_record`); `asx_health_evaluate()` reads the global deadline tracker and watchdog:
- **Deadline tracker**: Records hit/miss per deadline evaluation. Computes miss rate as percentage * 100 (e.g., 250 = 2.5%). Tracks worst and best margins in nanoseconds (signed: negative = miss).
- **Watchdog monitor**: Tracks intervals between checkpoint calls. Violations recorded when interval exceeds `watchdog_period_ns`. Clock reversals are clamped to zero interval to prevent fabricated violations.
- **Degraded-mode audit ring**: Bounded 64-entry ring of safety-critical events (region poison, forced cancel, deadline miss, watchdog violation, degraded-mode enter/exit) with monotonic sequence numbers.
- **Compliance gate**: Evaluates pass/fail against configurable deadline miss rate, max watchdog violations, and minimum checkpoint count. Returns a violation bitmask for CI integration.

### What's the codec equivalence system?

Codec equivalence checks that the JSON and binary encodings of the same fixture carry identical semantic content. The `asx_codec_fixture_semantic_eq()` function compares fixtures field-by-field, excluding the codec identifier itself. Mismatches are reported by field name, up to 16 per comparison (`ASX_EQUIV_MAX_DIFFS`).

Each fixture also carries provenance metadata: the Rust baseline commit hash, toolchain hash, and Cargo.lock SHA-256. For the v2 fixtures, which `tools/twin_run` writes from asupersync's LabRuntime, that traces a parity failure back to the exact Rust build that produced the fixture; the older `fixtures/rust_reference/` corpus was not captured that way (see Conformance Fixture Format).

### What makes the symbol registry useful?

Symbols are interned 16-bit IDs mapped to string names in a static 256-entry table, searched linearly by `strcmp` at registration and name lookup; the name pointer is stored, not copied, so it must outlive the registry. They provide a shared namespace for metrics, events, capabilities, and payloads across subsystems: once registered, code compares IDs instead of strings.

Symbol sets use a 256-bit bitfield for O(1) membership testing, union, intersection, and subset operations. Typed symbols pair a symbol ID with type metadata (kind, size, alignment) and reject mismatched re-registrations: if "request_latency" is registered as U64, attempting to re-register it as F64 returns `ASX_E_INVALID_STATE`. Typed values wrap a symbol + payload pointer with equality testing via `memcmp`.

## About Contributions

*About Contributions:* Please don't take this the wrong way, but I do not accept outside contributions for any of my projects. I simply don't have the mental bandwidth to review anything, and it's my name on the thing, so I'm responsible for any problems it causes; thus, the risk-reward is highly asymmetric from my perspective. I'd also have to worry about other "stakeholders," which seems unwise for tools I mostly make for myself for free. Feel free to submit issues, and even PRs if you want to illustrate a proposed fix, but know I won't merge them directly. Instead, I'll have Claude or Codex review submissions via `gh` and independently decide whether and how to address them. Bug reports in particular are welcome. Sorry if this offends, but I want to avoid wasted time and hurt feelings. I understand this isn't in sync with the prevailing open-source ethos that seeks community contributions, but it's the only way I can move at this velocity and keep my sanity.

## License

MIT License (with OpenAI/Anthropic Rider). See `LICENSE`.
