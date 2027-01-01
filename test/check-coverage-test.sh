#!/bin/bash
set -euo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
tracefile="$(mktemp)"
trap 'rm -f "$tracefile"' EXIT
printf 'TN:\n' > "$tracefile"

lcov() {
    printf '%s\n' "$LCOV_SUMMARY"
    return "$LCOV_STATUS"
}
export -f lcov
export LCOV_SUMMARY LCOV_STATUS

check() {
    local name="$1" expected="$2" summary="$3" minimum="$4" tool_status="${5:-0}"
    local output status
    LCOV_SUMMARY="$summary"
    LCOV_STATUS="$tool_status"
    if output="$(bash "$script_dir/check-coverage.sh" "$tracefile" "$minimum" 2>&1)"; then
        status=0
    else
        status=$?
    fi
    if [ "$status" -ne "$expected" ]; then
        printf 'FAIL: %s (status %s, expected %s)\n%s\n' "$name" "$status" "$expected" "$output" >&2
        exit 1
    fi
    if [[ "$name" == "below threshold" ]]; then
        [[ "$output" == *"below the required minimum"* ]]
        [[ "$output" != *"Unable to determine"* ]]
    fi
    printf 'PASS: %s\n' "$name"
}

check "below threshold" 1 '  lines......: 84.9% (849 of 1000 lines)' 85
check "exact threshold" 0 '  lines......: 85.0% (850 of 1000 lines)' 85
check "rounded up below threshold" 1 '  lines......: 85.0% (8496 of 10000 lines)' 85
check "above threshold" 0 '  lines......: 90.0% (900 of 1000 lines)' 85
check "decimal threshold" 1 '  lines......: 85.0% (850 of 1000 lines)' 85.01
check "no measured lines" 1 '  lines......: 0.0% (0 of 0 lines)' 85
check "missing line summary" 1 'Summary coverage rate:' 85
check "malformed counts" 1 '  lines......: 90.0% (bad of 100 lines)' 85
check "lcov error after summary" 2 '  lines......: 90.0% (900 of 1000 lines)' 85 2
check "invalid minimum" 1 '  lines......: 90.0% (900 of 1000 lines)' invalid
check "out of range minimum" 1 '  lines......: 90.0% (900 of 1000 lines)' 101

: > "$tracefile"
check "empty tracefile" 1 '  lines......: 90.0% (900 of 1000 lines)' 85
