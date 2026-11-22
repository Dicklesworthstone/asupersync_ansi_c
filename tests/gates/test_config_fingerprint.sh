#!/usr/bin/env bash
# test_config_fingerprint.sh — negative and positive controls for
# test-config-fingerprint across supported one- and two-runtime builds
# (GitHub issue #5).
#
# Verifies that:
#   - 1-runtime build (default ASX_MAX_RUNTIMES=1u): matched consumer passes,
#     mismatched ASX_MAX_RUNTIMES consumer (2u) is rejected with all creation-path
#     and canary checks passing, and a matched consumer fails --expect-mismatch.
#   - 2-runtime build (ASX_MAX_RUNTIMES=2u): matched consumer passes,
#     mismatched ASX_MAX_RUNTIMES consumer (1u) is rejected with all creation-path
#     and canary checks passing, and a matched consumer fails --expect-mismatch.
#
# Scratch outputs live under build/test-gates/<run_id>/; nothing is deleted.
# SPDX-License-Identifier: MIT
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
RUN_ID="config-fingerprint-$(date -u +%Y%m%dT%H%M%SZ)-$$"
WORK="$REPO_ROOT/build/test-gates/$RUN_ID"
LOG_DIR="$REPO_ROOT/build/test-logs"
LOG="$LOG_DIR/gates.jsonl"
mkdir -p "$WORK" "$LOG_DIR"

failures=0

log_case() {
    printf '{"ts":"%s","run_id":"%s","layer":"gates","suite":"config_fingerprint","test":"%s","expected":"%s","observed":"%s","status":"%s","detail":"%s"}\n' \
        "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$RUN_ID" "$1" "$2" "$3" "$4" "$5" >>"$LOG"
}

check_runtime_count() {
    local count="$1"
    local expect_other="$2"
    local bdir="$WORK/rt${count}"
    local cc_bin="${CC:-cc}"
    local out rc shim lib host_obj other_bin

    out="$(make --no-print-directory -C "$REPO_ROOT" -j2 \
        BUILD_DIR="$bdir" CFLAGS="-DASX_MAX_RUNTIMES=${count}u" \
        test-abi-shim 2>&1)"
    rc=$?
    printf '%s\n' "$out" >"$WORK/rt${count}-abi-shim.log"
    if [ "$rc" -ne 0 ]; then
        echo "  FAIL: rt${count}_matched_consumer (exit${rc}; log $WORK/rt${count}-abi-shim.log)"
        log_case "rt${count}_matched_consumer" "exit0" "exit${rc}" "fail" "$WORK/rt${count}-abi-shim.log"
        failures=$((failures + 1))
        return
    fi
    echo "  PASS: rt${count}_matched_consumer (exit0)"
    log_case "rt${count}_matched_consumer" "exit0" "exit0" "pass" "$WORK/rt${count}-abi-shim.log"

    shim="$bdir/tests/abi/consumer_shim"
    lib="$bdir/lib/libasx.a"
    host_obj="$bdir/tests/abi/matched_host.o"

    # Verify --max-runtimes reports the library's actual runtime count.
    local reported
    reported="$("$shim" --max-runtimes 2>/dev/null || true)"
    if [ "$reported" != "$count" ]; then
        echo "  FAIL: rt${count}_reports_max_runtimes (got '$reported', expected '$count')"
        log_case "rt${count}_reports_max_runtimes" "$count" "$reported" "fail" "$shim"
        failures=$((failures + 1))
    else
        echo "  PASS: rt${count}_reports_max_runtimes ($reported)"
        log_case "rt${count}_reports_max_runtimes" "$count" "$reported" "pass" "$shim"
    fi

    # Negative control: a matched consumer MUST fail --expect-mismatch so the
    # harness cannot silently pass when library and consumer agree.
    out="$("$shim" --expect-mismatch 2>&1)"
    rc=$?
    printf '%s\n' "$out" >"$WORK/rt${count}-matched-as-mismatch.log"
    if [ "$rc" -eq 0 ]; then
        echo "  FAIL: rt${count}_matched_rejected_by_expect_mismatch (unexpected exit0)"
        log_case "rt${count}_matched_rejected_by_expect_mismatch" "nonzero" "exit0" "fail" "$WORK/rt${count}-matched-as-mismatch.log"
        failures=$((failures + 1))
    else
        echo "  PASS: rt${count}_matched_rejected_by_expect_mismatch (exit${rc})"
        log_case "rt${count}_matched_rejected_by_expect_mismatch" "nonzero" "exit${rc}" "pass" "$WORK/rt${count}-matched-as-mismatch.log"
    fi

    # Genuine mismatch control: compile consumer with expect_other != count
    # and require every creation path and canary check to pass --expect-mismatch.
    local -a surf_flags=(
        "-DASX_ABI_LIBRARY_HAS_APP=$("$shim" --app-available)"
        "-DASX_ABI_LIBRARY_HAS_LAB=$("$shim" --lab-available)"
    )
    other_bin="$bdir/tests/abi/mismatch-ASX_MAX_RUNTIMES-${expect_other}"
    out="$("$cc_bin" -std=c99 -Wall -Wextra -Wpedantic -Werror -Wno-unused-parameter \
        -O0 -g -DASX_DEBUG=1 -I"$REPO_ROOT/include" \
        -DASX_PROFILE_CORE -DASX_CODEC_JSON -DASX_DETERMINISTIC=1 \
        -DASX_MAX_RUNTIMES="${count}u" "${surf_flags[@]}" \
        -UASX_MAX_RUNTIMES -DASX_MAX_RUNTIMES="${expect_other}u" \
        -o "$other_bin" "$REPO_ROOT/tests/abi/consumer_shim.c" "$host_obj" "$lib" 2>&1)"
    rc=$?
    if [ "$rc" -eq 0 ]; then
        out="$("$other_bin" --expect-mismatch 2>&1)"
        rc=$?
    fi
    printf '%s\n' "$out" >"$WORK/rt${count}-mismatch-${expect_other}.log"
    if [ "$rc" -ne 0 ]; then
        echo "  FAIL: rt${count}_mismatch_against_${expect_other} (exit${rc}; log $WORK/rt${count}-mismatch-${expect_other}.log)"
        log_case "rt${count}_mismatch_against_${expect_other}" "exit0" "exit${rc}" "fail" "$WORK/rt${count}-mismatch-${expect_other}.log"
        failures=$((failures + 1))
    else
        echo "  PASS: rt${count}_mismatch_against_${expect_other} (exit0)"
        log_case "rt${count}_mismatch_against_${expect_other}" "exit0" "exit0" "pass" "$WORK/rt${count}-mismatch-${expect_other}.log"
    fi
}

echo "=== test_config_fingerprint ($RUN_ID) ==="
check_runtime_count 1 2
check_runtime_count 2 1

if [ "$failures" -gt 0 ]; then
    echo "test_config_fingerprint: FAIL ($failures case(s) failed)" >&2
    exit 1
fi
echo "test_config_fingerprint: PASS (one- and two-runtime positive and negative controls)"
exit 0
