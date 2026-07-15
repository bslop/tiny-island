#!/bin/sh
# Cross-build the Jaguar executable (build/jaguar/ti.cof) with the
# system m68k-linux-gnu toolchain.
set -e
cd "$(dirname "$0")"
make -C jaguar
echo "Built build/jaguar/ti.cof"
