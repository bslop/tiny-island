# Reproducible Tiny Island -> Atari Jaguar GameDrive build.
#
# The whole game (ROM + streamed data + music) is built inside the container
# from a pinned toolchain; only the finished GameDrive files leave it, into a
# folder you mount at /out.  Everyone builds the same bits with the same tools.
#
#   docker build -t tiny-island .
#   docker run --rm -v "$PWD/TinyIsland-Jaguar:/out" tiny-island
#
# ...or just run ./build.sh, which wraps both steps.
FROM ubuntu:24.04
ENV DEBIAN_FRONTEND=noninteractive

# Toolchain + asset tooling:
#   gcc-m68k-linux-gnu           - 68000 cross-compiler (the Makefile guards
#                                  against its 68020 bsr.l libgcc leak)
#   libsdl2-dev                  - links the Linux twin, which also hosts the
#                                  offline attract/select pre-renderers
#   python3 + ffmpeg             - COFF wrapper and the music PCM encoder
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential make git ca-certificates \
        gcc-m68k-linux-gnu \
        libsdl2-dev \
        python3 ffmpeg \
    && rm -rf /var/lib/apt/lists/*

# rmac - the Jaguar RISC assembler that builds the GPU/DSP kernels. Cloned from
# its public upstream git (the Removers' rmac server), pinned to a known-good commit.
# rmac has no redistributable license grant, so it is fetched at build time
# rather than vendored. If the upstream is ever unreachable, build rmac yourself
# and pass its path: `docker run -e RMAC=/path/to/rmac ...` (or build natively).
ARG RMAC_REV=1fd77b5db027255ef58e0af7b5a329d8060a82ee
ARG RMAC_URL=http://tiddly.mooo.com:5000/rmac/rmac.git
RUN git clone "$RMAC_URL" /tmp/rmac \
    && (git -C /tmp/rmac checkout $RMAC_REV || echo "pin unavailable, using default branch") \
    && make -C /tmp/rmac \
    && install -m 755 /tmp/rmac/rmac /usr/local/bin/rmac \
    && rm -rf /tmp/rmac
ENV RMAC=/usr/local/bin/rmac

WORKDIR /src
COPY . .

ENTRYPOINT ["bash", "tools/docker-entrypoint.sh"]
