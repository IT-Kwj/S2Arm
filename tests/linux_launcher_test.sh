#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Linux launcher backend unit tests: Darling shim, Metal toolchain layout, env inventory.
set -euo pipefail
R=$(cd "$(dirname "$0")/.." && pwd)
PY=${S2A_PYTHON:-${S2A_PY:-python3}}
cd "$R"
"$PY" -m unittest discover -s pack/metal/tests -v
"$PY" -m unittest discover -s pack/orch/tests -v
"$PY" -m unittest pack/jobs/tests/test_linuxenv.py -v
"$PY" -m unittest pack/jobs/tests/test_linux_host.py -v
