#!/bin/sh
# -----------------------------------------------------------------------------
#  SPDX-License-Identifier: MIT OR GPL-2.0-or-later
#  Copyright (c) 2026 B. C. Services
# -----------------------------------------------------------------------------
#  check-compile.sh -- compile every C source of the standalone imaging
#  library to an object, with the project's strict C99 flags, for one target,
#  so a merge into the library is proven to still fit together.  Links
#  nothing (the library has no program of its own); objects go to
#  build/out/<target>/ and are thrown away by the next run.
#
#  Usage, from WSL (the script moves to the library's folder first, so it
#  may be called from anywhere):
#      sh build/check-compile.sh x86_64        native x86_64, scalar paths
#      sh build/check-compile.sh armv7-neon    ARMv7 NEON (needs the
#                                              arm-linux-gnueabihf cross
#                                              compiler; no sysroot is used)
#
#  Every source is NAMED below -- no wildcard -- so a file added to the
#  library must be listed here to be checked.  zlib (vendored) is compiled
#  with its own looser warnings, as its upstream expects.  No DEBUG is
#  defined, so the DEBUG-only code (DebugTiming.c's counters, the fast
#  encoder's stage timing) is not compiled by this check.
#
#  Exit codes: 0 every object built with no warning; 2 an unknown target;
#  4 a compile failed or warned.
# -----------------------------------------------------------------------------

# The library's folder: this script's folder's parent.  Every path below is
# relative to it, so the script works wherever it is called from.
cd "$(dirname "$0")/.." || exit 4

# The target, the script's one argument.
CC_TARGET="$1"

# The flags.  Our own sources: C99 with no compiler extension, every
# warning that catches a ban (a declaration among statements, a VLA, a
# missing prototype, a shadowed name, a cast dropping const), and each
# warning an error.  The vendored zlib: C99 with its warnings off, since
# its upstream code is not written to these rules and is not ours to
# change.
CC_STRICT="-std=c99 -pedantic -Wall -Wextra -Wshadow -Wstrict-prototypes -Wmissing-prototypes -Wcast-qual -Wdeclaration-after-statement -Wvla -Werror -O2"
CC_ZLIB="-std=c99 -O2 -w"

# The compiler and architecture flags for the target named.
case "$CC_TARGET" in
    x86_64)
        # The host's own gcc, no architecture flags: the scalar paths.
        CC_CC=gcc
        CC_ARCH=""
        ;;
    armv7-neon)
        # The ARM cross compiler, for the Cortex-A7 with NEON and the
        # hard-float ABI -- the flags that turn the NEON stages on.
        CC_CC=arm-linux-gnueabihf-gcc
        CC_ARCH="-march=armv7-a -mtune=cortex-a7 -mfloat-abi=hard -mfpu=neon-vfpv4"
        ;;
    *)
        # Anything else: refused, exit 2, nothing compiled.
        echo "unknown target: $CC_TARGET (x86_64 or armv7-neon)"
        exit 2
        ;;
esac

# The target's object folder, made if absent; no failure seen yet.
CC_OUT="build/out/$CC_TARGET"
mkdir -p "$CC_OUT"
CC_FAILED=0

# The library's own sources, one per line.  Each failure is noted and
# the loop goes on, so one run reports every file that fails.
for CC_SRC in \
    src/Imaging/Codecs/BmpCodec.c \
    src/Imaging/Codecs/GifCodec.c \
    src/Imaging/Codecs/JpegCodec.c \
    src/Imaging/Codecs/JpegFast.c \
    src/Imaging/Codecs/JpegNeon.c \
    src/Imaging/Codecs/PngCodec.c \
    src/Imaging/Codecs/QoiCodec.c \
    src/Imaging/Core/Adler32.c \
    src/Imaging/Core/ByteReader.c \
    src/Imaging/Core/ByteWriter.c \
    src/Imaging/Core/Crc32.c \
    src/Imaging/Core/ImageBuffer.c \
    src/Imaging/Core/ImageDecoderDispatch.c \
    src/Imaging/Core/ImageFrameSet.c \
    src/Imaging/Core/ZlibStreamCodec.c \
    src/Imaging/Resample/ImageResampler.c \
    src/Util/DebugTiming.c
do
    # One source per iteration, compiled to its object by its own name.
    if ! $CC_CC $CC_STRICT $CC_ARCH -c "$CC_SRC" -o "$CC_OUT/$(basename "$CC_SRC" .c).o"
    then
        # It failed or warned: named, and the run marked failed.
        echo "FAILED: $CC_SRC"
        CC_FAILED=1
    fi
done

# The vendored zlib, one per line, with its own warnings left to it.
# Its objects take a z_ prefix.  Without it zlib's adler32.c and crc32.c
# would write adler32.o and crc32.o into the same folder as ours, which
# are the same names as Adler32.o and Crc32.o on a filesystem that
# ignores case, as /mnt/c does.
for CC_SRC in \
    src/Imaging/vendor/zlib-1.3.1/adler32.c \
    src/Imaging/vendor/zlib-1.3.1/compress.c \
    src/Imaging/vendor/zlib-1.3.1/crc32.c \
    src/Imaging/vendor/zlib-1.3.1/deflate.c \
    src/Imaging/vendor/zlib-1.3.1/inffast.c \
    src/Imaging/vendor/zlib-1.3.1/inflate.c \
    src/Imaging/vendor/zlib-1.3.1/inftrees.c \
    src/Imaging/vendor/zlib-1.3.1/trees.c \
    src/Imaging/vendor/zlib-1.3.1/uncompr.c \
    src/Imaging/vendor/zlib-1.3.1/zutil.c
do
    # One zlib source per iteration, compiled to its prefixed object.
    if ! $CC_CC $CC_ZLIB $CC_ARCH -c "$CC_SRC" -o "$CC_OUT/z_$(basename "$CC_SRC" .c).o"
    then
        # It failed: named, and the run marked failed.
        echo "FAILED: $CC_SRC"
        CC_FAILED=1
    fi
done

# The verdict.  Any failure above: the run fails, exit 4.
if [ "$CC_FAILED" -ne 0 ]
then
    echo "check-compile: FAILED ($CC_TARGET)"
    exit 4
fi

# Every object built with no warning: exit 0.
echo "check-compile: every object built, no warning ($CC_TARGET)"
exit 0
