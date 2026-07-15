#!/usr/bin/env bash
# build.sh [output folder]
#
# Build the complete Tiny Island GameDrive payload.  The only thing you need
# installed is Docker - the entire Jaguar toolchain lives inside the container.
#
#   ./build.sh
#   ./build.sh ~/Desktop/TinyIsland
#
# Everything is built locally inside the container; the finished GameDrive files
# land in the output folder (default ./TinyIsland-Jaguar).  Copy them to the
# root of your RetroHQ GameDrive SD card and boot TINYISLE.COF.  Works on Linux,
# macOS, and Windows (run it inside WSL2 or Git Bash with Docker Desktop up).
set -euo pipefail

OUT="${1:-./TinyIsland-Jaguar}"

if ! command -v docker >/dev/null 2>&1; then
    echo "error: Docker is required but not found."
    echo "       Install Docker Desktop (Windows/macOS) or Docker Engine (Linux):"
    echo "       https://docs.docker.com/get-docker/"
    exit 1
fi

here="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$OUT"; OUT_ABS="$(cd "$OUT" && pwd)"

echo "==> Preparing the build image (first run builds the toolchain; later runs are instant)…"
docker build -t tiny-island "$here"

echo "==> Building the GameDrive files…"
# MSYS_NO_PATHCONV keeps Git Bash on Windows from rewriting the /out path.
MSYS_NO_PATHCONV=1 docker run --rm \
    -v "$OUT_ABS:/out" \
    -e OUT_UID="$(id -u 2>/dev/null || echo 0)" -e OUT_GID="$(id -g 2>/dev/null || echo 0)" \
    tiny-island

echo
echo "Done!  Copy EVERY file below to the ROOT of your GameDrive SD card, then boot TINYISLE.COF:"
ls -1 "$OUT_ABS" | sed 's/^/   /'
