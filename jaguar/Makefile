# Tiny Island - Jaguar target
#
# m68k GNU toolchain -> ELF -> raw binary -> .cof. v1 uses the core C
# rasterizer with Blitter fills (no GPU/DSP kernels yet), so the build
# is just the portable core plus the platform shell and startup/asm.

CROSS   := m68k-linux-gnu-
CC      := $(CROSS)gcc
OBJCOPY := $(CROSS)objcopy
PYTHON  := python3
RMAC    ?= $(HOME)/jaguar-tools/bin/rmac

BUILD     := ../build/jaguar
LOAD_ADDR := 0x4000

# Title-screen music: WAV -> 8-bit signed mono PCM, streamed from the GameDrive
# SD card at runtime (NOT linked into the ROM). convert_music.py also emits
# music_info.h (the SCLK divider audio.c compiles against). --rate 11025 snaps
# to SCLK=37 -> 10934 Hz -- a HARDWARE-PROVEN audio divider. The
# nominal SCLK=18/21867 Hz did NOT play at pitch on real silicon (it ran ~2x
# slow / octave-low); 10934 Hz plays correct and halves the stream bandwidth.
MUSIC_SRC  := ../res/music/midnight_coffee.wav
MUSIC_RAW  := $(BUILD)/MUSIC.RAW
MUSIC_INFO := $(BUILD)/music_info.h
MUSIC_RATE := 11025

# Smaller on-screen world than the Linux host: the 68000 software path
# transforms every emitted face on the CPU.
VOX_RADIUS := 7

CFLAGS  := -m68000 -ffreestanding -fomit-frame-pointer -fno-strict-aliasing \
           -fwrapv -O2 -Wall -Wextra -I. -I../core -I$(BUILD) \
           -DVOX_RADIUS=$(VOX_RADIUS) --param=min-pagesize=0
# make NOGD=1: Skunkboard build - compiles out the GameDrive audio path.
# GD_Install's SPI polls ($F16002) spin FOREVER on a non-GameDrive cart
# (the Skunkboard decodes that address range), hanging boot at black.
# Touch audio.c when toggling - make can't see the flag change.
# NOGD also enables the Skunkboard USB CONSOLE (skunkdbg.h): boot/milestone
# prints readable live with `jcp -c`. Writes time out harmlessly (~ms) when
# no console is attached, so the skunk build still runs standalone.
ifdef NOGD
CFLAGS += -DNO_GAMEDRIVE -DSKUNK_CONSOLE
SKUNK_OBJS := $(BUILD)/skunk.o $(BUILD)/skunkglue.o
endif
# make HWSTART=1: hardware-session build (kept as a hook; the game
# already boots straight in, no title screen). Touch main.c when toggling.
ifdef HWSTART
CFLAGS += -DHW_AUTOSTART
endif
# make HWDEMO=1: scripted camera pan for controller-less hardware capture
# (demo_pad in main.c). Touch main.c when toggling - make can't see it.
ifdef HWDEMO
CFLAGS += -DHW_DEMO
endif
# make GDBENCH=1: GameDrive read-throughput bench screen at title entry
# (orbit.c orbit_bench) - sizes the ORBIT.STR stream. No-op without a GD.
ifdef GDBENCH
CFLAGS += -DGD_BENCH
endif
# make ORBITGPU=1: orbit attract streams via the GD BIOS GPU-read blob
# (orbit.c ORBIT_GPU_READ) - ship only if the bench proved the GPU path.
ifdef ORBITGPU
CFLAGS += -DORBIT_GPU_READ=1
endif

# Flag stamp: C objects depend on it, and its NAME encodes the flag set, so
# toggling NOGD/HWSTART/HWDEMO forces a recompile automatically - no more
# "touch audio.c when toggling" ritual (a stale NOGD skunkdbg.o once leaked
# into a GameDrive link and broke it; this kills that class of bug).
# (Rule lives below the `all:` target so it can't become the default goal.)
FLAGSTAMP := $(BUILD)/.flags$(if $(NOGD),-nogd)$(if $(HWSTART),-hwstart)$(if $(HWDEMO),-hwdemo)$(if $(GDBENCH),-gdbench)$(if $(ORBITGPU),-orbitgpu)
ASFLAGS := -m68000 -I. -I../core
LDFLAGS := -nostdlib -T jaguar.ld -Wl,-Map=$(BUILD)/ti.map \
           -Wl,--no-warn-rwx-segments -Wl,--build-id=none

CORE_SRC := $(wildcard ../core/*.c)
JAG_SRC  := $(wildcard *.c)
HDRS     := $(wildcard ../core/*.h) $(wildcard *.h)
# audio.o comes from the *.c wildcard; the DSP blob + GameDrive trampolines are
# hand-assembled objects added like gpu_blob.o.
OBJS     := $(CORE_SRC:../core/%.c=$(BUILD)/core_%.o) \
            $(JAG_SRC:%.c=$(BUILD)/%.o) \
            $(BUILD)/startup.o $(BUILD)/divmod68k.o $(BUILD)/gpu_blob.o \
            $(BUILD)/gpu_idle_blob.o \
            $(BUILD)/dsp_blob.o $(BUILD)/gdbios_bindings.o $(SKUNK_OBJS)

TARGET := $(BUILD)/ti.cof

all: $(TARGET) $(MUSIC_RAW)

$(FLAGSTAMP): | $(BUILD)
	rm -f $(BUILD)/.flags*
	touch $@

$(BUILD)/core_%.o: ../core/%.c $(HDRS) $(FLAGSTAMP) | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: %.c $(HDRS) $(FLAGSTAMP) | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: %.S | $(BUILD)
	$(CC) $(ASFLAGS) -c $< -o $@

# GPU voxel kernel: rmac ELF -> raw blob at SRAM origin, embedded by
# gpu_blob.S (.incbin). Assembles standalone at $F03000.
$(BUILD)/gpu_span.bin: gpu_span.gas | $(BUILD)
	$(RMAC) -fe $< -o $(BUILD)/gpu_span.elf
	$(OBJCOPY) -O binary $(BUILD)/gpu_span.elf $@
	@sz=$$(wc -c < $@); if [ $$sz -gt 3680 ]; then \
	    echo "ERROR: gpu_span.bin $$sz > 3680 (SRAM code cap $$((3680-sz)))"; \
	    exit 1; fi; \
	    echo "gpu_span.bin $$sz/3680 bytes ($$((3680-sz)) free)"

$(BUILD)/gpu_blob.o: $(BUILD)/gpu_span.bin

# GameDrive GPU-read idle host: rmac ELF -> raw blob at $F03180, embedded
# by gpu_idle_blob.S (.incbin). See gpu_idle.gas.
$(BUILD)/gpu_idle.bin: gpu_idle.gas | $(BUILD)
	$(RMAC) -fe $< -o $(BUILD)/gpu_idle.elf
	$(OBJCOPY) -O binary $(BUILD)/gpu_idle.elf $@

$(BUILD)/gpu_idle_blob.o: $(BUILD)/gpu_idle.bin

# DSP audio kernel: rmac ELF -> raw blob at Jerry SRAM origin $F1B000, embedded
# by dsp_blob.S (.incbin). Assembles standalone at $F1B000.
$(BUILD)/dsp_audio.bin: dsp_audio.gas | $(BUILD)
	$(RMAC) -fe $< -o $(BUILD)/dsp_audio.elf
	$(OBJCOPY) -O binary $(BUILD)/dsp_audio.elf $@

$(BUILD)/dsp_blob.o: $(BUILD)/dsp_audio.bin

# GameDrive BIOS trampolines (rmac source; leading-underscore symbols). rmac -fe
# emits an elf32-m68k object GNU ld links directly; audio.c bridges the names.
$(BUILD)/gdbios_bindings.o: gdbios_bindings.s | $(BUILD)
	$(RMAC) -fe $< -o $@

# Skunkboard console library (vendored from tursilion/skunk_jcp,
# byte-identical). skunkglue.s exports _skunk_* labels;
# skunkdbg.h bridges them like audio.c does for the GD BIOS. NOGD only.
$(BUILD)/skunk.o: skunk.s | $(BUILD)
	$(RMAC) -fe $< -o $@
$(BUILD)/skunkglue.o: skunkglue.s | $(BUILD)
	$(RMAC) -fe $< -o $@

# Title track -> streaming PCM + the generated SCLK header. convert_music.py
# writes MUSIC.RAW (ships on the SD, NOT linked) and music_info.h (compiled in).
# If the track isn't present (e.g. a fresh open-source checkout), build a
# silent stream so the game still compiles - drop a WAV at MUSIC_SRC for audio.
$(MUSIC_INFO): ../tools/convert_music.py $(wildcard $(MUSIC_SRC)) | $(BUILD)
	@if [ -f "$(MUSIC_SRC)" ]; then \
	    $(PYTHON) ../tools/convert_music.py "$(MUSIC_SRC)" \
	        --out $(MUSIC_RAW) --header $(MUSIC_INFO) --rate $(MUSIC_RATE); \
	else \
	    $(PYTHON) ../tools/convert_music.py --silent \
	        --out $(MUSIC_RAW) --header $(MUSIC_INFO) --rate $(MUSIC_RATE); \
	fi
$(MUSIC_RAW): $(MUSIC_INFO)

# audio.c includes the generated rate/SCLK header.
$(BUILD)/audio.o: $(MUSIC_INFO)

$(BUILD)/ti.elf: $(OBJS) jaguar.ld
	$(CC) $(LDFLAGS) -o $@ $(OBJS) -lgcc
	@if $(CROSS)objdump -d $@ | grep -q '61ff.*bsrs'; then \
	    echo 'ERROR: 68020 bsr.l from system libgcc leaked in'; \
	    echo '(decodes as bsr.s -1 on a 68000). Add the helper to divmod68k.S.'; \
	    rm $@; exit 1; \
	fi

$(BUILD)/ti.bin: $(BUILD)/ti.elf
	$(OBJCOPY) -O binary $< $@

$(TARGET): $(BUILD)/ti.bin ../tools/makecof.py
	$(PYTHON) ../tools/makecof.py $< $@ --addr $(LOAD_ADDR) --entry $(LOAD_ADDR)

$(BUILD):
	mkdir -p $(BUILD)

clean:
	rm -rf $(BUILD)

.PHONY: all clean
