# GraphicsEncDecLib — API Reference

A pure-managed C# image codec library. Five formats, both directions, plus a
resampler. No GDI+, no `System.Drawing`, no P/Invoke, no NuGet, no native
dependency of any kind.

**Its C twin, `GraphicsEncDecLibC`, is documented here too**: the same
functions under the same headings, each C# signature followed by its C one,
the rules that turn the one into the other in 4.5.

**Licence: MIT OR GPL-2.0-or-later, at the recipient's choice.** See `LICENSE`
in this folder for both texts and `GPL-2.0.txt` for the GPL in full. Copyright
(c) 2026 B. C. Services.

---

## 1. What it does

| Format | Decode | Encode |
|---|---|---|
| **PNG** | every bit depth (1/2/4/8/16), every color type (0/2/3/4/6), `tRNS` in both forms, Adam7 interlacing | the same set, including palettised and interlaced output |
| **JPEG** | baseline and **progressive**; grayscale, 4:4:4, 4:2:2, 4:2:0; CMYK, YCCK and raw-RGB four-component corners | baseline; grayscale, 4:4:4, 4:2:2, 4:2:0 |
| **BMP** | header sizes 12/40/56/108/124; 1/4/8-bit palettised and 16/24/32-bit direct; `BI_RGB`, `BI_BITFIELDS`, `BI_RLE8`, `BI_RLE4`; both row orders | 4/8-bit palettised (optionally RLE), 24-bit `BI_RGB`, 32-bit `BI_BITFIELDS` |
| **QOI** | full specification | full specification, byte-identical to the reference encoder on all eight reference images |
| **GIF** | 87a and 89a, LZW, interlacing, global and local tables, transparency, and **animation** with all four disposal methods | stills and **animation**, with an exact palette when the image fits one and an adaptive quantiser when it does not |
| **Resample** | — | five filters, both sample depths, all four channel counts, any ratio |

There is also a **format-agnostic dispatcher** that sniffs by magic bytes and
decodes whatever it finds.

> **Out of scope, deliberately:** TGA, PSD, HDR and PIC. Metadata (EXIF, ICC,
> text chunks) is skipped on read and not written. There is no streaming or
> incremental decode — every entry point takes and returns a `byte[]`.

---

## 2. Requirements and portability

- **C# 5.0 / .NET Framework 4.x**, buildable by `csc.exe` alone. No MSBuild, no
  `.csproj`, no package manager.
- **The library references `System.dll` and nothing else.** This is enforced by
  the build rather than asserted: the library compiles as its own assembly with
  only that reference, so a stray `System.Drawing` call is a compile error.
- **Runs under Mono on Linux.** That is the reason the library exists. It is
  built and its full test suite is run under Mono on every change.
- `/unsafe` is enabled in the supplied build scripts so a `fixed` pointer in an
  inner loop needs no build change. No current code uses one.

---

## 3. Consuming the library

**Copy the source in.** This library is distributed as C# source, not as a
binary, and the intended use is to mirror the files into your own tree and own
that copy. Nothing needs to be installed and nothing is loaded at run time.

What you need:

```
src\Core\Adler32.cs              src\Codecs\BmpCodec.cs
src\Core\ByteReader.cs           src\Codecs\GifCodec.cs
src\Core\ByteWriter.cs           src\Codecs\JpegCodec.cs
src\Core\Crc32.cs                src\Codecs\PngCodec.cs
src\Core\ImageBuffer.cs          src\Codecs\QoiCodec.cs
src\Core\ImageDecoderDispatch.cs
src\Core\ImageFrameSet.cs        src\Resample\ImageResampler.cs
src\Core\ZlibDeflate.cs
src\Core\ZlibInflate.cs
src\Core\ZlibStreamCodec.cs
```

**Sixteen files. They are self-contained**: the only dependency any of them has
is on the others and on `System.dll`. Each codec is one file carrying both
directions, so a consumer needing only PNG can take `PngCodec.cs` plus `src\Core\`
and drop the rest.

Everything lives in namespace **`GraphicsEncDec`**.

`compile-lib.bat` (Windows, `csc.exe`) and `compile-lib.sh` (Linux, `mcs`) are
supplied as worked examples. Each builds the library and nothing else, from the
sixteen files above and no others. Neither globs: every source file is named
explicitly, so a file added to the tree and not to the script is not compiled.

---

## 4. Conventions you need before reading anything else

### 4.1 The failure contract

**Every fallible call returns `bool`, writes its result to an `out` parameter,
and writes a human-readable explanation to `out string sReason`.**

```csharp
IMG_clsBuffer img;
string       sReason;

if (!PNG_clsCodec.PNG_TryDecode(arrFile, 0, arrFile.Length, out img, out sReason))
{
    Console.Error.WriteLine("decode failed: " + sReason);
    return;
}
```

- **A malformed image is data, not an error condition.** Corrupt input returns
  `false` with a reason; it never throws.
- **Exceptions are reserved for caller bugs** — a null buffer, an offset outside
  the array. Those are your fault, not the file's.
- **On `false`, the `out` value is undefined.** Do not read it.
- `sReason` is always non-empty on failure and is meant to be shown or logged.
  It names the specific field, offset or constraint that failed.

### 4.2 Naming

Every public symbol is globally unique — there is no overloading anywhere in
the library, and no two methods share a name. A search for a symbol returns its
definition and its real uses, nothing else.

Names are `GROUP_PascalName`. The group prefixes are:

| Prefix | Owner |
|---|---|
| `IMG_` | `IMG_clsBuffer` |
| `FRM_` | `FRM_clsFrameSet` |
| `IMGDEC_` | the format dispatcher |
| `PNG_`, `JPEG_`, `BMP_`, `QOI_`, `GIF_` | the five codecs |
| `RESAMP_` | the resampler |
| `CRC32_`, `ADLER_`, `ZLIB_` | the checksum and compression primitives |
| `BYTER_`, `BYTEW_` | `BYTER_clsReader` and `BYTEW_clsWriter` |
| `JPEGF_` | the fast JPEG encoder -- C only (`JpegFast.h`) |
| `JPEGN_` | the NEON stages -- C only (`JpegNeon.h`) |
| `DBGT_` | the timing hooks -- C only (`src/Util/DebugTiming.h`) |

Variables carry Hungarian type prefixes: `i` int, `b` bool, `s` string, `u`
unsigned, `f` float, `arr` array, `img` an `IMG_clsBuffer`, `opt` an options
object.

### 4.3 Options objects and `null`

Each encoder takes an options object. **Passing `null` is legal and means "use
the defaults"**, which keeps the common call short without an overload:

```csharp
QOI_clsCodec.QOI_TryEncode(img, null, out arrOut, out sReason);
```

To change one field, start from the factory rather than a bare constructor —
some fields have no valid zero:

```csharp
GIFOPT_clsEncodeOptions opt = GIF_clsCodec.GIF_DefaultEncodeOptions();
opt.GIFOPT_iPaletteSize = 16;
GIF_clsCodec.GIF_TryEncode(img, opt, out arrOut, out sReason);
```

> **A default-constructed `GIFOPT_clsEncodeOptions` is REFUSED.** `GIFOPT_iPaletteSize`
> has no "0 means default" sentinel — its documented range is 2 to 256 — so a
> zeroed object is rejected rather than silently read as 256. Use the factory or
> pass `null`.

### 4.4 The lossless / lossy line

**This is the single most important behavioural rule in the library, and it is
the same in every codec.**

- **A conversion that loses nothing is performed for you, silently.** Grayscale
  widened to RGB, an opaque alpha channel appended, 8-bit widened to 16-bit.
- **A conversion that loses something is REFUSED, with a reason.** Dropping an
  alpha channel, narrowing 16-bit to 8-bit, reducing more colors than a palette
  can hold, rounding a value that is not exactly representable.

The caller who wants a lossy conversion asks for it explicitly — by converting
the buffer first with `IMG_TryConvertChannels`, or by using an option that says
so. The encoder never decides on your behalf.

The one deliberate exception is GIF's quantiser, and it is only reachable
because `GIFOPT_iPaletteSize` and `GIFOPT_bDither` exist for you to ask with.

### 4.5 The C library — the same API in C

`GraphicsEncDecLibC` is this library's C twin (C99, `src/Imaging/Core`,
`Codecs` and `Resample`, one `.h` / `.c` pair for each `.cs` here): the same
codecs, the same function names and the same argument order, each C
function documented under the same heading as its C# twin. A C# signature
becomes its C twin by these rules:

- **Answers.** `bool` becomes `int`, `TRUE` or `FALSE`; an `out` value
  becomes a pointer the function writes (`int *piWidthOut`).
- **Reasons.** `out string sReason` becomes `char sReason[]`, a buffer of
  `IMG_REASON_BYTES` (512, `ImagingDefs.h`) bytes, or `NULL` for no text.
  There is no capacity argument.
- **No exceptions.** Where the C# throws for a caller's bug -- a null
  argument, an extent outside its array -- the C refuses it with `FALSE`
  and a reason; running out of memory is refused the same way.
- **Arrays.** An array with its length becomes ONE memory-buffer record
  passed by value, its parameter named `mbuf...`: `IMG_strctBytes` (made by
  `IMG_Bytes(p, n)`), `IMG_strctShorts`, `IMG_strctUShorts`,
  `IMG_strctInts`, `IMG_strctFloats` (`ImageBuffer.h`), and GIF's
  `GIF_strctEntries`. An output window is `mbufOut` with the same
  `iOutOffset, iOutCapacity` the C# takes.
- **Records.** A C# class becomes a struct (`IMG_strctBuffer`,
  `PNGOPT_strctEncodeOptions`); a record the library may fill with memory
  of its own has `..._Init` and `..._Release` functions, and an allocating
  function hands back memory the caller frees or releases.
- **Small fixed tables.** Where a C# argument may be null to use the
  calling thread's own copy, the C refuses a null and takes the caller's.

**Names that differ.** The C's `PNG_TryEncodeInto` and `JPEG_TryEncodeInto`,
which take the output window, are the C#'s `PNG_TryEncodeIntoWindow` and
`JPEG_TryEncodeIntoWindow`: those two C# names were already in use, so in
C# they stay, under their old signatures, as covers over a whole array,
with no C twin.

**Functions in one library only.** C only: the reusable zlib streams
(`ZLIB_strctStream`, `ZLIB_StreamSizes`, `ZLIB_TryOpenDeflater`,
`ZLIB_TryOpenInflater`, `ZLIB_TryDeflateWith`, `ZLIB_TryInflateWith`,
`ZLIB_CloseStream`), the fast JPEG encoder (`JPEGF_`, `JpegFast.h`), the
NEON stages (`JPEGN_`, `JpegNeon.h`), the timing hooks (`DBGT_`,
`src/Util/DebugTiming.h`), the records' `Init` / `Release` functions, and the NEON
self-checks, compiled into DEBUG builds only. C# only: the managed zlib
behind `ZLIB_TryDeflateInto` / `ZLIB_TryInflateInto` (`ZlibDeflate.cs`,
`ZlibInflate.cs`; the C wraps the vendored zlib 1.3.1); the two covers
above; `BYTEW_OverWindow` (a C window is a pointer and a length, so the C's
`BYTEW_OverBuffer` serves); `GIFT_clsEncodeTables`, and the factories
`GIFT_Create` and `JPEGTS_Create` (the C's GIF encode and JPEG decode take
those tables as buffers, 16.11 and 16.12; its `JPEGTS_strctTableStore`
record serves only the lower-level JPEG functions); and GIF's two
string-table converters, `GIF_StringsFromDictionary` and
`GIF_DictionaryFromStrings` (16.11). Each source file's head lists its own
one-library functions.

---

## 5. `IMG_clsBuffer` — the pixel type

Every decode produces one; every encode and resize consumes one.

```csharp
public sealed class IMG_clsBuffer
{
    public int      IMG_iWidth;           // pixels across, >= 1
    public int      IMG_iHeight;          // pixel rows, >= 1
    public int      IMG_iChannels;        // 1, 2, 3 or 4
    public int      IMG_iBitsPerSample;   // 8 or 16
    public byte[]   IMG_arrSamples8;      // live when 8-bit, else null
    public ushort[] IMG_arrSamples16;     // live when 16-bit, else null
}
```

```c
typedef struct IMG_strctBuffer
{
    int       IMG_iWidth;             // pixels across, >= 1
    int       IMG_iHeight;            // pixel rows, >= 1
    int       IMG_iChannels;          // 1, 2, 3 or 4
    int       IMG_iBitsPerSample;     // 8 or 16
    uint8_t  *IMG_pSamples8;          // live when 8-bit, else NULL
    uint16_t *IMG_pSamples16;         // live when 16-bit, else NULL
    int       IMG_iSamples8Length;    // the 8-bit array's length, in samples
    int       IMG_iSamples16Length;   // the 16-bit array's length, in samples
    int       IMG_bOwnsSamples8;      // IMG_Release frees the 8-bit array
    int       IMG_bOwnsSamples16;     // IMG_Release frees the 16-bit array
    int       IMG_bOwnsRecord;        // IMG_Release frees the record itself
} IMG_strctBuffer;
```

**C:** a C array carries no length, so the record holds each sample array's
length beside it, and three owner flags say what `IMG_Release` frees -- so a
record may lie over the caller's own storage (`IMG_Init`, then the pointers
and lengths set) and be released safely.

**Samples are interleaved, row-major, top row first, no padding between rows.**
A pixel's channels are adjacent. There is no stride to account for: a row is
exactly `IMG_iWidth * IMG_iChannels` samples.

**Exactly one sample array is non-null.** That is the type's central invariant.
Check `IMG_iBitsPerSample` and use the matching array; never assume 8-bit.

### 5.1 Channel counts

| Constant | Value | Layout |
|---|---|---|
| `IMG_CHANNELS_GRAY` | 1 | luminance |
| `IMG_CHANNELS_GRAY_ALPHA` | 2 | luminance, alpha |
| `IMG_CHANNELS_RGB` | 3 | red, green, blue |
| `IMG_CHANNELS_RGBA` | 4 | red, green, blue, alpha |

**Alpha is STRAIGHT, not premultiplied**, everywhere in this library. A decoded
image's color channels are the real color, whatever the alpha says.

| Constant | Value |
|---|---|
| `IMG_BITS_8` | 8 |
| `IMG_BITS_16` | 16 |
| `IMG_OPAQUE_8` | 255 |
| `IMG_OPAQUE_16` | 65535 |
| `IMG_MAX_DIMENSION` | 16777216 |

### 5.2 Methods

```csharp
bool   IMG_TryAllocate(int iWidth, int iHeight, int iChannels,
                       int iBitsPerSample,
                       out IMG_clsBuffer imgOut, out string sReason);
bool   IMG_TryValidate(IMG_clsBuffer imgIn, out string sReason);
int    IMG_SampleCount(IMG_clsBuffer imgIn);
int    IMG_RowStride(IMG_clsBuffer imgIn);
int    IMG_SampleIndex(IMG_clsBuffer imgIn, int iX, int iY, int iChannel);
bool   IMG_TryConvertChannels(IMG_clsBuffer imgIn, int iNewChannels,
                              out IMG_clsBuffer imgOut, out string sReason);
```

```c
void IMG_Init(IMG_strctBuffer *img);
int  IMG_TryAllocate(int iWidth, int iHeight, int iChannels, int iBitsPerSample,
                     IMG_strctBuffer **ppImgOut, char sReason[]);
int  IMG_TryValidate(const IMG_strctBuffer *imgIn, char sReason[]);
int  IMG_SampleCount(const IMG_strctBuffer *imgIn);
int  IMG_RowStride(const IMG_strctBuffer *imgIn);
int  IMG_SampleIndex(const IMG_strctBuffer *imgIn, int iX, int iY, int iChannel);
int  IMG_TryConvertChannels(const IMG_strctBuffer *imgIn, int iNewChannels,
                            IMG_strctBuffer **ppImgOut, char sReason[]);
void IMG_Release(IMG_strctBuffer **ppImg);
```

**C:** `IMG_TryAllocate` and `IMG_TryConvertChannels` hand back a record the
caller releases with `IMG_Release`, which frees what the owner flags name and
sets the caller's pointer to NULL; `IMG_Init` zeroes a record the caller
holds. The buffer forms of the conversion are in 16.7.

**`IMG_TryAllocate`** allocates a zero-filled buffer. It refuses a dimension
below 1 or above `IMG_MAX_DIMENSION`, a channel count outside 1 to 4, a bit
depth other than 8 or 16, and any geometry whose total sample count would
overflow a 32-bit int. That overflow check is the reason to use it rather than
building the object by hand.

**`IMG_TryValidate`** checks a buffer you built or modified yourself: the
dimensions, the channel count, the depth, that exactly one sample array is live,
and that its length matches the geometry exactly.

**`IMG_SampleCount`** is `width * height * channels`. **`IMG_RowStride`** is
`width * channels` — both in SAMPLES, not bytes; at 16 bits a sample is two
bytes.

**`IMG_SampleIndex`** computes the index of one channel of one pixel. It does no
bounds checking, so it is safe to use in a loop you have already bounded.

**`IMG_TryConvertChannels`** is the lossy-conversion escape hatch. It performs
all twelve conversions between the four channel counts, at either depth:

| From → to | Behaviour |
|---|---|
| gray → gray+alpha, RGB → RGBA | appends an opaque alpha channel |
| gray → RGB / RGBA | replicates luminance into all three color channels |
| gray+alpha → RGBA | replicates, alpha preserved |
| RGB / RGBA → gray | luminance-weighted, `(77 R + 150 G + 29 B) >> 8` |
| RGBA → RGB, gray+alpha → gray | **drops the alpha channel** |

This is the one place in the library where information is discarded without
complaint, because calling it is the caller saying so.

---

## 6. `FRM_clsFrameSet` — animation

```csharp
public sealed class FRM_clsFrameSet
{
    public IMG_clsBuffer[] FRM_arrFrames;      // fully composited frames
    public int[]         FRM_arrDelaysMs;    // delay BEFORE showing frame i
    public int           FRM_iLoopCount;     // FRM_LOOP_FOREVER, or a play count
}

public const int FRM_LOOP_FOREVER = 0;
public const int FRM_MAX_FRAMES   = 20000;

bool FRM_TryValidate(FRM_clsFrameSet frmIn, out string sReason);
int  FRM_FrameCount(FRM_clsFrameSet frmIn);
```

```c
typedef struct FRM_strctFrameSet
{
    IMG_strctBuffer **FRM_ppFrames;     // fully composited frames
    int              *FRM_piDelaysMs;   // delay BEFORE showing frame i
    int               FRM_iFrameCount;  // entries in FRM_ppFrames
    int               FRM_iDelayCount;  // entries in FRM_piDelaysMs
    int               FRM_iLoopCount;   // FRM_LOOP_FOREVER, or a play count
    int               FRM_bOwnsImages;  // FRM_Release releases each frame
    int               FRM_bOwnsFrames;  // FRM_Release frees the frame array
    int               FRM_bOwnsDelays;  // FRM_Release frees the delay array
    int               FRM_bOwnsRecord;  // FRM_Release frees the record itself
} FRM_strctFrameSet;

#define FRM_LOOP_FOREVER 0
#define FRM_MAX_FRAMES   20000

void FRM_Init(FRM_strctFrameSet *frm);
int  FRM_TryValidate(const FRM_strctFrameSet *frmIn, char sReason[]);
int  FRM_FrameCount(const FRM_strctFrameSet *frmIn);
void FRM_Release(FRM_strctFrameSet **ppFrm);
```

**C:** the two arrays carry their counts beside them, and the owner flags say
what `FRM_Release` frees, as for a picture (5).

**Frames are fully composited, not deltas.** Every frame is a complete image of
the same size, with disposal already applied and transparency resolved. You can
display `FRM_arrFrames[n]` directly without knowing anything about the frame
before it. **Every frame owns its own pixel array** — they are not views onto a
shared canvas.

**`FRM_arrDelaysMs[i]` is the delay before frame `i` is shown**, in milliseconds.
`FRM_arrFrames` and `FRM_arrDelaysMs` always have the same length.

`FRM_TryValidate` requires at least one frame, matching array lengths, every
frame the same dimensions and channel count, and a frame count within
`FRM_MAX_FRAMES`. That cap exists because a small file can declare an enormous
canvas and repeat a tiny frame, so the memory cost is frames times canvas and
nothing in the file's own size bounds it.

---

## 7. Decoding

### 7.1 The five decoders

All five share one shape:

```csharp
bool PNG_TryDecode (byte[] arrData, int iOffset, int iLength,
                    out IMG_clsBuffer imgOut, out string sReason);
bool JPEG_TryDecode(byte[] arrData, int iOffset, int iLength,
                    out IMG_clsBuffer imgOut, out string sReason);
bool BMP_TryDecode (byte[] arrData, int iOffset, int iLength,
                    out IMG_clsBuffer imgOut, out string sReason);
bool QOI_TryDecode (byte[] arrData, int iOffset, int iLength,
                    out IMG_clsBuffer imgOut, out string sReason);
bool GIF_TryDecode (byte[] arrData, int iOffset, int iLength,
                    out IMG_clsBuffer imgOut, out string sReason);
```

```c
int PNG_TryDecode (IMG_strctBytes mbufData, int iOffset, int iLength,
                   IMG_strctBuffer **ppImgOut, char sReason[]);
int JPEG_TryDecode(IMG_strctBytes mbufData, int iOffset, int iLength,
                   IMG_strctBuffer **ppImgOut, char sReason[]);
int BMP_TryDecode (IMG_strctBytes mbufData, int iOffset, int iLength,
                   IMG_strctBuffer **ppImgOut, char sReason[]);
int QOI_TryDecode (IMG_strctBytes mbufData, int iOffset, int iLength,
                   IMG_strctBuffer **ppImgOut, char sReason[]);
int GIF_TryDecode (IMG_strctBytes mbufData, int iOffset, int iLength,
                   IMG_strctBuffer **ppImgOut, char sReason[]);
```

**C:** each hands back a new picture the caller releases with `IMG_Release`.

`iOffset` and `iLength` describe a **window** into `arrData`. The image need not
start at index 0 and need not run to the end — which is the case that matters
when a thumbnail is embedded inside a larger file.

**The decoded buffer carries the FILE's channel count and depth, not a
convenient one.** A grayscale PNG decodes to one channel; a 16-bit PNG decodes to
16-bit. Nothing is widened for you. If you want a specific shape, ask for it
with `IMG_TryConvertChannels` afterwards — which keeps the conversion visible at
your call site instead of hidden in five codecs.

**`GIF_TryDecode` returns frame 0** of an animation, composited. For every frame,
use `GIF_TryDecodeFrames`.

### 7.2 The cheap header readers

```csharp
bool PNG_TryReadHeader (byte[] arrData, int iOffset, int iLength,
                        out PNGH_clsHeader hdrOut,  out string sReason);
bool JPEG_TryReadHeader(byte[] arrData, int iOffset, int iLength,
                        out JPEGH_clsHeader hdrOut, out string sReason);
```

```c
int PNG_TryReadHeader (IMG_strctBytes mbufData, int iOffset, int iLength,
                       PNGH_strctHeader *hdrOut, char sReason[]);
int JPEG_TryReadHeader(IMG_strctBytes mbufData, int iOffset, int iLength,
                       JPEGH_strctHeader **ppHdrOut, char sReason[]);
```

**C:** PNG's header is filled into the caller's record; JPEG's, which carries
its component records, is handed back new, for `JPEGH_Release`.

These read the header and stop. **Use them when you are choosing an image by
size before committing to decoding it** — picking the right thumbnail out of a
set, or rejecting something too large before allocating for it.

They are not merely fast; they are also strict. A file whose Huffman or
quantisation tables are corrupt is refused by `JPEG_TryReadHeader` even though
it never decodes a pixel, because reporting a size for an image that cannot be
decoded is worse than useless to a caller deciding whether to fetch it.

`PNGH_clsHeader` carries width, height, bit depth, color type, interlace method, and
the derived `PNGH_iSamplesPerPixel`, `PNGH_bIsPalettised` and `PNGH_bHasAlpha`.

`JPEGH_clsHeader` carries width, height, precision, component count, the progressive
flag, per-component sampling factors, the derived MCU geometry, the restart
interval, and the JFIF and Adobe-transform flags.

BMP and QOI have no header-only reader; their full decode is cheap.

### 7.3 Animation

```csharp
bool GIF_TryDecodeFrames(byte[] arrData, int iOffset, int iLength,
                         out FRM_clsFrameSet frmOut, out string sReason);
```

```c
int GIF_TryDecodeFrames(IMG_strctBytes mbufData, int iOffset, int iLength,
                        FRM_strctFrameSet **ppFrmOut, char sReason[]);
```

**C:** the set is handed back new, for `FRM_Release`.

Returns every frame, composited, with delays and the loop count. Frame 0 equals
what `GIF_TryDecode` returns for the same file.

### 7.4 The dispatcher

```csharp
bool   IMGDEC_TrySniffFormat  (byte[] arrData, int iOffset, int iLength,
                               out int iFormatOut, out string sReason);
bool   IMGDEC_TryDecodeAny    (byte[] arrData, int iOffset, int iLength,
                               out IMG_clsBuffer imgOut, out string sReason);
bool   IMGDEC_TryValidateWindow(byte[] arrData, int iOffset, int iLength,
                               out string sReason);
string IMGDEC_FormatName      (int iFormat);
```

```c
int   IMGDEC_TrySniffFormat   (IMG_strctBytes mbufData, int iOffset, int iLength,
                               int *piFormatOut, char sReason[]);
int   IMGDEC_TryDecodeAny     (IMG_strctBytes mbufData, int iOffset, int iLength,
                               IMG_strctBuffer **ppImgOut, char sReason[]);
int   IMGDEC_TryValidateWindow(IMG_strctBytes mbufData, int iOffset, int iLength,
                               char sReason[]);
char *IMGDEC_FormatName       (int iFormat, char sName[], int iNameCapacity);
```

**C:** `IMGDEC_FormatName` writes the name into the caller's `sName` of
`iNameCapacity` bytes and returns it.

| Constant | Value |
|---|---|
| `IMGDEC_FORMAT_UNKNOWN` | 0 |
| `IMGDEC_FORMAT_PNG` | 1 |
| `IMGDEC_FORMAT_JPEG` | 2 |
| `IMGDEC_FORMAT_BMP` | 3 |
| `IMGDEC_FORMAT_QOI` | 4 |
| `IMGDEC_FORMAT_GIF` | 5 |

**Sniffing is by magic bytes only, never by file extension** — an extension does
not exist inside a base64 blob and is not trustworthy where it does exist.

`IMGDEC_TryDecodeAny` is what to call when you hold "some image" and do not care
which format it is. All five formats both sniff and decode.

---

## 8. Encoding

All five encoders share one shape:

```csharp
bool PNG_TryEncode (IMG_clsBuffer imgIn, PNGOPT_clsEncodeOptions  optIn,
                    out byte[] arrOut, out string sReason);
bool JPEG_TryEncode(IMG_clsBuffer imgIn, JPEGOPT_clsEncodeOptions optIn,
                    out byte[] arrOut, out string sReason);
bool BMP_TryEncode (IMG_clsBuffer imgIn, BMPOPT_clsEncodeOptions  optIn,
                    out byte[] arrOut, out string sReason);
bool QOI_TryEncode (IMG_clsBuffer imgIn, QOIOPT_clsEncodeOptions  optIn,
                    out byte[] arrOut, out string sReason);
bool GIF_TryEncode (IMG_clsBuffer imgIn, GIFOPT_clsEncodeOptions  optIn,
                    out byte[] arrOut, out string sReason);

bool GIF_TryEncodeFrames(FRM_clsFrameSet frmIn, GIFOPT_clsEncodeOptions optIn,
                         out byte[] arrOut, out string sReason);
```

```c
int PNG_TryEncode (const IMG_strctBuffer *imgIn, const PNGOPT_strctEncodeOptions *optIn,
                   uint8_t **ppDataOut, int *piLengthOut, char sReason[]);
int JPEG_TryEncode(const IMG_strctBuffer *imgIn, const JPEGOPT_strctEncodeOptions *optIn,
                   uint8_t **ppOut, int *piLengthOut, char sReason[]);
int BMP_TryEncode (const IMG_strctBuffer *imgIn, const BMPOPT_strctEncodeOptions *optIn,
                   uint8_t **ppDataOut, int *piLengthOut, char sReason[]);
int QOI_TryEncode (const IMG_strctBuffer *imgIn, const QOIOPT_strctEncodeOptions *optIn,
                   uint8_t **ppDataOut, int *piLengthOut, char sReason[]);
int GIF_TryEncode (const IMG_strctBuffer *imgIn, const GIFOPT_strctEncodeOptions *optIn,
                   uint8_t **ppOut, int *piOutLength, char sReason[]);

int GIF_TryEncodeFrames(const FRM_strctFrameSet *frmIn, const GIFOPT_strctEncodeOptions *optIn,
                        uint8_t **ppOut, int *piOutLength, char sReason[]);
```

**C:** the file is handed back in a new array with its length, the caller's to
`free()`; a NULL `optIn` means the defaults, as in C#.

And each has a factory:

```csharp
PNGOPT_clsEncodeOptions  PNG_DefaultEncodeOptions();
JPEGOPT_clsEncodeOptions JPEG_DefaultEncodeOptions();
BMPOPT_clsEncodeOptions  BMP_DefaultEncodeOptions();
QOIOPT_clsEncodeOptions  QOI_DefaultEncodeOptions();
GIFOPT_clsEncodeOptions  GIF_DefaultEncodeOptions();
```

```c
PNGOPT_strctEncodeOptions  PNG_DefaultEncodeOptions(void);
JPEGOPT_strctEncodeOptions JPEG_DefaultEncodeOptions(void);
BMPOPT_strctEncodeOptions  BMP_DefaultEncodeOptions(void);
QOIOPT_strctEncodeOptions  QOI_DefaultEncodeOptions(void);
GIFOPT_strctEncodeOptions  GIF_DefaultEncodeOptions(void);
```

**C:** each returns the options record by value; its fields have the C#'s names,
a `bool` field an `int` holding `TRUE` or `FALSE`.

### 8.1 PNG

```csharp
public sealed class PNGOPT_clsEncodeOptions
{
    public int  PNGOPT_iCompressionLevel;   // 0 none, 1 fastest, 6 default, 9 smallest
    public bool PNGOPT_bInterlace;          // true writes Adam7
    public int  PNGOPT_iBitDepth;           // 1..16; 0 matches the source buffer
    public int  PNGOPT_iColorType;          // PNG_COLOR_*; 0 matches the source buffer
}
```

```c
typedef struct PNGOPT_strctEncodeOptions
{
    int PNGOPT_iCompressionLevel;   // 0 none, 1 fastest, 6 default, 9 smallest
    int PNGOPT_bInterlace;          // TRUE writes Adam7
    int PNGOPT_iBitDepth;           // 1..16; 0 matches the source buffer
    int PNGOPT_iColorType;          // PNG_COLOR_*; 0 matches the source buffer
} PNGOPT_strctEncodeOptions;
```

Defaults: level **6**, no interlace, depth and color type matched to the source.

| Color type | Constant | Depths accepted |
|---|---|---|
| 0 grayscale | `PNG_COLOR_GRAY` | 1, 2, 4, 8, 16 |
| 2 truecolor | `PNG_COLOR_RGB` | 8, 16 |
| 3 palette | `PNG_COLOR_PALETTE` | 1, 2, 4, 8 |
| 4 gray+alpha | `PNG_COLOR_GRAY_ALPHA` | 8, 16 |
| 6 RGBA | `PNG_COLOR_RGBA` | 8, 16 |

**The output shape follows the INPUT shape, never the pixel values.** A
four-channel buffer whose alpha happens to be 255 everywhere is still written as
RGBA. That means you can predict the output without inspecting the pixels, and
an encode-decode round trip returns the same channel count you started with. If
you want the smaller file, convert the buffer down first.

**`PNGOPT_iColorType = 0` means "match the source"**, which collides with
`PNG_COLOR_GRAY = 0` only in appearance: the request it would otherwise express —
grayscale from a buffer that is not already grayscale — is a lossy narrowing this
encoder refuses anyway.

**Palette output picks the narrowest index depth that fits** when
`PNGOPT_iBitDepth` is 0, because the palette is exact and a narrow index is
exactly as lossless as a wide one. An explicit depth is honoured when it fits and
refused when it is too narrow.

**Sub-byte grayscale output requires every sample to be exactly representable**
at that depth. It is not rounded for you. In practice this is less strict than it
sounds: an image decoded from a sub-byte PNG has samples that are multiples of
the replication step by construction, so decode-then-re-encode is the identity.

**More distinct colors than the palette can name is refused**, not quantised.

### 8.2 JPEG

```csharp
public sealed class JPEGOPT_clsEncodeOptions
{
    public int JPEGOPT_iQuality;       // 1..100
    public int JPEGOPT_iSubsampling;   // JPEG_SUBSAMPLE_444 / _422 / _420
}
```

```c
typedef struct JPEGOPT_strctEncodeOptions
{
    int JPEGOPT_iQuality;       // 1..100
    int JPEGOPT_iSubsampling;   // JPEG_SUBSAMPLE_444 / _422 / _420
} JPEGOPT_strctEncodeOptions;
```

Defaults: quality **90**, **4:4:4**.

| Constant | Value |
|---|---|
| `JPEG_QUALITY_MIN` | 1 |
| `JPEG_QUALITY_MAX` | 100 |
| `JPEG_QUALITY_DEFAULT` | 90 |
| `JPEG_SUBSAMPLE_444` | 0 |
| `JPEG_SUBSAMPLE_422` | 1 |
| `JPEG_SUBSAMPLE_420` | 2 |

Quality scales the Annex K quantisation tables. Output is always baseline
(SOF0) — this library decodes progressive JPEG but does not write it.

**A one- or three-channel buffer encodes. Two or four channels are REFUSED**,
naming the alpha: JPEG has no transparency and dropping it silently is exactly
the narrowing described in §4.4. Convert with `IMG_TryConvertChannels` if that is
what you want.

**16-bit input is refused permanently** — baseline JPEG is an 8-bit format.

**Subsampling a grayscale image is refused** rather than ignored; there is no
chroma to reduce.

Chroma is **box-averaged** on the way down, not point-sampled.

### 8.3 BMP

```csharp
public sealed class BMPOPT_clsEncodeOptions
{
    public int  BMPOPT_iBitsPerPixel;   // 4, 8, 24 or 32
    public bool BMPOPT_bRleCompress;    // true writes BI_RLE8 / BI_RLE4
    public bool BMPOPT_bTopDown;        // true writes a negative-height DIB
}
```

```c
typedef struct BMPOPT_strctEncodeOptions
{
    int BMPOPT_iBitsPerPixel;   // 4, 8, 24 or 32
    int BMPOPT_bRleCompress;    // TRUE writes BI_RLE8 / BI_RLE4
    int BMPOPT_bTopDown;        // TRUE writes a negative-height DIB
} BMPOPT_strctEncodeOptions;
```

Defaults: **24**-bit, no RLE, bottom-up.

- 24-bit writes `BI_RGB`; 32-bit writes `BI_BITFIELDS` with a `BITMAPV4HEADER`.
- 4- and 8-bit write a palettised file, optionally RLE-compressed.
  `BMPOPT_bRleCompress` requires 4 or 8 bits.
- **The palette is exact.** More distinct colors than the depth can name is
  refused, not quantised.
- **An RGBA source asked for 24-bit is refused**, because that drops the alpha.
- **16-bit input is refused.**
- Top-down RLE is refused — the format itself forbids the combination.

### 8.4 QOI

```csharp
public sealed class QOIOPT_clsEncodeOptions
{
    public int QOIOPT_iColorspace;   // QOI_SRGB_LINEAR_ALPHA (0) or QOI_LINEAR (1)
}
```

```c
typedef struct QOIOPT_strctEncodeOptions
{
    int QOIOPT_iColorspace;   // QOI_SRGB_LINEAR_ALPHA (0) or QOI_LINEAR (1)
} QOIOPT_strctEncodeOptions;
```

Default: `QOI_SRGB_LINEAR_ALPHA`.

QOI is lossless. The format itself stores only RGB or RGBA, so **a grayscale
buffer is WIDENED for you** — 1 channel becomes RGB, 2 becomes RGBA — which is
lossless and therefore silent, per §4.4. **16-bit input is refused**; QOI is an
8-bit format.

The colorspace byte is metadata: it is written to the header and returned on
decode, and changes no pixel.

### 8.5 GIF

```csharp
public sealed class GIFOPT_clsEncodeOptions
{
    public int  GIFOPT_iPaletteSize;   // 2..256, rounded up to a power of two
    public bool GIFOPT_bDither;        // Floyd-Steinberg, quantised path only
    public int  GIFOPT_iLoopCount;     // 0..65535, or GIFOPT_LOOP_FROM_FRAMES
    public int  GIFOPT_iTransparency;  // GIF_TRANSPARENCY_*
}
```

```c
typedef struct GIFOPT_strctEncodeOptions
{
    int GIFOPT_iPaletteSize;    // 2..256, rounded up to a power of two
    int GIFOPT_bDither;         // Floyd-Steinberg, quantised path only
    int GIFOPT_iLoopCount;      // 0..65535, or GIFOPT_LOOP_FROM_FRAMES
    int GIFOPT_iTransparency;   // GIF_TRANSPARENCY_*
} GIFOPT_strctEncodeOptions;
```

Defaults: **256** entries, no dither, `GIFOPT_LOOP_FROM_FRAMES`, and
`GIF_TRANSPARENCY_AUTO`.

**`GIFOPT_iPaletteSize` counts TABLE ENTRIES, not usable colors.** A reserved
transparent index comes out of that budget, so 16 entries with an index reserved
gives fifteen colors. Entries is what the format's own size field expresses and
what a caller managing file size cares about.

**The exact palette is always tried first.** An image whose colors fit the table
is encoded losslessly, byte for byte, and `GIFOPT_bDither` has no effect on it —
an exact palette approximates nothing, so there is no error to diffuse. Only when
the image does not fit does the adaptive quantiser run.

| `GIFOPT_iTransparency` | Value | Meaning |
|---|---|---|
| `GIF_TRANSPARENCY_AUTO` | 0 | **Default.** Reserve an index only when the source needs one, or when animating and delta encoding would pay for it. |
| `GIF_TRANSPARENCY_NONE` | 1 | Never declare one, so every entry is a color. **Refused** when the source carries transparent pixels. Also disables delta encoding on an animation. |
| `GIF_TRANSPARENCY_RESERVE` | 2 | Always reserve index 0, even for a fully opaque still. |

`GIF_TRANSPARENCY_NONE` asked of an image that genuinely has holes is a refusal
rather than an override, for the reason in §4.4.

**Partial alpha is refused.** GIF has exactly one bit of transparency, so an
alpha of 128 cannot be written without deciding on your behalf whether that pixel
vanishes or becomes solid. The reason string **names the offending pixel's
coordinates**, so you do not have to search the image for the one bad sample.

> **The one exception to "lossless with an exact palette":** the color beneath a
> fully transparent pixel is not preserved and comes back as zero. Such a pixel is
> never drawn, so its RGB carries no information — and a real RGBA source can hold
> hundreds of different colors under alpha 0, which would exhaust the palette on
> pixels nobody can see. **The guarantee is exact in every VISIBLE sample:** alpha
> everywhere, and color wherever alpha is not zero.

#### Animation

`GIF_TryEncodeFrames` writes all frames with one shared global color table.

**`GIFOPT_iLoopCount` is read literally for any value from 0 to 65535, including
0, which means "loop forever".** The sentinel `GIFOPT_LOOP_FROM_FRAMES` (−1) is
the default and takes the count from `FRM_clsFrameSet.FRM_iLoopCount` instead —
which is what makes a decode-then-re-encode round trip preserve the original
count. Any other negative value is refused, as is anything above 65535.

**Delays must be a multiple of 10 ms.** GIF counts hundredths of a second, so
105 ms cannot be written, and rounding it would mean silently returning a
different animation from the one you handed in. The reason string names the
multiple to use.

Two encoding forms are chosen automatically. **Delta**: later frames are cropped
to the changed rectangle and unchanged pixels marked transparent, with disposal 1.
**Full canvas**: every frame covers the screen with disposal 2. The test is
whether a transparent hole ever *opens* between consecutive frames — if one does,
delta encoding cannot express it and the whole animation falls back to full
canvas.

---

## 9. Resampling

```csharp
bool RESAMP_TryResize(IMG_clsBuffer imgIn, int iNewWidth, int iNewHeight,
                      int iFilter, int iAlphaMode,
                      out IMG_clsBuffer imgOut, out string sReason);
```

```c
int RESAMP_TryResize(const IMG_strctBuffer *imgIn, int iNewWidth, int iNewHeight,
                     int iFilter, int iAlphaMode,
                     IMG_strctBuffer **ppImgOut, char sReason[]);
```

**C:** the result is handed back new, for `IMG_Release`.

| Filter | Value | Character |
|---|---|---|
| `RESAMP_FILTER_BOX` | 1 | a trapezoid with one-pixel ramps; a true box at integer ratios |
| `RESAMP_FILTER_TRIANGLE` | 2 | linear; bilinear when upsampling |
| `RESAMP_FILTER_CUBIC` | 3 | the cubic B-spline; smooth and deliberately blurring |
| `RESAMP_FILTER_CATMULLROM` | 4 | an interpolating cubic; sharp, and **exact at scale 1** |
| `RESAMP_FILTER_MITCHELL` | 5 | Mitchell-Netravali B=C=1/3; the usual compromise |

**There is no filter 0.** An uninitialised filter has no correct meaning, so it is
refused rather than quietly treated as box.

**For a photographic downscale, Catmull-Rom or Mitchell. For an upscale,
Triangle or Catmull-Rom. Box is for exact integer reductions.**

`TRIANGLE` and `CATMULLROM` reproduce the source exactly at scale 1; `CUBIC` and
`MITCHELL` do not, and must not — they are blurring kernels by design.

### 9.1 Alpha mode

| Constant | Value |
|---|---|
| `RESAMP_ALPHA_PREMULTIPLIED` | 0 — **the default** |
| `RESAMP_ALPHA_STRAIGHT` | 1 |

**Premultiplied is the default and is the right answer for coverage alpha.**
Color is multiplied by coverage on the way in and divided by it on the way out,
so an invisible pixel contributes no color to its visible neighbours.

Take an opaque white pixel beside a fully transparent black one, averaged 50/50:

| Mode | Result |
|---|---|
| `_STRAIGHT` | `(128,128,128,128)` — **grey**, a 127-count halo |
| `_PREMULTIPLIED` | `(255,255,255,128)` — **still white** |

**Use `_STRAIGHT` only when alpha is a MASK rather than coverage** — a selection
channel over real data, where the RGB beneath alpha 0 is meaningful and
premultiplying would destroy it.

Zero being a legal value here, where it is refused for `iFilter`, is deliberate:
an uninitialised alpha mode *does* have a correct meaning — the caller has not
thought about alpha, and the behaviour that is right when you have not thought
about it is premultiplied.

The mode is accepted and has no effect on 1- and 3-channel images, so a caller
resizing a mixed set need not vary the argument per image.

> **What premultiplying costs, so it is not rediscovered as a bug:** color
> channels become dependent on the alpha channel, so **"resizing RGBA equals
> resizing each channel alone" holds in `_STRAIGHT` mode and NOT in
> `_PREMULTIPLIED`.** What it does not cost is precision — the intermediate is
> float, so un-premultiplying recovers the original exactly rather than
> amplifying a quantisation error. **A wholly opaque picture** — every alpha
> sample at full scale — **takes the straight path in either mode**, so the two
> modes agree on it exactly (elsewhere premultiplied agrees with straight only
> to within float rounding, even where every contributor has the same alpha).

### 9.2 Behaviour

- **The result keeps the source's depth and channel count.** Resizing is a
  geometry operation; narrowing 16 bits to 8 on the way through would be a
  second, invisible decision.
- **A sample is rounded exactly once**, at the final write. The intermediate is
  float, which is what prevents two-pass banding on a gradient.
- **Both passes handle edges by folding** the out-of-range kernel weight back
  onto the clamped edge pixel, so a border is not darkened.
- Every degenerate geometry works: one pixel in, one pixel out, a single row or
  column, a row resized into a column, and extreme ratios in both directions.

---

## 10. Core primitives

These are public because they are genuinely reusable, and because the codecs
needed them built correctly anyway.

### 10.1 Checksums

```csharp
uint CRC32_Compute(byte[] arrData, int iOffset, int iLength);
uint CRC32_Begin();
uint CRC32_Update(uint uRunning, byte[] arrData, int iOffset, int iLength);
uint CRC32_Finish(uint uRunning);

uint ADLER_Compute(byte[] arrData, int iOffset, int iLength);
uint ADLER_Begin();
uint ADLER_Update(uint uRunning, byte[] arrData, int iOffset, int iLength);
```

```c
int      CRC32_Compute(IMG_strctBytes mbufData, int iOffset, int iLength,
                       uint32_t *puResult);
uint32_t CRC32_Begin(void);
int      CRC32_Update(uint32_t uRunning, IMG_strctBytes mbufData, int iOffset,
                      int iLength, uint32_t *puResult);
uint32_t CRC32_Finish(uint32_t uRunning);

int      ADLER_Compute(IMG_strctBytes mbufData, int iOffset, int iLength,
                       uint32_t *puResult);
uint32_t ADLER_Begin(void);
int      ADLER_Update(uint32_t uRunning, IMG_strctBytes mbufData, int iOffset,
                      int iLength, uint32_t *puResult);
```

**C:** a function that reads a buffer answers `TRUE` with the checksum in
`*puResult`, or `FALSE` for a null buffer or an extent outside it, where the
C# returns the value and throws.

CRC-32/ISO-HDLC, as PNG and zip use it: `CRC32_Compute("123456789")` is
`0xCBF43926`. Adler-32 is RFC 1950's.

The incremental trio exists because a PNG chunk's CRC covers the type bytes and
the data bytes but **not** the length field, and those are two separate spans.
`CRC32_Finish` applies the final inversion; do not skip it.

### 10.2 zlib

```csharp
bool ZLIB_TryDeflate(byte[] arrData, int iOffset, int iLength, int iLevel,
                     out byte[] arrOut, out string sReason);
bool ZLIB_TryInflate(byte[] arrData, int iOffset, int iLength, int iMaxOutput,
                     out byte[] arrOut, out string sReason);
```

```c
int ZLIB_TryDeflate(IMG_strctBytes mbufData, int iOffset, int iLength, int iLevel,
                    uint8_t **ppDataOut, int *piLengthOut, char sReason[]);
int ZLIB_TryInflate(IMG_strctBytes mbufData, int iOffset, int iLength, int iMaxOutput,
                    uint8_t **ppDataOut, int *piLengthOut, char sReason[]);
```

**C:** the result is a new array with its length, the caller's to `free()`, and
the compression is the vendored zlib 1.3.1 itself (4.5); the reusable streams
are in 16.2.

RFC 1950 framing over raw deflate that is the library's own both ways
(`ZlibDeflate.cs` and `ZlibInflate.cs`, transcoded from zlib 1.3.1, the same
code on every runtime, no framework compression): the streams are the C
library's byte for byte. `iLevel` is 0 to 9 -- 0 stored blocks, 1 and 2 zlib's
fast compressor, 3 to 9 its default lazy one (the C's two bands). The
compressor's working storage (about 260 KB) is made once per thread and reused.

**`iMaxOutput` is enforced DURING expansion, not after** — that is what makes it
a decompression-bomb guard rather than a post-hoc check. Pass the exact expected
size when you know it, as the PNG decoder does; the inflate then doubles as a
length check.

The Adler-32 trailer **is verified**. A payload that ends early is not refused
for that alone (the inflate takes the output so far as the whole when its input
runs out, as Mono's `DeflateStream` did), so the trailer is what catches a
damaged or cut-short payload. Data that is not valid deflate is refused with
zlib's own message: `inflate failed: zlib -3: invalid block type`, and the
like -- the C library's words.


### 10.3 Byte readers and writers

```csharp
BYTER_clsReader(byte[] arrData, int iOffset, int iLength);

int  BYTER_Remaining();               int  BYTER_Position();
bool BYTER_TrySeek(int iNewPos);      bool BYTER_TrySkip(int iCount);
bool BYTER_TryPeekU8 (out int iValueOut);
bool BYTER_TryReadU8 (out int iValueOut);
bool BYTER_TryReadU16BE(out int iValueOut);
bool BYTER_TryReadU16LE(out int iValueOut);
bool BYTER_TryReadU32BE(out uint uValueOut);
bool BYTER_TryReadU32LE(out uint uValueOut);
bool BYTER_TryReadBytes(int iCount, out byte[] arrValueOut);
bool BYTER_TryReadInto(byte[] arrDestIo, int iDestOffset, int iCount);
```

```c
int  BYTER_Init(BYTER_strctReader *rdr, IMG_strctBytes mbufData, int iOffset, int iLength);

int  BYTER_Remaining(const BYTER_strctReader *rdr);
int  BYTER_Position(const BYTER_strctReader *rdr);
int  BYTER_TrySeek(BYTER_strctReader *rdr, int iNewPos);
int  BYTER_TrySkip(BYTER_strctReader *rdr, int iCount);
int  BYTER_TryPeekU8 (const BYTER_strctReader *rdr, int *piValueOut);
int  BYTER_TryReadU8 (BYTER_strctReader *rdr, int *piValueOut);
int  BYTER_TryReadU16BE(BYTER_strctReader *rdr, int *piValueOut);
int  BYTER_TryReadU16LE(BYTER_strctReader *rdr, int *piValueOut);
int  BYTER_TryReadU32BE(BYTER_strctReader *rdr, uint32_t *puValueOut);
int  BYTER_TryReadU32LE(BYTER_strctReader *rdr, uint32_t *puValueOut);
int  BYTER_TryReadBytes(BYTER_strctReader *rdr, int iCount, uint8_t **ppValueOut);
int  BYTER_TryReadInto(BYTER_strctReader *rdr, IMG_strctBytes mbufDestIo,
                       int iDestOffset, int iCount);
void BYTER_Release(BYTER_strctReader *rdr);
```

**C:** the reader is a record the caller holds, `BYTER_Init` the constructor and
every function taking it first; `BYTER_TryReadBytes` hands back a new array
the caller frees.

**A failed read leaves the cursor untouched**, so a caller can report exactly
where parsing stopped.

```csharp
BYTEW_clsWriter(int iInitialCapacity);

int    BYTEW_Length();    byte[] BYTEW_Buffer();    byte[] BYTEW_ToArray();
void   BYTEW_WriteU8(int iValue);
void   BYTEW_WriteU16BE(int iValue);   void BYTEW_WriteU16LE(int iValue);
void   BYTEW_WriteU32BE(uint uValue);  void BYTEW_WriteU32LE(uint uValue);
void   BYTEW_WriteBytes(byte[] arrSrc, int iOffset, int iLength);
```

```c
int      BYTEW_Init(BYTEW_strctWriter *bw, int iInitialCapacity);
int      BYTEW_OverBuffer(BYTEW_strctWriter *bw, IMG_strctBytes mbufBuffer);

int      BYTEW_Length(const BYTEW_strctWriter *bw);
uint8_t *BYTEW_Buffer(const BYTEW_strctWriter *bw);
int      BYTEW_ToArray(const BYTEW_strctWriter *bw, uint8_t **ppDataOut, int *piLengthOut);
int      BYTEW_WriteU8(BYTEW_strctWriter *bw, int iValue);
int      BYTEW_WriteU16BE(BYTEW_strctWriter *bw, int iValue);
int      BYTEW_WriteU16LE(BYTEW_strctWriter *bw, int iValue);
int      BYTEW_WriteU32BE(BYTEW_strctWriter *bw, uint32_t uValue);
int      BYTEW_WriteU32LE(BYTEW_strctWriter *bw, uint32_t uValue);
int      BYTEW_WriteBytes(BYTEW_strctWriter *bw, IMG_strctBytes mbufSrc, int iOffset, int iLength);
void     BYTEW_Release(BYTEW_strctWriter *bw);
```

**C:** every write answers `TRUE`, or `FALSE` having written nothing -- an
invalid writer, a full fixed writer (one made by `BYTEW_OverBuffer`, its
`BYTEW_bOverflow` then set) or no memory -- where the C#'s writes return
nothing and throw. `BYTEW_ToArray`'s copy is the caller's to free, and
`BYTEW_Release` frees the writer's own growing buffer.

**`BYTEW_Buffer` exposes the live array** — it is not a copy, and its length is
the capacity, not the content length. Use `BYTEW_Length` for the latter and
`BYTEW_ToArray` when you want an owned copy. The live accessor exists so a PNG
encoder can checksum what it just wrote without copying the whole output per
chunk.

---

## 11. Accuracy and what "lossless" means per format

| Format | Guarantee |
|---|---|
| **PNG** | Lossless both ways. |
| **QOI** | Lossless both ways; the encoder reproduces the reference encoder byte for byte. |
| **BMP** | Lossless both ways. |
| **GIF** | Lossless **when the image fits the palette**, in every visible sample (see §8.5). Lossy when the quantiser runs — that is what you asked for. |
| **JPEG** | Lossy by construction, in both directions. |
| **Resample** | Lossy by construction; exact at scale 1 for the two interpolating filters. |

Every tolerance in this library's own test suite was **measured**, not chosen —
each constant was set to zero and the reported worst case read back. For context,
the decoder agrees with the platform decoder it was validated against to within
1 sample count on grayscale JPEG, 3 on 4:4:4 color, and 3 on 4:2:2 and 4:2:0
photographs. Progressive JPEG decodes **identically** to its baseline twin, at
tolerance zero.

---

## 12. Deviations from the reference sources

Each file names its own upstream in a lineage comment. Where this library
deliberately departs from that upstream, the file header records it as a
numbered DEVIATION. They are listed here because a reader diffing against the
original will find them and should find them explained.

| File | Deviation |
|---|---|
| `QoiCodec.cs` | Refuses a truncated file (the reference fills the remainder and returns success); verifies the 8-byte end marker (the reference ignores it); indexes a run's pixel on the encode side, which makes all eight reference images re-encode byte-identically. |
| `PngCodec.cs` | Refuses a palette index beyond the palette (the reference cannot — its palette is a fixed stack array, so an out-of-range index builds a pixel out of whatever was in memory). Treats the IHDR-derived size as an exact inflate cap rather than a backstop. |
| `JpegCodec.cs` | **Two**, both matching libjpeg-turbo 3.1.4's `h2v1_fancy_upsample` against a defect in the transcription source: the last interpolated output of the horizontal chroma upsampler weights the *nearer* sample by three (the source swaps the operands, which turns a monotonic input into a non-monotonic output), and the interior rounding bias alternates +1 / +2 by output parity, which is libjpeg's ordered dither. |
| `GifCodec.cs` | Walks the LZW prefix chain with an explicit stack rather than recursion — a C# stack overflow cannot be caught, so a crafted file would otherwise be fatal. Stores palette entries RGBA rather than BGRA, which removes a background-fill color swap present upstream. Implements "restore to previous" from the specification rather than the source's out-of-bounds frame arithmetic. Clears disposal 2 to **transparent** rather than to the background color, because that is what real readers do. Fixes an alpha read in the quantiser's pixel swap. |

---

## 13. Public-for-testability

Beyond the consumer API above, the library exposes a second, larger group of
symbols: chunk and marker walkers, the block decoder, the IDCT, the five chroma
resamplers, both halves of GIF's LZW, the quantiser's internals, and the
resampler's kernel and coefficient machinery.

**These are public so the test suite can drive them directly against
independently computed expectations** — the IDCT against the mathematical
definition of the transform, the chroma filters against hand-worked arithmetic,
the Huffman tables against a canonical reconstruction, the palette search against
an exhaustive scan. None of that is reachable through the top-level entry points.
The alternative, `InternalsVisibleTo`, would couple the library to the name of a
test assembly, which is a worse trade for code whose whole point is to be lifted
into another project.

**They are not part of the stable surface.** Treat everything in §5 through §10
as the API; treat this group as implementation that happens to be reachable. It
may change without notice.

---

## 14. Index of the consumer API

**Types:** `IMG_clsBuffer`, `FRM_clsFrameSet`, `PNGH_clsHeader`, `JPEGH_clsHeader`,
`JPEGC_clsComponent`, `PNGOPT_clsEncodeOptions`, `JPEGOPT_clsEncodeOptions`, `BMPOPT_clsEncodeOptions`,
`QOIOPT_clsEncodeOptions`, `GIFOPT_clsEncodeOptions`, `BYTER_clsReader`, `BYTEW_clsWriter`.

**Static classes:** `PNG_clsCodec`, `JPEG_clsCodec`, `BMP_clsCodec`,
`QOI_clsCodec`, `GIF_clsCodec`, `RESAMP_clsResampler`, `IMGDEC_clsDispatch`,
`CRC32_clsCrc32`, `ADLER_clsAdler32`, `ZLIB_clsStreamCodec`.

| Call | Section |
|---|---|
| `ADLER_Begin`, `ADLER_Compute`, `ADLER_Update` | 10.1 |
| `BMP_DefaultEncodeOptions`, `BMP_TryDecode`, `BMP_TryEncode` | 7.1, 8.3 |
| `BYTER_Position`, `BYTER_Remaining`, `BYTER_TryPeekU8`, `BYTER_TryReadBytes`, `BYTER_TryReadInto`, `BYTER_TryReadU8`, `BYTER_TryReadU16BE`, `BYTER_TryReadU16LE`, `BYTER_TryReadU32BE`, `BYTER_TryReadU32LE`, `BYTER_TrySeek`, `BYTER_TrySkip` | 10.3 |
| `BYTEW_Buffer`, `BYTEW_Length`, `BYTEW_ToArray`, `BYTEW_WriteBytes`, `BYTEW_WriteU8`, `BYTEW_WriteU16BE`, `BYTEW_WriteU16LE`, `BYTEW_WriteU32BE`, `BYTEW_WriteU32LE` | 10.3 |
| `CRC32_Begin`, `CRC32_Compute`, `CRC32_Finish`, `CRC32_Update` | 10.1 |
| `FRM_FrameCount`, `FRM_TryValidate` | 6 |
| `GIF_DefaultEncodeOptions`, `GIF_TryDecode`, `GIF_TryDecodeFrames`, `GIF_TryEncode`, `GIF_TryEncodeFrames` | 7.1, 7.3, 8.5 |
| `IMG_RowStride`, `IMG_SampleCount`, `IMG_SampleIndex`, `IMG_TryAllocate`, `IMG_TryConvertChannels`, `IMG_TryValidate` | 5.2 |
| `IMGDEC_FormatName`, `IMGDEC_TryDecodeAny`, `IMGDEC_TrySniffFormat`, `IMGDEC_TryValidateWindow` | 7.4 |
| `IMGDEC_TryMeasureDecodeAny`, `IMGDEC_TryDecodeAnyInto` | 16.13 |
| `JPEG_DefaultEncodeOptions`, `JPEG_TryDecode`, `JPEG_TryEncode`, `JPEG_TryReadHeader` | 7.1, 7.2, 8.2 |
| `JPEG_TryEncodeSizes`, `JPEG_TryEncodeIntoWindow`, `JPEG_TryEncodeInto`, and the byte writer's `BYTEW_OverBuffer` / `BYTEW_OverWindow` they use | 16 |
| `PNG_DefaultEncodeOptions`, `PNG_TryDecode`, `PNG_TryEncode`, `PNG_TryReadHeader` | 7.1, 7.2, 8.1 |
| `PNG_TryMeasureDecode`, `PNG_TryDecodeInto`, `PNG_TryMeasureDecodeWork`, `PNG_TryDecodeIntoWork`, `PNG_TryEncodeSizes`, `PNG_TryEncodeSizesWork`, `PNG_TryEncodeIntoWork`, `PNG_TryEncodeIntoWindow`, `PNG_TryEncodeInto`, `PNG_TryReadChunkBodyInto` | 16 |
| `QOI_DefaultEncodeOptions`, `QOI_TryDecode`, `QOI_TryEncode` | 7.1, 8.4 |
| `RESAMP_FilterName`, `RESAMP_IsKnownFilter`, `RESAMP_TryResize` | 9 |
| `RESAMP_AxisSizes`, `RESAMP_TryBuildAxisInto`, `RESAMP_ResizeScratchSizes`, `RESAMP_TryResizeInto` | 16 |
| `ZLIB_TryDeflate`, `ZLIB_TryInflate` | 10.2 |
| `ZLIB_DeflateBound`, `ZLIB_TryDeflateInto`, `ZLIB_TryInflateInto` | 16 |

The C library's own (4.5), each in its header:

| Call | Header |
|---|---|
| `ZLIB_StreamSizes`, `ZLIB_TryOpenDeflater`, `ZLIB_TryOpenInflater`, `ZLIB_TryDeflateWith`, `ZLIB_TryInflateWith`, `ZLIB_CloseStream` (16.2) | `ZlibStreamCodec.h` |
| `JPEGF_TryEncodeSizes`, `JPEGF_PrepareTables`, `JPEGF_TryEncodeRows`, `JPEGF_CheckNeon` (DEBUG only) | `JpegFast.h` |
| `JPEGN_BuildYCbCrPlanes`, `JPEGN_Downsample2x2`, `JPEGN_ForwardDct`, `JPEGN_LoadInteriorBlock`, `JPEGN_PrepareQuant`, `JPEGN_QuantizeNatural` | `JpegNeon.h` |
| `DBGT_NowNs`, `DBGT_ClockReadNs`, `DBGT_ClearJpeg`, `DBGT_AddJpegStage`, `DBGT_EstimateJpegStageNs` | `src/Util/DebugTiming.h` |
| each record's `..._Init` and `..._Release` (`IMG_`, `FRM_`, `BYTER_`, `BYTEW_`, `RSMPA_`, `GIFS_`, `GIFE_`, `GIFQ_`, `JPEGH_` and the other JPEG records) | its codec's or type's |

Public for testability since this reference was first written (§13's group):
`BYTEW_GrowCapacity` (the capacity a `BYTEW_clsWriter` grows to -- doubled, then
halfway to the largest array, never less than needed) and
`JPEG_TryReadLaterScans` (a sequential frame's scans after its first, so a
component the first scan did not carry is filled from the scan that does, as
stb_image reads them).

---

## 15. Worked examples

**Decode anything, resize it to a thumbnail, write a PNG:**

```csharp
IMG_clsBuffer imgFull;
IMG_clsBuffer imgSmall;
byte[]      arrPng;
string      sReason;

if (!IMGDEC_clsDispatch.IMGDEC_TryDecodeAny(arrInput, 0, arrInput.Length,
                                              out imgFull, out sReason))
{
    return(false);
}

if (!RESAMP_clsResampler.RESAMP_TryResize(imgFull, 128, 128,
                                     RESAMP_clsResampler.RESAMP_FILTER_CATMULLROM,
                                     RESAMP_clsResampler.RESAMP_ALPHA_PREMULTIPLIED,
                                     out imgSmall, out sReason))
{
    return(false);
}

if (!PNG_clsCodec.PNG_TryEncode(imgSmall, null, out arrPng, out sReason))
{
    return(false);
}
```

**Pick an image by size without decoding it:**

```csharp
PNGH_clsHeader hdr;
string    sReason;

if (PNG_clsCodec.PNG_TryReadHeader(arrCandidate, 0, arrCandidate.Length,
                               out hdr, out sReason))
{
    if (hdr.PNGH_iWidth <= 512 && hdr.PNGH_iHeight <= 512)
    {
        /* small enough to be worth decoding */
    }
}
```

**Write a 16-color dithered GIF:**

```csharp
GIFOPT_clsEncodeOptions opt;
byte[]           arrGif;
string           sReason;

opt = GIF_clsCodec.GIF_DefaultEncodeOptions();
opt.GIFOPT_iPaletteSize = 16;
opt.GIFOPT_bDither      = true;

if (!GIF_clsCodec.GIF_TryEncode(img, opt, out arrGif, out sReason))
{
    return(false);
}
```

**Encode a JPEG at 4:2:0, handling an RGBA source:**

```csharp
JPEGOPT_clsEncodeOptions opt;
IMG_clsBuffer       imgRgb;
byte[]            arrJpeg;
string            sReason;

/* JPEG has no alpha and will not drop it silently, so ask explicitly. */
if (img.IMG_iChannels == IMG_clsBuffer.IMG_CHANNELS_RGBA)
{
    if (!IMG_clsBuffer.IMG_TryConvertChannels(img, IMG_clsBuffer.IMG_CHANNELS_RGB,
                                            out imgRgb, out sReason))
    {
        return(false);
    }
}
else
{
    imgRgb = img;
}

opt = JPEG_clsCodec.JPEG_DefaultEncodeOptions();
opt.JPEGOPT_iQuality     = 85;
opt.JPEGOPT_iSubsampling = JPEG_clsCodec.JPEG_SUBSAMPLE_420;

if (!JPEG_clsCodec.JPEG_TryEncode(imgRgb, opt, out arrJpeg, out sReason))
{
    return(false);
}
```

---

## 16. Caller-supplied buffers

**Every operation that needs working memory has a form that takes the
caller's buffers**, so a hot path -- a thumbnail renderer, a per-request
handler -- never allocates inside the library. The caller makes its buffers
once, reuses them for every image, and grows one only when an image needs
more. The names in the earlier sections are unchanged and behave exactly as
before: each is now a **cover** that allocates what it needs and calls the
buffer form below. Pick by need -- the covers for convenience, the buffer
forms where allocation matters.

### 16.1 The contract

- **One buffer per argument.** No workspace object: each buffer is its own
  explicit argument, as a C function would take it.
- **The size needed OR LARGER.** A buffer longer than the operation needs is
  accepted, so one buffer can serve images of different sizes; every walk
  counts what the operation needs (the picture's geometry, a stated length),
  never the array's `.Length`. A shorter buffer is refused, with the reason.
  **The one exception is an encoded output whose size is known only once it
  is written** -- zlib's deflate and the JPEG, QOI, BMP and GIF files: any capacity is taken,
  the sizing function's figure always suffices, and an output that does not
  fit is refused (never cut short), so the caller can retry larger.
- **A picture's SHAPE stays exact.** An `IMG_clsBuffer` passed in must have
  the width, height, channel count and depth the operation produces; its
  sample array may be longer than `IMG_SampleCount` says. `IMG_TryValidate`
  accepts such a picture.
- **The sizing functions say what to allocate.** Each buffer form has one,
  answering the size of every buffer it takes; allocate at least that.
- **Nothing is kept inside the library.** A buffer set belongs to one caller
  at a time; two threads each hold their own.
- **The PNG Work forms allocate nothing sized by the image.**
  `PNG_TryDecodeIntoWork` and `PNG_TryEncodeIntoWork` take every such buffer
  from the caller -- an interlaced (Adam7) file's pass buffer and stream, and
  on encode the widened copy and a palette's indices when the options ask
  for a shape other than the picture's own -- leaving only small fixed-size
  pieces (a palette's table, the chunk bodies) made inside. The older PNG
  forms stay, as covers that make those buffers themselves and handle every
  case as before.

### 16.2 zlib

```csharp
long ZLIB_DeflateBound(int iLength);
bool ZLIB_TryDeflateInto(byte[] arrData, int iOffset, int iLength, int iLevel,
                         byte[] arrOut, int iOutOffset, int iOutCapacity,
                         out int iWritten, out string sReason);
bool ZLIB_TryInflateInto(byte[] arrData, int iOffset, int iLength,
                         byte[] arrOut, int iOutOffset, int iOutCapacity,
                         out int iWritten, out bool bOverflow, out string sReason);
```

```c
int64_t ZLIB_DeflateBound(int iLength);
int ZLIB_TryDeflateInto(IMG_strctBytes mbufData, int iOffset, int iLength, int iLevel,
                        IMG_strctBytes mbufOut, int iOutOffset, int iOutCapacity,
                        int *piWritten, char sReason[]);
int ZLIB_TryInflateInto(IMG_strctBytes mbufData, int iOffset, int iLength,
                        IMG_strctBytes mbufOut, int iOutOffset, int iOutCapacity,
                        int *piWritten, int *pbOverflow, char sReason[]);
/* C only: a reusable stream over one arena the caller sizes once. */
int  ZLIB_StreamSizes(int iKind);
int  ZLIB_TryOpenDeflater(ZLIB_strctStream *strmOut, IMG_strctBytes mbufArena, char sReason[]);
int  ZLIB_TryOpenInflater(ZLIB_strctStream *strmOut, IMG_strctBytes mbufArena, char sReason[]);
int  ZLIB_TryDeflateWith(ZLIB_strctStream *strmIo, IMG_strctBytes mbufData, int iOffset,
                         int iLength, int iLevel, IMG_strctBytes mbufOut, int iOutOffset,
                         int iOutCapacity, int *piWritten, char sReason[]);
int  ZLIB_TryInflateWith(ZLIB_strctStream *strmIo, IMG_strctBytes mbufData, int iOffset,
                         int iLength, IMG_strctBytes mbufOut, int iOutOffset,
                         int iOutCapacity, int *piWritten, int *pbOverflow, char sReason[]);
void ZLIB_CloseStream(ZLIB_strctStream *strmIo);
```

**C:** the C wraps the vendored zlib 1.3.1, whose working memory zlib
itself allocates per call in the Into forms; a caller that compresses or
inflates repeatedly opens a stream over an arena it sizes once
(`ZLIB_StreamSizes`), and each `...With` call resets and reuses it, zlib
then allocating nothing. The streams' bytes are the Into forms' own.

`ZLIB_DeflateBound` is the largest complete stream `ZLIB_TryDeflateInto` can
make from `iLength` bytes; a buffer that size always holds it. A stream that
would not fit `iOutCapacity` is a refusal, never a short success. Its working
storage, like the inflate's, is made once per thread and reused.
`ZLIB_TryInflateInto` sets `bOverflow` when the output would pass
`iOutCapacity`, so a caller can grow and retry; `ZLIB_TryInflate`, the cover,
does exactly that, doubling up to its `iMaxOutput` limit (the decompression-
bomb refusal). `ZLIB_TryInflateInto`'s working storage -- the 32 KB window and
the code tables, about 39 KB -- is made the first time a thread inflates and
reused after (`[ThreadStatic]`), so in steady use it allocates nothing.

### 16.3 PNG decode

```csharp
bool PNG_TryMeasureDecode(byte[] arrData, int iOffset, int iLength,
                          out int iWidth, out int iHeight, out int iChannels,
                          out int iBitsPerSample, out int iIdatBytes,
                          out int iRawBytes, out int iStageSamples, out string sReason);
bool PNG_TryDecodeInto(byte[] arrData, int iOffset, int iLength,
                       byte[] arrIdat, byte[] arrRaw, byte[] arrStage8,
                       ushort[] arrStage16, IMG_clsBuffer imgOut, out string sReason);
bool PNG_TryMeasureDecodeWork(byte[] arrData, int iOffset, int iLength,
                              out int iWidth, out int iHeight, out int iChannels,
                              out int iBitsPerSample, out int iIdatBytes,
                              out int iRawBytes, out int iStageSamples,
                              out int iWorkBytes, out int iPassSamples, out string sReason);
bool PNG_TryDecodeIntoWork(byte[] arrData, int iOffset, int iLength,
                           byte[] arrIdat, byte[] arrRaw, byte[] arrStage8,
                           ushort[] arrStage16, byte[] arrWork, byte[] arrPass8,
                           ushort[] arrPass16, IMG_clsBuffer imgOut, out string sReason);
bool PNG_TryReadChunkBodyInto(BYTER_clsReader brIo, byte[] arrData, int iOffset,
                              uint uLength, uint uType,
                              byte[] arrOut, int iOutOffset, out string sReason);
```

```c
int PNG_TryMeasureDecode(IMG_strctBytes mbufData, int iOffset, int iLength,
                         int *piWidth, int *piHeight, int *piChannels,
                         int *piBitsPerSample, int *piIdatBytes, int *piRawBytes,
                         int *piStageSamples, char sReason[]);
int PNG_TryDecodeInto(IMG_strctBytes mbufData, int iOffset, int iLength,
                      IMG_strctBytes mbufIdat, IMG_strctBytes mbufRaw,
                      IMG_strctBytes mbufStage8, IMG_strctUShorts mbufStage16,
                      IMG_strctBuffer *imgOut, char sReason[]);
int PNG_TryMeasureDecodeWork(IMG_strctBytes mbufData, int iOffset, int iLength,
                             int *piWidth, int *piHeight, int *piChannels,
                             int *piBitsPerSample, int *piIdatBytes, int *piRawBytes,
                             int *piStageSamples, int *piWorkBytes, int *piPassSamples,
                             char sReason[]);
int PNG_TryDecodeIntoWork(IMG_strctBytes mbufData, int iOffset, int iLength,
                          IMG_strctBytes mbufIdat, IMG_strctBytes mbufRaw,
                          IMG_strctBytes mbufStage8, IMG_strctUShorts mbufStage16,
                          IMG_strctBytes mbufWork, IMG_strctBytes mbufPass8,
                          IMG_strctUShorts mbufPass16, IMG_strctBuffer *imgOut,
                          char sReason[]);
int PNG_TryReadChunkBodyInto(BYTER_strctReader *brIo, IMG_strctBytes mbufData, int iOffset,
                             uint32_t uLength, uint32_t uType, IMG_strctBytes mbufOut,
                             int iOutOffset, char sReason[]);
```

`PNG_TryMeasureDecode` reads the header and walks the chunks without
decoding: the picture's shape, the joined IDAT's bytes, the inflated raw scan
lines' bytes, and the staging samples a palette or a low bit depth needs.
`PNG_TryDecodeInto` then decodes into the caller's IDAT, raw and staging
buffers and the caller's picture (its shape from the measure), making the
unfilter's two-row workspace and an interlaced file's pass buffer itself.
`PNG_TryMeasureDecodeWork` and `PNG_TryDecodeIntoWork` are the same pair with
those two buffers the caller's too: the measure adds the workspace's bytes and
the pass buffer's samples (8- or 16-bit by the depth, 0 for a file that is not
interlaced), and the Work form allocates nothing image-sized, interlaced or
not. The IDAT
chunks are joined straight into `arrIdat`. `PNG_TryReadChunkBodyInto` is the
chunk reader's buffer form (a chunk's body copied into the caller's array,
its CRC checked).

### 16.4 PNG encode

```csharp
bool PNG_TryEncodeSizes(IMG_clsBuffer imgIn, PNGOPT_clsEncodeOptions optIn,
                        out int iFilteredBytes, out int iRowBytes,
                        out int iZlibBytes, out int iFileBytes, out string sReason);
bool PNG_TryEncodeSizesWork(IMG_clsBuffer imgIn, PNGOPT_clsEncodeOptions optIn,
                            out int iFilteredBytes, out int iRowBytes,
                            out int iZlibBytes, out int iFileBytes,
                            out int iWideSamples, out int iIndexBytes,
                            out int iPassSamples, out string sReason);
bool PNG_TryEncodeIntoWork(IMG_clsBuffer imgIn, PNGOPT_clsEncodeOptions optIn,
                           byte[] arrFiltered, byte[] arrRow, byte[] arrPrev,
                           byte[] arrAttempt, byte[] arrZlib,
                           byte[] arrWide8, ushort[] arrWide16, byte[] arrIndices,
                           byte[] arrPass8, ushort[] arrPass16, byte[] arrFile,
                           int iOutOffset, int iOutCapacity,
                           out int iFileLength, out string sReason);
bool PNG_TryEncodeIntoWindow(IMG_clsBuffer imgIn, PNGOPT_clsEncodeOptions optIn,
                             byte[] arrFiltered, byte[] arrRow, byte[] arrPrev,
                             byte[] arrAttempt, byte[] arrZlib, byte[] arrFile,
                             int iOutOffset, int iOutCapacity,
                             out int iFileLength, out string sReason);
bool PNG_TryEncodeInto(IMG_clsBuffer imgIn, PNGOPT_clsEncodeOptions optIn,
                       byte[] arrFiltered, byte[] arrRow, byte[] arrPrev,
                       byte[] arrAttempt, byte[] arrZlib, byte[] arrFile,
                       out int iFileLength, out string sReason);
```

```c
int PNG_TryEncodeSizes(const IMG_strctBuffer *imgIn, const PNGOPT_strctEncodeOptions *optIn,
                       int *piFilteredBytes, int *piRowBytes, int *piZlibBytes,
                       int *piFileBytes, char sReason[]);
int PNG_TryEncodeSizesWork(const IMG_strctBuffer *imgIn, const PNGOPT_strctEncodeOptions *optIn,
                           int *piFilteredBytes, int *piRowBytes, int *piZlibBytes,
                           int *piFileBytes, int *piWideSamples, int *piIndexBytes,
                           int *piPassSamples, char sReason[]);
int PNG_TryEncodeIntoWork(const IMG_strctBuffer *imgIn, const PNGOPT_strctEncodeOptions *optIn,
                          IMG_strctBytes mbufFiltered, IMG_strctBytes mbufRow,
                          IMG_strctBytes mbufPrev, IMG_strctBytes mbufAttempt,
                          IMG_strctBytes mbufZlib, IMG_strctBytes mbufWide8,
                          IMG_strctUShorts mbufWide16, IMG_strctBytes mbufIndices,
                          IMG_strctBytes mbufPass8, IMG_strctUShorts mbufPass16,
                          IMG_strctBytes mbufFile, int iOutOffset, int iOutCapacity,
                          int *piFileLength, char sReason[]);
/* The C# PNG_TryEncodeIntoWindow's twin; the C# PNG_TryEncodeInto has none. */
int PNG_TryEncodeInto(const IMG_strctBuffer *imgIn, const PNGOPT_strctEncodeOptions *optIn,
                      IMG_strctBytes mbufFiltered, IMG_strctBytes mbufRow,
                      IMG_strctBytes mbufPrev, IMG_strctBytes mbufAttempt,
                      IMG_strctBytes mbufZlib, IMG_strctBytes mbufFile,
                      int iOutOffset, int iOutCapacity, int *piFileLength,
                      char sReason[]);
```

`PNG_TryEncodeSizes` gives UPPER BOUNDS without building a palette: the
filtered stream (which also holds an interlaced file's Adam7 stream), one row,
the zlib stream (`ZLIB_DeflateBound` of the filtered stream) and the whole
file. `PNG_TryEncodeSizesWork` gives those four and three more, each 0 when
the request does not need it: the widened copy's samples (8- or 16-bit by the
picture's depth) when the options widen the picture, the index bytes (one a
pixel) for a palettised file, and the largest Adam7 pass's samples (8-bit for
a palette) for an interlaced one.

`PNG_TryEncodeIntoWork` filters into `arrFiltered` (using `arrRow`, `arrPrev`
and `arrAttempt` -- the last holds the five filter attempts a row tries) --
for an interlaced file, the seven passes end to end, each gathered into the
pass array -- deflates into `arrZlib`, and writes the finished file into the
caller's OUTPUT WINDOW -- `iOutCapacity` bytes of `arrFile` from
`iOutOffset`, the C library's arguments in the C's order -- its length from
there in `iFileLength`; the file's exact size is checked against the window
before the first byte is written, and a window that does not lie inside
`arrFile` is refused. A widening is written into the wide array and a
palette's indices into `arrIndices`; an array the request does not need may
be null, and one it needs, null or short, is refused with the size it needs.
Nothing sized by the picture is allocated.

`PNG_TryEncodeIntoWindow` is the same encode under its existing signature,
the cover that makes the widened copy, the indices and an interlaced file's
stream and pass itself. It is the form the C library names
`PNG_TryEncodeInto`. In C# that name was already in use, so it stays, with
the signature it always had, as the cover over the whole of `arrFile` from
index 0.

### 16.5 JPEG encode

```csharp
bool JPEG_TryEncodeSizes(IMG_clsBuffer imgIn, JPEGOPT_clsEncodeOptions optIn,
                         out int iPlaneBytes, out int iChromaBytes,
                         out int iOutputBytes, out string sReason);
bool JPEG_TryEncodeIntoWindow(IMG_clsBuffer imgIn, JPEGOPT_clsEncodeOptions optIn,
                              byte[] arrFullY, byte[] arrFullCb, byte[] arrFullCr,
                              byte[] arrCb, byte[] arrCr, byte[] arrOut, int iOutOffset,
                              int iOutCapacity, out int iOutLength, out bool bOverflow,
                              out string sReason);
bool JPEG_TryEncodeInto(IMG_clsBuffer imgIn, JPEGOPT_clsEncodeOptions optIn,
                        byte[] arrFullY, byte[] arrFullCb, byte[] arrFullCr,
                        byte[] arrCb, byte[] arrCr, byte[] arrOut,
                        out int iOutLength, out bool bOverflow, out string sReason);
```

```c
int JPEG_TryEncodeSizes(const IMG_strctBuffer *imgIn, const JPEGOPT_strctEncodeOptions *optIn,
                        int *piPlaneBytesOut, int *piChromaBytesOut, int *piOutputBytesOut,
                        char sReason[]);
/* The C# JPEG_TryEncodeIntoWindow's twin; the C# JPEG_TryEncodeInto has none. */
int JPEG_TryEncodeInto(const IMG_strctBuffer *imgIn, const JPEGOPT_strctEncodeOptions *optIn,
                       IMG_strctBytes mbufFullY, IMG_strctBytes mbufFullCb,
                       IMG_strctBytes mbufFullCr, IMG_strctBytes mbufCb, IMG_strctBytes mbufCr,
                       IMG_strctBytes mbufOut, int iOutOffset, int iOutCapacity,
                       int *piOutLengthOut, int *pbOverflowOut, char sReason[]);
```

`JPEG_TryEncodeSizes` gives each full color plane's size (0 for grayscale,
whose samples are its luma plane), each reduced chroma plane's (0 unless
subsampled) and an output size that is a PROVABLE BOUND, not an estimate:
`JPEG_ENCODE_HEADER_BOUND` plus `JPEG_ENCODE_BLOCK_BOUND` bytes for every 8 x 8
block -- at most 64 symbols of at most 16 code and 11 magnitude bits, doubled
for the zero byte stuffed after every `0xFF`. An image whose bound would pass
the largest array is refused. `JPEG_TryEncodeIntoWindow` builds the planes in
the caller's buffers (each the size stated or larger; an unused one may be
null) and writes the file into the caller's OUTPUT WINDOW -- `iOutCapacity`
bytes of `arrOut` from `iOutOffset`, the C library's arguments in the C's
order -- its length from there in `iOutLength`, through a byte writer that
never grows and touches nothing outside the window
(`BYTEW_clsWriter.BYTEW_OverWindow`; `BYTEW_OverBuffer` is the same writer
over a whole array). A window that does not lie inside `arrOut` is refused.
It is the form the C library names `JPEG_TryEncodeInto`. In C# that name was
already in use, so it stays, with the signature it always had, as the cover
over the whole of `arrOut` from index 0.

**The output buffer may be any size**, as for `ZLIB_TryDeflateInto`: an
encoded file's size is not known until it is encoded, so one of the bound
always holds it and a smaller one holds it when it fits. A file that does not
fit is a refusal with `bOverflow` set -- never a short success -- so a caller
can retry larger. `JPEG_TryEncode`, the cover, does exactly that: a first
buffer of the header bound plus 64 bytes a block, then, only if the file
outgrows it, one of the full bound. The scaled quantisation tables and a
block's work arrays (a few hundred bytes) are still made per call.

### 16.6 QOI decode and encode

```csharp
bool QOI_TryMeasureDecode(byte[] arrData, int iOffset, int iLength,
                          out int iWidth, out int iHeight, out int iChannels,
                          out string sReason);
bool QOI_TryDecodeInto(byte[] arrData, int iOffset, int iLength,
                       IMG_clsBuffer imgOut, out string sReason);
bool QOI_TryEncodeSizes(IMG_clsBuffer imgIn, out int iOutputBytes, out string sReason);
bool QOI_TryEncodeInto(IMG_clsBuffer imgIn, QOIOPT_clsEncodeOptions optIn, byte[] arrOut,
                       int iOutOffset, int iOutCapacity, out int iOutLength,
                       out bool bOverflow, out string sReason);
```

```c
int QOI_TryMeasureDecode(IMG_strctBytes mbufData, int iOffset, int iLength,
                         int *piWidth, int *piHeight, int *piChannels, char sReason[]);
int QOI_TryDecodeInto(IMG_strctBytes mbufData, int iOffset, int iLength,
                      IMG_strctBuffer *imgOut, char sReason[]);
int QOI_TryEncodeSizes(const IMG_strctBuffer *imgIn, int *piOutputBytes, char sReason[]);
int QOI_TryEncodeInto(const IMG_strctBuffer *imgIn, const QOIOPT_strctEncodeOptions *optIn,
                      IMG_strctBytes mbufOut, int iOutOffset, int iOutCapacity,
                      int *piWritten, int *pbOverflow, char sReason[]);
```

`QOI_TryMeasureDecode` checks the header and the end marker and gives the
picture's shape -- always 8-bit, 3 or 4 channels -- making every refusal the
decode makes before its first chunk. `QOI_TryDecodeInto` decodes into the
caller's picture of exactly that shape. `QOI_TryEncodeSizes` makes the
encoder's refusals and gives the worst-case file: every pixel a literal chunk,
plus the header and the end marker. `QOI_TryEncodeInto` writes the file into
the output window, as JPEG's does; any capacity is taken, the stated size always
suffices, and a file that does not fit is refused with `bOverflow` set. One-
and two-channel pictures are widened to an RGB and an RGBA file a pixel at a
time, with no converted copy. The format's 64-entry running index is made per
call, in both directions.

### 16.7 Channel conversion

```csharp
bool IMG_TryConvertChannelsSizes(IMG_clsBuffer imgIn, int iNewChannels,
                                 out int iSamples, out string sReason);
bool IMG_TryConvertChannelsInto(IMG_clsBuffer imgIn, IMG_clsBuffer imgOut,
                                out string sReason);
```

```c
int IMG_TryConvertChannelsSizes(const IMG_strctBuffer *imgIn, int iNewChannels,
                                int *piSamplesOut, char sReason[]);
int IMG_TryConvertChannelsInto(const IMG_strctBuffer *imgIn, IMG_strctBuffer *imgIo,
                               char sReason[]);
```

**C:** the two pictures' sample arrays must not overlap even in part, and an
overlap is refused (C pointers can overlap where C# arrays cannot; the C#
refuses the same array object).

`IMG_TryConvertChannelsSizes` makes `IMG_TryConvertChannels`' refusals and
gives the converted picture's sample count. `IMG_TryConvertChannelsInto`
converts into the caller's picture: its width, height and depth the source's,
its channel count the target, its array that many samples or more (only those
are written). The destination's array must not be the source's own -- widening
would overwrite samples still to be read -- and that is refused.

### 16.8 BMP decode

```csharp
bool BMP_TryMeasureDecode(byte[] arrData, int iOffset, int iLength,
                          out int iWidth, out int iHeight, out int iChannels,
                          out string sReason);
bool BMP_TryDecodeInto(byte[] arrData, int iOffset, int iLength,
                       byte[] arrPalette, IMG_clsBuffer imgOut, out string sReason);
```

```c
int BMP_TryMeasureDecode(IMG_strctBytes mbufData, int iOffset, int iLength,
                         int *piWidth, int *piHeight, int *piChannels, char sReason[]);
int BMP_TryDecodeInto(IMG_strctBytes mbufData, int iOffset, int iLength,
                      IMG_strctBytes mbufPalette, IMG_strctBuffer *imgOut, char sReason[]);
```

`BMP_TryMeasureDecode` reads the headers and gives the picture's shape (8-bit,
3 or 4 channels by the decoder's alpha-mask rule), making the decode's header
refusals. `BMP_TryDecodeInto` decodes into the caller's picture of exactly
that shape, using the caller's palette table -- `BMP_DECODE_PALETTE_BYTES` or
longer, needed only for a palettised file (1, 4 or 8 bits, RLE included), so
it may be null for the direct depths.

### 16.9 BMP encode

```csharp
bool BMP_TryEncodeSizes(IMG_clsBuffer imgIn, BMPOPT_clsEncodeOptions optIn,
                        out int iOutputBytes, out int iIndexBytes, out string sReason);
bool BMP_TryEncodeInto(IMG_clsBuffer imgIn, BMPOPT_clsEncodeOptions optIn,
                       byte[] arrPalette, byte[] arrIndices, int[] aiMap,
                       byte[] arrOut, int iOutOffset, int iOutCapacity,
                       out int iOutLength, out bool bOverflow, out string sReason);
```

```c
int BMP_TryEncodeSizes(const IMG_strctBuffer *imgIn, const BMPOPT_strctEncodeOptions *optIn,
                       int *piOutputBytes, int *piIndexBytes, char sReason[]);
int BMP_TryEncodeInto(const IMG_strctBuffer *imgIn, const BMPOPT_strctEncodeOptions *optIn,
                      IMG_strctBytes mbufPalette, IMG_strctBytes mbufIndices,
                      IMG_strctInts mbufMap, IMG_strctBytes mbufOut, int iOutOffset,
                      int iOutCapacity, int *piWritten, int *pbOverflow, char sReason[]);
```

`BMP_TryEncodeSizes` makes the encoder's refusals and gives the file's size --
EXACT at 24 and 32 bits, which do not compress, and a BOUND at 4 and 8 bits:
the headers, the whole palette and the pixel data at its largest (the padded
index rows, or an RLE stream at two bytes a pixel plus each row's end-of-line
and the end-of-bitmap) -- and the index scratch a palettised file needs (a
byte a pixel; 0 at 24 and 32 bits). `BMP_TryEncodeInto` writes the file into
the output window, as JPEG's and QOI's do; any capacity is taken, the stated size
always suffices, and a file that does not fit is refused with `bOverflow` set.
One- to three-channel pictures are widened a pixel at a time, with no
converted copy. A palettised file's exact palette is numbered into the
caller's tables -- `arrPalette` (`BMP_ENCODE_PALETTE_BYTES`), `arrIndices`
(the index scratch) and `aiMap` (`BMP_ENCODE_MAP_INTS`, the color lookup),
each that size or longer and each allowed to be null at 24 and 32 bits; a
picture with more colors than the depth can name is refused, never quantised.

### 16.10 GIF decode

```csharp
bool GIF_TryMeasureDecode(byte[] arrData, int iOffset, int iLength,
                          out int iWidth, out int iHeight, out string sReason);
bool GIF_TryDecodeInto(byte[] arrData, int iOffset, int iLength,
                       byte[] arrHistory, byte[] arrRestore,
                       byte[] arrGlobalPalette, byte[] arrLocalPalette,
                       short[] arrCodePrefix, byte[] arrCodeFirst,
                       byte[] arrCodeSuffix, byte[] arrEmitStack,
                       IMG_clsBuffer imgOut, out string sReason);
```

```c
int GIF_TryMeasureDecode(IMG_strctBytes mbufData, int iOffset, int iLength,
                         int *piWidth, int *piHeight, char sReason[]);
int GIF_TryDecodeInto(IMG_strctBytes mbufData, int iOffset, int iLength,
                      IMG_strctBytes mbufHistory, IMG_strctBytes mbufRestore,
                      IMG_strctBytes mbufGlobalPalette, IMG_strctBytes mbufLocalPalette,
                      IMG_strctShorts mbufCodePrefix, IMG_strctBytes mbufCodeFirst,
                      IMG_strctBytes mbufCodeSuffix, IMG_strctBytes mbufEmitStack,
                      IMG_strctBuffer *imgOut, char sReason[]);
```

`GIF_TryMeasureDecode` reads the header and gives the logical screen's size,
making the decode's header refusals and its canvas-size refusal; the picture
is always that size, 4 channels, 8 bits. `GIF_TryDecodeInto` draws the first
frame straight into the caller's picture -- the picture IS the canvas, so its
shape is exact and only the screen's extent of its array is cleared and drawn.
The rest is the decode's working memory, in the C library's order, one
argument per table: the history (a byte a pixel), disposal 3's restore buffer
(the canvas's bytes), the global and local color tables
(`GIF_DECODE_PALETTE_BYTES` each, cleared first) and the four LZW dictionary
tables (`GIF_LZW_MAX_CODES` entries each). Each may be longer; `arrRestore` may be
null, and then a frame asking for disposal 3 makes its own snapshot -- the one
allocation the Into can make. On a refusal after the header the picture's
samples are unspecified.

```csharp
bool GIF_TryMeasureDecodeFrames(byte[] arrData, int iOffset, int iLength,
                                out int iWidth, out int iHeight, out int iFrames,
                                out string sReason);
bool GIF_TryDecodeFramesInto(byte[] arrData, int iOffset, int iLength,
                             byte[] arrCanvas, byte[] arrHistory,
                             byte[] arrRestore, byte[] arrGlobalPalette,
                             byte[] arrLocalPalette, short[] arrCodePrefix,
                             byte[] arrCodeFirst, byte[] arrCodeSuffix,
                             byte[] arrEmitStack, FRM_clsFrameSet frmOut,
                             out string sReason);
```

```c
int GIF_TryMeasureDecodeFrames(IMG_strctBytes mbufData, int iOffset, int iLength,
                               int *piWidth, int *piHeight, int *piFrames, char sReason[]);
int GIF_TryDecodeFramesInto(IMG_strctBytes mbufData, int iOffset, int iLength,
                            IMG_strctBytes mbufCanvas, IMG_strctBytes mbufHistory,
                            IMG_strctBytes mbufRestore, IMG_strctBytes mbufGlobalPalette,
                            IMG_strctBytes mbufLocalPalette, IMG_strctShorts mbufCodePrefix,
                            IMG_strctBytes mbufCodeFirst, IMG_strctBytes mbufCodeSuffix,
                            IMG_strctBytes mbufEmitStack, FRM_strctFrameSet *frmIo,
                            char sReason[]);
```

`GIF_TryMeasureDecodeFrames` walks the blocks without decoding -- the frame
decode's own dispatch, each raster skipped -- and gives the screen's size and
the frame count, making the walk's refusals and the frame-count limit
(`FRM_clsFrameSet.FRM_MAX_FRAMES`) before any picture exists.
`GIF_TryDecodeFramesInto` draws every frame on the caller's canvas (the
screen's bytes or more) and copies each, as it completes, into the caller's
frame set: exactly that many pictures, each exactly the screen, RGBA at 8
bits, and a delay array at least that long; the delays and the loop count are
written into the set, and a file with more or fewer frames than the set's
pictures is refused. The other buffers are `GIF_TryDecodeInto`'s.

### 16.11 GIF encode

```csharp
bool GIF_TryEncodeSizes(IMG_clsBuffer imgIn, GIFOPT_clsEncodeOptions optIn,
                        out int iOutputBytes, out int iIndexBytes, out int iRgbaBytes,
                        out int iScratchBytes, out int iWorkInts, out string sReason);
bool GIF_TryEncodeInto(IMG_clsBuffer imgIn, GIFOPT_clsEncodeOptions optIn, byte[] arrRgba,
                       byte[] arrIndices, byte[] arrScratch, int[] aiWork,
                       GIFT_clsEncodeTables tblsIo, int[] aiSeen, int[] aiDictionary,
                       int[] aiSearch, byte[] arrOut, int iOutOffset, int iOutCapacity,
                       out int iOutLength, out bool bOverflow, out string sReason);
GIFT_clsEncodeTables GIFT_clsEncodeTables.GIFT_Create();
```

```c
int GIF_TryEncodeSizes(const IMG_strctBuffer *imgIn, const GIFOPT_strctEncodeOptions *optIn,
                       int *piOutputBytes, int *piIndexBytes, int *piRgbaBytes,
                       int *piScratchBytes, int *piWorkInts, char sReason[]);
int GIF_TryEncodeInto(const IMG_strctBuffer *imgIn, const GIFOPT_strctEncodeOptions *optIn,
                      IMG_strctBytes mbufRgba, IMG_strctBytes mbufIndices,
                      IMG_strctBytes mbufScratch, IMG_strctInts mbufWork,
                      IMG_strctBytes mbufTables, GIF_strctEntries mbufSeen,
                      GIF_strctEntries mbufDictionary, IMG_strctInts mbufSearch,
                      IMG_strctBytes mbufOut, int iOutOffset, int iOutCapacity,
                      int *piWritten, int *pbOverflow, char sReason[]);
```

Both take the C library's arguments in its order. `GIF_TryEncodeSizes` makes
the encoder's refusals and gives a PROVABLE output bound (every pixel a 12-bit
code, a clear code per dictionary refill, a length byte per 255 data bytes,
and the fixed blocks), the index array (a byte a pixel), the widened copy a 1-
to 3-channel source needs (0 for RGBA), and the quantiser's scratch (four
bytes a pixel) and error buffer (four ints a pixel, dithering only) -- both 0
when the picture's colors fit the table exactly, which it counts.
`GIF_TryEncodeInto` writes the file into `arrOut`'s window, from `iOutOffset`
for at most `iOutCapacity` bytes, touching nothing outside it; as for JPEG,
QOI and BMP, any capacity is taken, the bound always suffices, and a file that
does not fit is refused with `bOverflow` set; a window outside the array is
refused. `arrScratch` and `aiWork` are needed only when the sizes said so.
The small fixed tables follow, each null to use the calling thread's own
(made on its first encode and reused after): `tblsIo`, a reusable
`GIFT_clsEncodeTables` holding the wire-form color table (768 bytes), the
quantiser's palette record (`GIFQ_clsQuantPalette`, its five 256-byte
vectors) and the LZW pending sub-block (255 bytes) -- the C's one
`mbufTables`, an object here because a C# array cannot view part of another
and the palette's vectors are public fields; `aiSeen`, the exact palette's
colors-seen map (`GIF_EXACT_SEEN_INTS`); `aiDictionary`, the LZW string table
(`GIF_DICTIONARY_INTS`); and `aiSearch`, the quantiser's lookup stack
(`GIF_QUANT_SEARCH_INTS`, the node numbers then the distances). A caller that
passes its own allocates nothing per call. One encode at a time per tables
object.

**C:** `mbufTables` is one byte buffer of `GIF_ENCODE_TABLE_BYTES` holding the
same three tables end to end (the wire-form table, the palette's five
vectors, the pending sub-block); `mbufSeen` and `mbufDictionary` are
`GIF_strctEntries` of `GIF_EXACT_SEEN_ENTRIES` and `GIF_DICTIONARY_SLOTS`
entries (the C# counts the same maps in ints, two a slot); none may be null.

The helpers have buffer forms of their own, also in the C's order:
`GIF_TryBuildExactPaletteInto` (the caller's table, indices and seen-map, with
`bTooMany` saying when the colors do not fit), `GIF_TryQuantiseToPaletteInto`
(table, indices, scratch, error buffer, palette record, lookup stack),
`GIF_TryBuildQuantPaletteInto` (the caller's palette record, its vectors kept
and cleared when long enough), `GIF_QuantiseDitherInto` (the indices, then
the error buffer), `GIF_TryFillQuantTable` (the table into the caller's
array) and `GIF_TryEncodeLzwRasterInto` (the caller's pending sub-block and
string table). A palette record's lookup stack may be one shared array: its
`GIFQ_iSearchNodeBase` and `GIFQ_iSearchDistBase` say where each half starts.

The animation encoder has the same pair, `GIF_TryEncodeFrames` its cover:

```csharp
bool GIF_TryEncodeFramesSizes(FRM_clsFrameSet frmIn, GIFOPT_clsEncodeOptions optIn,
                              out int iOutputBytes, out int iStackBytes, out int iIndexBytes,
                              out int iScratchBytes, out int iWorkInts, out int iFrameBytes,
                              out string sReason);
bool GIF_TryEncodeFramesInto(FRM_clsFrameSet frmIn, GIFOPT_clsEncodeOptions optIn,
                             byte[] arrStack, byte[] arrIndices, byte[] arrScratch, int[] aiWork,
                             byte[] arrCrop, byte[] arrSourceA, byte[] arrSourceB,
                             GIFT_clsEncodeTables tblsIo, int[] aiSeen, int[] aiDictionary,
                             int[] aiSearch, byte[] arrOut, int iOutOffset, int iOutCapacity,
                             out int iOutLength, out bool bOverflow, out string sReason);
```

```c
int GIF_TryEncodeFramesSizes(const FRM_strctFrameSet *frmIn, const GIFOPT_strctEncodeOptions *optIn,
                             int *piOutputBytes, int *piStackBytes, int *piIndexBytes,
                             int *piScratchBytes, int *piWorkInts, int *piFrameBytes,
                             char sReason[]);
int GIF_TryEncodeFramesInto(const FRM_strctFrameSet *frmIn, const GIFOPT_strctEncodeOptions *optIn,
                            IMG_strctBytes mbufStack, IMG_strctBytes mbufIndices,
                            uint8_t *ppRows[], int iRowsLength, IMG_strctBytes mbufScratch,
                            IMG_strctInts mbufWork, uint8_t arrCrop[], uint8_t arrSourceA[],
                            uint8_t arrSourceB[], int iFrameLength, IMG_strctBytes mbufTables,
                            GIF_strctEntries mbufSeen, GIF_strctEntries mbufDictionary,
                            IMG_strctInts mbufSearch, IMG_strctBytes mbufOut, int iOutOffset,
                            int iOutCapacity, int *piWritten, int *pbOverflow, char sReason[]);
```

The sizes are the output bound, the stack (every frame's RGBA end to end),
the index buffer (every frame's indices in ONE array, frame i at i x pixels --
the C passes row pointers into one buffer; a C# array cannot be a view), the
quantiser's scratch and ONE frame's error ints (0 when every color fits), and
one frame's bytes, which the crop and each previous-frame copy take. The small
tables, the window and the overflow answer are as for the still encoder. Its
helpers: `GIF_TryStackFramesInto`, `GIF_TryQuantiseFramesInto` (table, the
shared index buffer, scratch, one frame's ints, palette record, lookup stack),
`GIF_TryWriteOneFrameInto` (one frame's indices at a base in its buffer, the
caller's crop, pending sub-block and string table) and `GIF_TryCropIndicesInto`.

**C:** the index buffer comes with `ppRows`, one row pointer a frame
(`iRowsLength` of them, at least the frame count), which the encode points
into `mbufIndices` frame by frame; the crop and the two previous-frame
copies are plain arrays sharing one length, `iFrameLength`, at least one
frame's bytes.

The LZW string table is an `int[]` map (`GIFE_clsEncodeState.GIFE_aiStrings`).
Its earlier form, a `Dictionary<int, int>`, stays in the state as
`GIFE_dictStrings` so code naming it still compiles; the encoder neither reads
nor fills it, and two functions convert between the forms, each emptying its
destination first and allocating nothing:

```csharp
bool GIF_StringsFromDictionary(Dictionary<int, int> dictIn, int[] aiStrings, out string sReason);
bool GIF_DictionaryFromStrings(int[] aiStrings, Dictionary<int, int> dictOut, out string sReason);
```

C# only (4.5): the C's string table is its `GIF_strctEntries` map alone.

### 16.12 JPEG decode

```csharp
bool JPEG_TryMeasureDecode(byte[] arrData, int iOffset, int iLength,
                           out int iWidth, out int iHeight, out int iChannels,
                           out int iCoefficients, out int iDecoded,
                           out int iPlaneBytes, out int iLineBytes, out string sReason);
bool JPEG_TryDecodeInto(byte[] arrData, int iOffset, int iLength, IMG_clsBuffer imgIo,
                        short[] arrCoefficients, byte[] arrDecoded, byte[] arrPlanes,
                        byte[] arrLines, JPEGTS_clsTableStore tblsIo, out string sReason);
JPEGTS_clsTableStore JPEGTS_clsTableStore.JPEGTS_Create();
```

```c
int JPEG_TryMeasureDecode(IMG_strctBytes mbufData, int iOffset, int iLength,
                          int *piWidthOut, int *piHeightOut, int *piChannelsOut,
                          int *piCoefficientsOut, int *piDecodedOut,
                          int *piPlaneBytesOut, int *piLineBytesOut, char sReason[]);
int JPEG_TryDecodeInto(IMG_strctBytes mbufData, int iOffset, int iLength,
                       IMG_strctBuffer *imgIo, IMG_strctShorts mbufCoefficients,
                       IMG_strctBytes mbufDecoded, IMG_strctBytes mbufPlanes,
                       IMG_strctBytes mbufLines, IMG_strctUShorts mbufFast,
                       IMG_strctShorts mbufFastAc, IMG_strctInts mbufCodes,
                       IMG_strctBytes mbufValues, IMG_strctBytes mbufSizes,
                       char sReason[]);
```

`JPEG_TryMeasureDecode` reads the frame header and gives the picture's shape
(8-bit; 1 channel for grayscale, 3 otherwise) and four working sizes: the
coefficients (every component's MCU-aligned blocks x 64, summed in frame
order), one decoded byte per block slot, the planes (a byte per coefficient)
and one expanded row per component (the width plus the resamplers' slack).
`JPEG_TryDecodeInto` decodes into the caller's picture of exactly that shape
and the four buffers, each that size or longer (a reused buffer's slack is
left alone). The file's quantisation and Huffman tables are built into the
caller's tables object -- made once by `JPEGTS_Create` and reused call after
call -- or, when `tblsIo` is null, into one the thread makes once; so a
decode with reused buffers and object allocates only small records.
`JPEG_TryDecode` is their cover. The table sizes are the `JPEG_DECODE_*`
constants, the C library's values.

**C:** there is no tables object. The Huffman tables' five large arrays are the
caller's buffers -- `mbufFast` and `mbufFastAc` (`JPEG_DECODE_FAST_ENTRIES`
each), `mbufCodes` (`JPEG_DECODE_CODE_INTS`), `mbufValues`
(`JPEG_DECODE_VALUE_BYTES`) and `mbufSizes` (`JPEG_DECODE_SIZE_BYTES`), each
that many or more -- and the quantisation rows, the table records and the
headers sit on the function's stack, about 3.5 KB; nothing is allocated.

The coefficient-level functions have store forms beside their old ones (which
stay, converting to their jagged shape): `JPEG_TryDecodeScanBlocksInto`,
`JPEG_TryReadLaterScansInto`, `JPEG_TryDecodeScanProgressiveInto` and
`JPEG_TryDecodeProgressiveFrameInto`, each over `JPEGCS_clsCoefficientStore`
runs (base indices into the caller's arrays). `JPEGPG_clsProgressiveState`
gains `JPEGPG_arrStores` for the store form, and `JPEGRS_clsResamplerState`
gains `JPEGRS_iLineBase` (0 for a row buffer of its own).

**C:** those four functions, under their own names (`JPEG_TryDecodeScanBlocks`,
`JPEG_TryReadLaterScans`, `JPEG_TryDecodeScanProgressive`,
`JPEG_TryDecodeProgressiveFrame`), take the coefficient stores
(`JPEGCS_strctCoefficientStore`) themselves -- there are no `...Into` names
and no jagged forms -- and the progressive state holds its stores as
`JPEGPG_pStores` with `JPEGPG_iStoresLength`.

### 16.13 Decode any format

```csharp
bool IMGDEC_TryMeasureDecodeAny(byte[] arrData, int iOffset, int iLength,
                                out int iFormat, out int iWidth, out int iHeight,
                                out int iChannels, out int iBits, out int iByteScratch,
                                out int iShortScratch, out int iUShortScratch,
                                out int iIntScratch, out string sReason);
bool IMGDEC_TryDecodeAnyInto(byte[] arrData, int iOffset, int iLength, IMG_clsBuffer imgIo,
                             byte[] arrByteScratch, short[] arrShortScratch,
                             ushort[] arrUShortScratch, int[] aiIntScratch, out string sReason);
```

```c
int IMGDEC_TryMeasureDecodeAny(IMG_strctBytes mbufData, int iOffset, int iLength,
                               int *piFormatOut, int *piWidthOut, int *piHeightOut,
                               int *piChannelsOut, int *piBitsPerSampleOut,
                               int *piByteScratchOut, int *piShortScratchOut,
                               int *piUShortScratchOut, int *piIntScratchOut, char sReason[]);
int IMGDEC_TryDecodeAnyInto(IMG_strctBytes mbufData, int iOffset, int iLength,
                            IMG_strctBuffer *imgIo, IMG_strctBytes mbufByteScratch,
                            IMG_strctShorts mbufShortScratch,
                            IMG_strctUShorts mbufUShortScratch,
                            IMG_strctInts mbufIntScratch, char sReason[]);
```

The buffer form of `IMGDEC_TryDecodeAny` (7.4). The measure sniffs the file
and gives its format, the picture's shape (a GIF's first frame is RGBA) and
four scratch counts by element type -- the C library's numbers, so one caller
sizes its buffers alike for either library. The Into decodes into the
caller's picture of exactly that shape through the codec's own buffer form,
each scratch buffer that count or longer (its slack left alone) and one with a
count of 0 allowed to be null; a refusal is the sniffer's, then "dispatch
scratch needs ...", then the codec's own, in its words. A C# array cannot be
carved from another, so each scratch buffer serves the largest piece of its
element type (PNG's inflated scanlines and 16-bit staging, BMP's palette,
GIF's disposal snapshot and prefix table, JPEG's planes and coefficients); the
dispatch holds every other piece per thread, made once and grown only for a
larger file -- a PNG's workspace and an interlaced file's pass buffer among
them, the dispatch decoding a PNG through `PNG_TryDecodeIntoWork` (16.3),
so its decode allocates nothing the picture sizes -- and a JPEG's tables
are the codec's own per-thread object -- so
a thread decoding many images allocates only small records once it has met
its largest (a PNG's palette table and chunk copies among them).
A JPEG's unsigned short and int counts (the C's table arrays) go unused here.

**C:** every piece the codec's buffer form takes is carved from the four scratch
buffers, from each one's start, in the order the measure sums them -- a
JPEG's table arrays among them -- so nothing is held per thread.

### 16.14 Resampling

```csharp
void RESAMP_AxisSizes(int iInSize, int iOutSize, int iFilter,
                      out int iMaxCount, out int iRawCount);
bool RESAMP_TryBuildAxisInto(int iInSize, int iOutSize, int iFilter,
                             RSMPA_clsAxis axis, float[] arrRaw, out string sReason);
void RESAMP_ResizeScratchSizes(int iInWidth, int iInHeight, int iChannels,
                               int iNewWidth, int iNewHeight, int iFilter,
                               out long lMiddleCount, out int iWideMax,
                               out int iTallMax, out int iRawCount);
bool RESAMP_TryResizeInto(IMG_clsBuffer imgIn, int iNewWidth, int iNewHeight,
                          int iFilter, int iAlphaMode,
                          RSMPA_clsAxis axisWide, RSMPA_clsAxis axisTall,
                          float[] arrRaw, float[] arrMiddle,
                          IMG_clsBuffer imgOut, out string sReason);
```

```c
void RESAMP_AxisSizes(int iInSize, int iOutSize, int iFilter,
                      int *piMaxCount, int *piRawCount);
int RESAMP_TryBuildAxisInto(int iInSize, int iOutSize, int iFilter,
                            RSMPA_strctAxis *axis, IMG_strctFloats mbufRaw, char sReason[]);
void RESAMP_ResizeScratchSizes(int iInWidth, int iInHeight, int iChannels,
                               int iNewWidth, int iNewHeight, int iFilter,
                               int64_t *plMiddleCount, int *piWideMax,
                               int *piTallMax, int *piRawCount);
int RESAMP_TryResizeInto(const IMG_strctBuffer *imgIn, int iNewWidth, int iNewHeight,
                         int iFilter, int iAlphaMode,
                         RSMPA_strctAxis *axisWide, RSMPA_strctAxis *axisTall,
                         IMG_strctFloats mbufRaw, IMG_strctFloats mbufMiddle,
                         IMG_strctBuffer *imgOut, char sReason[]);
```

An axis record holds one direction's weight tables; `RESAMP_AxisSizes` says
how large its tables must be for a given in / out size and filter, and
`RESAMP_TryBuildAxisInto` fills it, `arrRaw` its working floats.
`RESAMP_ResizeScratchSizes` sizes a whole resize: the intermediate floats
between the two passes, each axis's largest table, and the raw working
floats. `RESAMP_TryResizeInto` resizes into the caller's output picture
(shape exact, array the size needed or larger) using the caller's two axis
records and float buffers. The output is identical to `RESAMP_TryResize`'s
for the same input, filter and alpha mode.

**C:** an axis record's three vectors (`RSMPA_piFirst`, `RSMPA_piCount`,
`RSMPA_pfWeights`) and their extents are the caller's, pointed at its own
storage before the call; `RESAMP_TryBuildAxisInto` sets the sizes and fills
the contents, leaving the vectors, extents and owner flags as they are.

### 16.15 A renderer's loop, in outline

```csharp
/* Made once, grown when an image needs more, never shrunk. */
if (!PNG_clsCodec.PNG_TryMeasureDecode(arrFile, 0, arrFile.Length, out iW, out iH,
                                       out iCh, out iBits, out iIdat, out iRaw,
                                       out iStage, out sReason))
{
    return(false);
}

/* ... grow arrIdat, arrRaw, arrStage8 / arrStage16 and imgNative as needed ... */

if (!PNG_clsCodec.PNG_TryDecodeInto(arrFile, 0, arrFile.Length, arrIdat, arrRaw,
                                    arrStage8, arrStage16, imgNative, out sReason))
{
    return(false);
}

/* Then, per output size: RESAMP_ResizeScratchSizes, grow, RESAMP_TryResizeInto, */
/* PNG_TryEncodeSizes, grow, PNG_TryEncodeInto -- the file is arrFile[0..iLen).  */
```
