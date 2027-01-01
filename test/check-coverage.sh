#!/bin/bash

set -euo pipefail

tracefile="${1:?usage: check-coverage.sh <lcov-info-file> [minimum-percent]}"
minimum="${2:-85}"

if [ ! -s "$tracefile" ]; then
    echo "Coverage tracefile is missing or empty: $tracefile" >&2
    exit 1
fi

if ! awk -v minimum="$minimum" -F: '
    /^[[:space:]]*lines\.+:/ {
        value = $2
        sub(/%.*/, "", value)
        gsub(/[[:space:]]/, "", value)
        printf "Line coverage: %s%% (minimum: %s%%)\n", value, minimum
        if ((value + 0) + 0.0001 < (minimum + 0)) {
            exit 1
        }
        found = 1
        exit 0
    }
    END {
        if (!found) {
            print "Unable to determine line coverage from lcov output" > "/dev/stderr"
            exit 1
        }
    }
' < <(lcov --summary "$tracefile" --rc branch_coverage=1 2>&1); then
    exit 1
fi
