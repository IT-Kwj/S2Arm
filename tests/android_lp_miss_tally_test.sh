#!/usr/bin/env bash
# 门禁只看：android/native/gfx_plat/lp_miss_tally.h android/tests/lp_miss_tally_test.c
set -euo pipefail
cd "$(dirname "$0")/.." || exit 1
t=$(mktemp -d) || exit 1; trap 'rm -rf "${t}"' EXIT
"${CC:-cc}" -std=c11 -Wall -Werror -O1 -pthread -o "${t}/lp_miss_tally_test" android/tests/lp_miss_tally_test.c
"${t}/lp_miss_tally_test"
