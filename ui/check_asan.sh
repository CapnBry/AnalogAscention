#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Run ui_test once more under AddressSanitizer + UndefinedBehaviorSanitizer (x86-64, -O1).
set -e -o pipefail
cd "$(dirname "$0")"
mkdir -p build/out_asan
gcc -std=c11 -O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-omit-frame-pointer \
    -o build/ui_test_asan ui_test.c ui.c ui_draw.c osd.c settings.c chan.c stbtt_impl.c -lm
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 ./build/ui_test_asan build/out_asan test_ref_hashes.txt | grep -E "FAIL|checks|ERROR|runtime error" || true
echo "exit ${PIPESTATUS[0]}"
