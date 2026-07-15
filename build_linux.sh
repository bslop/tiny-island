#!/bin/sh
# Build the Linux engine + headless render gate.
#   ./build_linux.sh        build + gate
#   ./build_linux.sh run    build + gate + play
set -e
cd "$(dirname "$0")"

make -C linux
build/linux/preview

if [ "$1" = "run" ]; then
    exec build/linux/ti "$@"
fi
