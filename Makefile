# Tiny Island - top-level build.
#
#   make            build the Jaguar ROM            -> build/jaguar/ti.cof
#   make linux      build the Linux twin + tools    -> build/linux/
#   make run        build + play the Linux twin
#   make assets     (re)generate the streamed data  -> build/{SELECT,ORBITH}.STR
#   make dist       ROM + assets, staged for the SD -> dist/
#   make clean
#
# `make dist` produces everything you copy onto a RetroHQ GameDrive SD card;
# see dist/ when it finishes. The Docker build (see Dockerfile) runs `make dist`
# in a pinned toolchain and drops the same files in ./dist with no host setup.

BUILDL := build/linux
BUILDJ := build/jaguar
DIST   := dist

.PHONY: all jaguar linux run assets dist clean

all: jaguar

jaguar:
	$(MAKE) -C jaguar

linux:
	$(MAKE) -C linux

run: linux
	$(BUILDL)/ti

# --- streamed GameDrive data (offline pre-renders on the Linux twin) --------
# These are FMV/data streams the Jaguar reads from the SD card at runtime; they
# are regenerated here (not linked into the ROM). Each depends on its tool, so
# `make` skips the (slow) re-render when the artifact is already up to date.
#   SELECT.STR : per-world island turntables for the world-select screen
#   ORBIT.STR  : full-res title attract orbit -> ORBITH.STR (half-res, shipped)
# The tuned 3/4 looking-down framing the select screen expects (radius/height/
# pitch/crop chosen by eye so each island fills the window from above).
build/SELECT.STR: $(BUILDL)/render_select
	$(BUILDL)/render_select --frames 32 --radius 42 --height 34 --pitch -50 --top 96 --out $@

build/ORBIT.STR: $(BUILDL)/render_orbit
	$(BUILDL)/render_orbit --out $@

build/ORBITH.STR: build/ORBIT.STR $(BUILDL)/orbit_half
	$(BUILDL)/orbit_half build/ORBIT.STR $@ 8

$(BUILDL)/render_select $(BUILDL)/render_orbit $(BUILDL)/orbit_half: linux

assets: build/SELECT.STR build/ORBITH.STR

# --- GameDrive payload -------------------------------------------------------
# `jaguar` builds both the ROM and MUSIC.RAW (the title track, or silence if no
# res/music/ track is present). Everything the SD card needs lands in dist/.
dist: jaguar assets
	@rm -rf $(DIST); mkdir -p $(DIST)
	cp $(BUILDJ)/ti.cof    $(DIST)/TINYISLE.COF
	cp $(BUILDJ)/MUSIC.RAW $(DIST)/MUSIC.RAW
	cp build/SELECT.STR    $(DIST)/SELECT.STR
	cp build/ORBITH.STR    $(DIST)/ORBITH.STR
	printf 'TI01\0\0\0'  > $(DIST)/TINYISLE.SAV
	@echo
	@echo "==> GameDrive payload staged in $(DIST)/"
	@ls -l $(DIST)
	@echo "==> Copy these to the root of your GameDrive SD card, then boot TINYISLE.COF."

clean:
	-$(MAKE) -C jaguar clean
	-$(MAKE) -C linux clean
	rm -rf $(DIST) build/ORBIT.STR build/ORBITH.STR build/SELECT.STR
