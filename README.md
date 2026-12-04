# GraphicsEncDecLibC -- image codecs in C

**Licence: MIT OR GPL-2.0-or-later, at the recipient's choice** -- see
`LICENSE` for both, and `GPL-2.0.txt` for the GPL in full. Copyright (c)
2026 B. C. Services. The vendored zlib (`src/Imaging/vendor/zlib-1.3.1/`)
keeps its own zlib licence; the code transcoded from stb_image, qoi.h,
lodepng and gif-h names its source and that source's licence in its own
file header.

## What it is

Image codecs in C99: encode and decode, every working buffer the caller's
where the caller wants it so.

- **Codecs, decode and encode:** BMP, GIF (animation included), JPEG
  (baseline and progressive decode; baseline encode), PNG (every color type
  and bit depth, interlaced included), QOI.
- **A fast JPEG encoder** (`JpegFast`) that re-encodes only the rows that
  changed, with ARM NEON stages (`JpegNeon`) on a NEON build.
- **The rest:** a resampler (five filters, straight or premultiplied alpha),
  format sniffing and a decode-anything dispatch, frame sets for
  animations, CRC-32 and Adler-32, byte readers and writers, and zlib
  through the vendored zlib 1.3.1.

**Caller buffers.** Every operation that needs working memory has a form
that takes the caller's buffers (`...Into`, sized by a `...Sizes` or
`...Measure...` function, and the PNG `...Work` forms), so a hot path
allocates nothing the picture sizes; the older names remain as covers that
allocate for themselves. A buffer is passed as a memory-buffer record
(`IMG_Bytes(p, n)` and its kin, `ImageBuffer.h`); a refusal writes its
reason into a caller's `char[IMG_REASON_BYTES]`, or nothing when that is
`NULL`.

**C99**, no compiler extensions, built with zero warnings under the strict
flags in `build/check-compile.sh`.

## Layout

| Folder | What |
|---|---|
| `src/Imaging/Codecs/` | `BmpCodec`, `GifCodec`, `JpegCodec`, `JpegFast`, `JpegNeon`, `PngCodec`, `QoiCodec` |
| `src/Imaging/Core/` | `Adler32`, `ByteReader`, `ByteWriter`, `Crc32`, `ImageBuffer`, `ImageDecoderDispatch`, `ImageFrameSet`, `ZlibStreamCodec` |
| `src/Imaging/Resample/` | `ImageResampler` |
| `src/Imaging/ImagingDefs.h` | the shared definitions (`IMG_REASON_BYTES` among them) |
| `src/Imaging/vendor/zlib-1.3.1/` | zlib 1.3.1 as vendored, never edited here; its gz* and `infback.c` files are kept with the release but built by nothing |
| `src/Util/DebugTiming` | the fast encoder's stage timing, compiled only in a DEBUG build |
| `build/` | the build scripts; their output goes to `build/out/` |

## Building

From WSL (or any Linux shell), in this folder:

    sh build/check-compile.sh x86_64        native x86_64, scalar paths
    sh build/check-compile.sh armv7-neon    ARMv7 NEON (arm-linux-gnueabihf)

Each compiles every source, named one by one, to an object in
`build/out/<target>/` and links nothing: the library is meant to be compiled
into the program that uses it. Exit 0 means every object built with no
warning.

Switches a program may define: `DEBUG=1` compiles the DEBUG-only code (the
NEON self-checks, the stage timing); `JPEG_NO_NEON` keeps every JPEG stage
scalar on a NEON target, and `JPEG_NO_NEON_DCT` the forward DCT alone.

## The API

Documented in `API_Reference.md` in this folder (rendered as
`API_Reference.html`): every function under its heading, with the C
declarations and how they behave.
