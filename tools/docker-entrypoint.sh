#!/usr/bin/env bash
# Container entrypoint: build the full GameDrive payload and drop the finished
# files in /out (mount a host folder there).  No external input is needed - all
# assets live in the repo - so the same source always yields the same build.
set -euo pipefail

echo "==> Building Tiny Island (Jaguar ROM + streamed attract/select data + music)…"
make dist

echo "==> Exporting the GameDrive files to /out …"
mkdir -p /out
cp -v dist/TINYISLE.COF dist/ORBITH.STR dist/SELECT.STR dist/MUSIC.RAW dist/TINYISLE.SAV /out/
cat > /out/COPY-THESE-TO-SD-ROOT.txt <<'TXT'
Copy every file in this folder to the ROOT of your RetroHQ GameDrive SD card,
then boot TINYISLE.COF from the GameDrive menu.

  TINYISLE.COF  - the game (boot this)
  ORBITH.STR    - orbiting-island title attract footage
  SELECT.STR    - world-select island previews
  MUSIC.RAW     - title music (streamed from the card)
  TINYISLE.SAV  - save file (the game reads/writes it)
TXT

# Docker writes /out as root; hand the finished files back to the user who
# launched the run (build.sh passes their uid/gid).  Harmless otherwise.
if [ -n "${OUT_UID:-}" ]; then
    chown -R "$OUT_UID:${OUT_GID:-$OUT_UID}" /out 2>/dev/null || true
fi

echo ""
echo "Done.  The GameDrive files are in your output folder:"
ls -1 /out | sed 's/^/   /'
