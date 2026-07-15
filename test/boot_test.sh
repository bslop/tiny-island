#!/usr/bin/env bash
# boot_test.sh - headless Jaguar boot smoke test in BigPEmuDev.
#
# Launches the ROM, waits for the ti_verify BigPEmu script to dump the
# live framebuffer (located via the $3F00 debug block) ~4 s in, checks
# PASS/FAIL, and converts the dump to PNG in build/test_out/.
# exit 0 = PASS (booted, ISR runs, no 68k exception, frame not black).
#
# Usage: test/boot_test.sh [rom_path]
#
# NOTE: author-only smoke test - it drives a local wine + BigPEmuDev install
# (a ScriptData dir + the machine-local tools/bigpemu wrapper). A fresh public
# clone does NOT need this; build with ./build.sh and run the ROM in BigPEmu or
# on real hardware.
set -e
PROJ_DIR="$(cd "$(dirname "$0")/.." && pwd)"
BIGPEMU_DIR="$PROJ_DIR/tools/bigpemu"
ROM="${1:-$PROJ_DIR/build/jaguar/ti.cof}"
OUT="$PROJ_DIR/build/test_out"
SHARED="/tmp/bigpemu-shared"

SCRIPTDATA="$HOME/.wine-bigpemu-dev/drive_c/users/$(id -un)/AppData/Roaming/BigPEmu/ScriptData"
RESULT_FILE="$SCRIPTDATA/ti_verify_result.txt"
FB_FILE="$SCRIPTDATA/ti_verify_fb.bin"
SCRATCH_FILE="$SCRIPTDATA/ti_verify_scratch.bin"

mkdir -p "$PROJ_DIR/build"
exec 8>"$PROJ_DIR/build/.test.lock"
if ! flock -w 10 8; then
    echo "FAIL: another test is already running for this project" >&2
    exit 1
fi

rm -rf "$OUT"; mkdir -p "$OUT"
if [ ! -f "$ROM" ]; then
    echo "FAIL: ROM not found: $ROM (run ./build_jag.sh first)" >&2
    exit 1
fi

rm -f "$RESULT_FILE" "$FB_FILE" "$SCRATCH_FILE" "$SHARED/ready"

# Install the verify script only for this run; the armed sentinel is a
# second fence so it never fires in an interactive session.
VERIFY_DST="/opt/BigPEmu/Scripts/ti_verify.c"
ARMED_FILE="$SCRIPTDATA/ti_verify_armed.txt"
mkdir -p "$SCRIPTDATA"
cp "$PROJ_DIR/test/ti_verify.c" "$VERIFY_DST"
echo armed > "$ARMED_FILE"
cleanup_verify() {
    rm -f "$VERIFY_DST" "${VERIFY_DST%.c}.bigpcvm" "$ARMED_FILE"
}
trap cleanup_verify EXIT

BIGPEMU_HEADLESS=1 BIGPEMU_PROJECT=tinyisland \
    "$BIGPEMU_DIR/bigpemu" "$ROM" >"$OUT/emu.log" 2>&1 &
EMUPID=$!

WAITED=0
until [ -f "$SHARED/ready" ] || ! kill -0 "$EMUPID" 2>/dev/null; do
    sleep 2; WAITED=$((WAITED + 2))
    if [ "$WAITED" -ge 120 ]; then
        echo "FAIL: timeout waiting for BigPEmu ready" >&2
        kill "$EMUPID" 2>/dev/null || true; exit 1
    fi
done
if ! kill -0 "$EMUPID" 2>/dev/null; then
    echo "FAIL: BigPEmu exited unexpectedly" >&2; cat "$OUT/emu.log" >&2; exit 1
fi

echo "Waiting for ti_verify_result.txt..."
WAITED=0
until [ -f "$RESULT_FILE" ]; do
    sleep 2; WAITED=$((WAITED + 2))
    if [ "$WAITED" -ge 150 ]; then
        echo "FAIL: ti_verify_result.txt never appeared" >&2
        kill "$EMUPID" 2>/dev/null || true; exit 1
    fi
done
sleep 1

kill "$EMUPID" 2>/dev/null || true
wait "$EMUPID" 2>/dev/null || true

cp "$RESULT_FILE" "$OUT/result.txt"
[ -f "$FB_FILE" ] && cp "$FB_FILE" "$OUT/fb.bin"
[ -f "$SCRATCH_FILE" ] && cp "$SCRATCH_FILE" "$OUT/scratch.bin"

if [ -f "$OUT/fb.bin" ]; then
    python3 - "$OUT/fb.bin" "$OUT/fb.png" <<'PYEOF'
import struct, sys, os
try:
    from PIL import Image
except ImportError:
    sys.exit(0)
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "tools"))
sys.path.insert(0, "tools")
from cry_base import cry_rgb          # framebuffer is Jaguar CRY16
data = open(sys.argv[1], "rb").read()
img = Image.new("RGB", (320, 240)); px = img.load()
for i in range(min(len(data)//2, 320*240)):
    p = struct.unpack_from(">H", data, i*2)[0]
    px[i % 320, i // 320] = cry_rgb(p)
img.save(sys.argv[2]); print("wrote", sys.argv[2])
PYEOF
fi

cat "$OUT/result.txt"
if grep -q '^PASS$' "$OUT/result.txt"; then
    echo "BOOT TEST: PASS"; exit 0
fi
echo "BOOT TEST: FAIL" >&2
exit 1
