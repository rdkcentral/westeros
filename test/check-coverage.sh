#!/bin/bash

set -euo pipefail

tracefile="${1:?usage: check-coverage.sh <lcov-info-file> [minimum-percent]}"
minimum="${2:-85}"

if [ ! -s "$tracefile" ]; then
    echo "Coverage tracefile is missing or empty: $tracefile" >&2
    exit 1
fi

if ! [[ "$minimum" =~ ^[0-9]+([.][0-9]+)?$ ]] ||
   ! awk -v minimum="$minimum" 'BEGIN { exit (minimum > 100) }'; then
    echo "Invalid minimum coverage percentage: $minimum" >&2
    exit 1
fi

summary="$(lcov --summary "$tracefile" --rc branch_coverage=1)"
awk -v minimum="$minimum" -F: '
    /^[[:space:]]*lines\.+:/ {
        counts = $2
        sub(/^.*\(/, "", counts)
        sub(/\).*$/, "", counts)
        sub(/[[:space:]]+$/, "", counts)
        if (split(counts, fields, /[[:space:]]+/) != 4 ||
            fields[1] !~ /^[0-9]+$/ || fields[2] != "of" ||
            fields[3] !~ /^[0-9]+$/ || fields[4] != "lines") {
            next
        }
        covered = fields[1] + 0
        total = fields[3] + 0
        if (total <= 0 || covered > total) next
        found = 1
    }
    END {
        if (!found) {
            print "Unable to determine line coverage from lcov output" > "/dev/stderr"
            exit 1
        }
        printf "Line coverage: %.4f%% (%d of %d lines; minimum: %s%%)\n", \
            100 * covered / total, covered, total, minimum
        if (100 * covered < minimum * total) {
            print "Line coverage is below the required minimum" > "/dev/stderr"
            exit 1
        }
    }
' <<< "$summary"
