# Title music

`midnight_coffee.wav` — the Tiny Island title track.

- **Author:** bslop
- **Origin:** generated with [Suno](https://suno.com/).
- **License:** covered by the project's [BSD 3-Clause License](../../LICENSE) as
  part of this game. If you want to reuse the track as a standalone song outside
  this game, please ask.

The build converts this WAV into `MUSIC.RAW` (8-bit signed mono PCM at the
Jaguar's I2S rate) via `tools/convert_music.py`. To use a different track,
drop your own file here and point `MUSIC_SRC` in `jaguar/Makefile` at it. If no
track is present, the build produces a silent `MUSIC.RAW` and the game runs
without title music.
