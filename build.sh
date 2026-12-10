#!/bin/sh
# SPDX-License-Identifier: MPL-2.0
# Build DJ-FM 1500 with fm1-base (base/, a git submodule), after putting patches/ on felucca-bsp (base/bsp)
# and patches/base/ on fm1-base.
#   ./build.sh [--release X.Y] [--host | --web]
set -e
cd "$(dirname "$0")"
export JIELI_TOOLCHAIN="${JIELI_TOOLCHAIN:-$HOME/.jieli/toolchain}"
export AC79_SDK="${AC79_SDK:-$HOME/fw-AC79_AIoT_SDK}"
export PYTHONPATH="$PWD/tools/pyshim${PYTHONPATH:+:$PYTHONPATH}"
export PATH="$HOME/.local/bin:$PATH"
PY="${PYTHON:-python3}"
[ -f base/tools/build.py ] || { echo "build.sh: no fm1-base in base/ (git submodule update --init --recursive)"; exit 1; }
for p in patches/*.patch; do              # (once: a patch already in is left as it is)
    [ -f "$p" ] || continue
    if git -C base/bsp apply --reverse --check "../../$p" 2>/dev/null; then :
    elif git -C base/bsp apply --check "../../$p"; then git -C base/bsp apply "../../$p"; echo "build.sh: $p applied"
    else echo "build.sh: $p does not apply to base/bsp"; exit 1; fi
done
for p in patches/base/*.patch; do         # fm1-base's own (base/): the same, once
    [ -f "$p" ] || continue
    if git -C base apply --reverse --check "../$p" 2>/dev/null; then :
    elif git -C base apply --check "../$p"; then git -C base apply "../$p"; echo "build.sh: $p applied"
    else echo "build.sh: $p does not apply to base"; exit 1; fi
done
exec "$PY" base/tools/build.py app "$@"
