#!/usr/bin/env python3
"""
convert_music.py - decode an MP3/FLAC/WAV into Jaguar-native streaming PCM.

The Atari Jaguar has no music codec: the only practical way to play a song
without burdening the 68000 (and so without dropping the game's framerate) is
to feed the I2S DAC a stream of raw PCM samples from the DSP, one sample per
serial-clock interrupt. This tool produces exactly that stream.

Output is **8-bit SIGNED mono** at a fixed sample rate (the format Jerry's DAC
players expect): the DSP loads each byte and sign-extends it into a signed
16-bit DAC value (`shlq #24; sharq #16`). Mono halves the data and the DSP
writes the same value to both channels. The whole song lives in cart ROM
(.rodata at $802000+), streamed in place by the DSP -- nothing is copied into
the 2MB DRAM.

The Jaguar's I2S clock is an integer divider of the system clock, so the *exact*
playback rate is quantised. We pick the SCLK divider whose rate is closest to
the requested --rate, resample the source to that EXACT rate (no pitch drift),
and emit a generated C header (jaguar/music_info.h) carrying the
matching SCLK value, the true rate, and the sample count -- a single source of
truth shared by the converter and the runtime.

Usage:
    tools/convert_music.py INPUT.mp3 [--out build/jaguar/music.bin]
                           [--rate 11025] [--start SEC] [--seconds SEC]
                           [--gain DB]

Requires ffmpeg on PATH.
"""
import argparse
import os
import shutil
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)

# --- Jaguar I2S clock --------------------------------------------------------
# The SSI/I2S sample rate is the system clock divided by the SCLK register:
#     sample_rate = SYSCLK / (64 * (SCLK + 1))
# (= SYSCLK/32/(2*(SCLK+1)), the form in Atari's audio examples). SYSCLK is the
# ~26.59 MHz NTSC system clock; PAL's 26.594 MHz is within rounding. Validated
# against the known-good case SCLK=18 -> 21867 Hz (the "22050 Hz" preset in
# a standard Jaguar sample-replay example). DIV is 64, not 32 -- a /32 reading plays an
# octave low.
SYSCLK = 26_590_906          # NTSC system clock, Hz
DIV = 64                     # SYSCLK / (DIV * (SCLK+1)) = sample rate


def sclk_for_rate(rate):
    """Return (sclk, actual_rate) for the divider closest to `rate`."""
    # rate = SYSCLK / (DIV * (sclk + 1))  ->  sclk = SYSCLK/(DIV*rate) - 1
    sclk = round(SYSCLK / (DIV * rate) - 1)
    sclk = max(0, min(0xFF, sclk))
    actual = SYSCLK / (DIV * (sclk + 1))
    return sclk, actual


def decode_pcm(path, rate, start, seconds, gain_db):
    """Decode `path` to raw signed-8-bit mono PCM at `rate` via ffmpeg."""
    cmd = ["ffmpeg", "-v", "error"]
    if start:
        cmd += ["-ss", str(start)]
    cmd += ["-i", path]
    if seconds:
        cmd += ["-t", str(seconds)]
    if gain_db:
        cmd += ["-filter:a", f"volume={gain_db}dB"]
    # -ac 1 mono, -ar exact rate, s8 = signed 8-bit, raw to stdout
    cmd += ["-ac", "1", "-ar", str(rate), "-f", "s8", "-acodec", "pcm_s8", "-"]
    proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if proc.returncode != 0:
        sys.exit("ffmpeg failed:\n" + proc.stderr.decode("utf-8", "replace"))
    return bytearray(proc.stdout)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("input", nargs="?", default=None,
                    help="source audio (mp3/flac/wav/...); omit with --silent")
    ap.add_argument("--silent", action="store_true",
                    help="emit a silent stream + header (no source/ffmpeg needed) "
                         "so the build succeeds without the title track")
    ap.add_argument("--out", default=os.path.join(REPO, "build/jaguar/music.bin"))
    ap.add_argument("--header",
                    default=os.path.join(REPO, "jaguar/music_info.h"),
                    help="generated C header with rate/SCLK/sample count")
    ap.add_argument("--rate", type=int, default=11025,
                    help="target sample rate (Hz); snapped to a Jaguar SCLK divider")
    ap.add_argument("--start", type=float, default=0.0, help="start offset (s)")
    ap.add_argument("--seconds", type=float, default=0.0,
                    help="clip length (s); 0 = whole song")
    ap.add_argument("--gain", type=float, default=0.0, help="gain (dB)")
    a = ap.parse_args()

    sclk, actual = sclk_for_rate(a.rate)
    print(f"requested {a.rate} Hz -> SCLK={sclk} -> actual {actual:.1f} Hz "
          f"(error {100*(actual-a.rate)/a.rate:+.2f}%)")

    # Silent fallback: no source (or forced) -> a tiny silent loop, no ffmpeg.
    # Lets an open-source checkout build with no title track present.
    silent = a.silent or not a.input or not os.path.exists(a.input)
    if silent:
        if a.input and not os.path.exists(a.input):
            print(f"note: '{a.input}' not found - building a SILENT MUSIC.RAW")
        else:
            print("building a SILENT MUSIC.RAW (no title track)")
        pcm = bytearray(8)          # one phrase of silence, looped by the DSP
    else:
        if not shutil.which("ffmpeg"):
            sys.exit("error: ffmpeg not found on PATH")
        # Resample to the EXACT achievable rate so playback pitch is correct.
        pcm = decode_pcm(a.input, round(actual), a.start, a.seconds, a.gain)

    # Phrase-align (pad to a multiple of 8 bytes) with silence (signed 0) so the
    # DSP's end pointer lands on a clean boundary and the loop is glitch-free.
    while len(pcm) % 8:
        pcm.append(0)
    nsamples = len(pcm)

    os.makedirs(os.path.dirname(a.out), exist_ok=True)
    with open(a.out, "wb") as f:
        f.write(pcm)

    dur = nsamples / actual
    print(f"wrote {a.out}: {nsamples} samples, {dur:.1f}s, "
          f"{nsamples/1024:.0f} KiB (8-bit signed mono @ {actual:.0f} Hz)")

    with open(a.header, "w") as f:
        f.write("/* GENERATED by tools/convert_music.py -- do not edit.\n"
                " * Streaming-PCM parameters shared by the DSP audio runtime. */\n"
                "#ifndef MUSIC_INFO_H\n#define MUSIC_INFO_H\n\n"
                f"#define MUSIC_SCLK     {sclk}u   /* Jerry SCLK divider */\n"
                f"#define MUSIC_RATE_HZ  {round(actual)}u\n"
                f"#define MUSIC_SAMPLES  {nsamples}u  /* 8-bit signed mono */\n"
                "\n#endif /* MUSIC_INFO_H */\n")
    print(f"wrote {a.header}: SCLK={sclk} rate={round(actual)} samples={nsamples}")


if __name__ == "__main__":
    main()
