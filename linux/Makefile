BUILD   := ../build/linux
CFLAGS  := -O2 -Wall -Wextra -fwrapv $(shell sdl2-config --cflags)
LDLIBS  := $(shell sdl2-config --libs)

CORE_SRC := $(wildcard ../core/*.c)
CORE_HDR := $(wildcard ../core/*.h)

all: $(BUILD)/ti $(BUILD)/preview $(BUILD)/render_orbit $(BUILD)/orbit_half \
     $(BUILD)/render_select

$(BUILD)/ti: main.c $(CORE_SRC) $(CORE_HDR)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ main.c $(CORE_SRC) $(LDLIBS)

$(BUILD)/preview: preview.c $(CORE_SRC) $(CORE_HDR)
	@mkdir -p $(BUILD)
	$(CC) -O2 -Wall -Wextra -fwrapv -o $@ preview.c $(CORE_SRC)

# Offline orbit pre-renderer (title attract FMV for the GameDrive SD card).
# MAX_POLYS raised: the whole island seen from outside beats the in-game cap.
$(BUILD)/render_orbit: ../tools/render_orbit.c $(CORE_SRC) $(CORE_HDR)
	@mkdir -p $(BUILD)
	$(CC) -O2 -Wall -Wextra -fwrapv -DMAX_POLYS=32768 -o $@ \
	    ../tools/render_orbit.c $(CORE_SRC)

# Offline WORLD SELECT pre-renderer (SELECT.STR: per-type island
# turntables for the carousel-style select screen). Same MAX_POLYS
# story as render_orbit - the island from outside beats the in-game cap.
$(BUILD)/render_select: ../tools/render_select.c $(CORE_SRC) $(CORE_HDR)
	@mkdir -p $(BUILD)
	$(CC) -O2 -Wall -Wextra -fwrapv -DMAX_POLYS=32768 -o $@ \
	    ../tools/render_select.c $(CORE_SRC)

# ORB1 -> ORB2 half-res downsampler (2x2 box filter through RGB space;
# the ~250 KB/s GameDrive link can only carry the half-res stream).
$(BUILD)/orbit_half: ../tools/orbit_half.c ../core/cry.c $(CORE_HDR)
	@mkdir -p $(BUILD)
	$(CC) -O2 -Wall -Wextra -fwrapv -o $@ ../tools/orbit_half.c ../core/cry.c

clean:
	rm -rf $(BUILD)

.PHONY: all clean
