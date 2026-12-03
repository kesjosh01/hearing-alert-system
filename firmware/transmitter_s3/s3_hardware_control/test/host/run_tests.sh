#!/usr/bin/env bash
# Build and run the alert-LED pattern host tests with the system C compiler.
# Usage (from anywhere): bash firmware/transmitter_s3/s3_hardware_control/test/host/run_tests.sh
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
main="$(cd "$here/../../main" && pwd)"
out="${TMPDIR:-/tmp}/ha_led_host_tests.$$"
trap 'rm -f "$out"' EXIT
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -Wconversion -Wno-sign-conversion \
    -fsanitize=address,undefined -g -O1 \
    -I"$main" "$main/led_pattern.c" "$here/test_led_pattern.c" -lm -o "$out"
"$out" "$@"
