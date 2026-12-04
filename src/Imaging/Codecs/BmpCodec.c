/*-----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                            */
/* Copyright (c) 2026 B. C. Services                                           */
/*                                                                             */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for   */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.         */
/*-----------------------------------------------------------------------------*/
/* Transcoded from stb_image.h v2.30 and stb_image_write.h v1.16               */
/* (nothings/stb, commit 2c980bb5): the decoder from stbi__bmp_parse_header,   */
/* stbi__bmp_load and their bit helpers stbi__high_bit, stbi__bitcount and     */
/* stbi__shiftsigned; the encoder from stbi_write_bmp_core.  Structure and     */
/* variable roles are kept -- the mask/shift/count triples, the "easy" fast    */
/* paths, the all-alpha-zero fixup, the bottom-up flip -- so this file can be  */
/* diffed against its source when it misbehaves.  stb is dual-licensed MIT or  */
/* public domain, either of which permits its use under this file's            */
/* MIT OR GPL-2.0-or-later.                                                    */
/*-----------------------------------------------------------------------------*/
/* BmpCodec.c -- Windows and OS/2 device-independent bitmaps         (BMP_)    */
/*-----------------------------------------------------------------------------*/
/* BMP looks like the simplest format here and is in fact the messiest, less   */
/* because it is hard than because it accumulated header and compression       */
/* variants over its history.  What this codec reads:                          */
/*                                                                             */
/*   header sizes   12 (BITMAPCOREHEADER, OS/2), 40 (BITMAPINFOHEADER),        */
/*                  56 (BITMAPV3INFOHEADER), 108 (V4), 124 (V5)                */
/*   bit depths     1, 4, 8 palettised; 16, 24, 32 direct                      */
/*   compression    BI_RGB, BI_BITFIELDS (explicit channel masks), and         */
/*                  BI_RLE8 / BI_RLE4 run-length compression                   */
/*   row order      bottom-up (positive height) and top-down (negative)        */
/*                                                                             */
/* WHAT IT DOES NOT READ: the BI_JPEG and BI_PNG modes, which embed a whole    */
/* JPEG or PNG file inside the BMP container.  Both are refused by name with   */
/* a reason string saying what was found, rather than failing obscurely.       */
/*                                                                             */
/* THAT OMISSION IS DELIBERATE, not a gap waiting to be filled.  Those two     */
/* modes were added to Windows GDI for the DEVICE path -- so a printer driver  */
/* could hand already-compressed data to hardware that decompresses it itself  */
/* -- and not as an on-disk BMP variant.  GDI+ is recorded as refusing to      */
/* load a file in either mode (as found; not re-run here).                     */
/*                                                                             */
/* The refusal therefore names a CAPABILITY this codec does not have, never a  */
/* piece of work that will arrive later, and it fires during the header parse  */
/* before any buffer is allocated.                                             */
/*                                                                             */
/* BI_RLE8 and BI_RLE4 are read AND written.  The reader, Bmp_TryDecodeRle,    */
/* takes encoded runs and the absolute, delta, end-of-line and end-of-bitmap   */
/* escapes.  The writers, Bmp_WriteRle8Row and Bmp_WriteRle4Row, emit encoded  */
/* and absolute runs, an end-of-line after each row and one end-of-bitmap,     */
/* and never a delta.                                                          */
/*                                                                             */
/* THREE THINGS ABOUT BMP THAT CATCH EVERY FIRST IMPLEMENTATION:               */
/*                                                                             */
/*   1. ROWS ARE STORED BOTTOM-UP by default.  A positive height in the        */
/*      header means the FIRST row in the file is the BOTTOM row of the        */
/*      image.  A negative height means top-down.  Getting this backwards      */
/*      produces a vertically mirrored image that still decodes "correctly"    */
/*      by every other measure.                                                */
/*                                                                             */
/*   2. EVERY UNCOMPRESSED ROW IS PADDED TO A FOUR-BYTE BOUNDARY.  The         */
/*      padding is counted in BYTES, after the row's pixels: a 3-pixel 24-bit  */
/*      row is 9 bytes of color and 3 bytes of padding.  Ignoring the padding  */
/*      shears the image progressively, which looks like a stride bug and is   */
/*      one.  An RLE stream's rows are not padded so; only each absolute run   */
/*      inside one is kept to an even number of bytes.                         */
/*                                                                             */
/*   3. CHANNELS ARE STORED B, G, R -- not R, G, B -- in a 24- or 32-bit       */
/*      pixel with the standard layout and in the color table.  Why the        */
/*      format chose that order is not established from its documents.         */
/*                                                                             */
/* THE ALL-ALPHA-ZERO FIXUP is stb's, and it is a compatibility hack rather    */
/* than a spec behaviour: honouring a file whose every alpha byte is zero      */
/* literally produces a completely transparent picture.  So if EVERY alpha in  */
/* the image is zero, the whole channel is forced to 255.  An image genuinely  */
/* meant to be invisible is indistinguishable from the broken case, and the    */
/* useful interpretation wins.  stb arms the fixup only for 32-bit BI_RGB,     */
/* the one case whose DEFAULT masks give the file an alpha channel, and this   */
/* file arms it exactly there; why such files hold zero alpha stb does not     */
/* say, and this file does not guess.  A BI_BITFIELDS file, whose masks are    */
/* its own, keeps an alpha of zero everywhere, whatever its header; a V4 or    */
/* V5 header at 32-bit BI_RGB takes the default masks, and with them the       */
/* fixup, like any other 32-bit BI_RGB file.                                   */
/*                                                                             */
/* WHERE THIS FILE DEPARTS FROM stb, deliberately:                             */
/*                                                                             */
/*   - THE 56-BYTE HEADER's FOUR WORDS ARE READ AS ITS MASKS.  They are the    */
/*     red, green, blue and alpha masks the header adds to the 40-byte one     */
/*     (Wikipedia's "BMP file format", BITMAPV3INFOHEADER; a first-party       */
/*     layout is not established here), and they lie inside the size the       */
/*     header declares.  stb skips them and, at BI_BITFIELDS, reads three      */
/*     masks from AFTER the header -- the palette or the pixels -- so this     */
/*     file treats the 56-byte header as V4 treats its own mask quad.          */
/*   - RLE IS READ, which stb refuses outright, and an RLE file's V4 or V5     */
/*     masks are zeroed as a BI_RGB file's are at depths without masks.        */
/*   - A DIRECT-COLOR FILE's PIXEL OFFSET IS TESTED AS stb TESTS IT: neither   */
/*     inside the headers nor more than BMP_MAX_EXTRA_DATA past them -- but    */
/*     a V4 or V5 header cut short is refused by name, where stb reads zeros   */
/*     past the end.                                                           */
/*                                                                             */
/* THE CODEC DECODES AND ENCODES: BMP_TryDecode, which the format dispatch in  */
/* ImageDecoderDispatch.c also reaches, and BMP_TryEncode, whose defaults      */
/* BMP_DefaultEncodeOptions gives.  Each of the two is the allocating cover of */
/* a caller-buffer pair -- BMP_TryMeasureDecode / BMP_TryDecodeInto and        */
/* BMP_TryEncodeSizes / BMP_TryEncodeInto -- which do the work and allocate    */
/* nothing.                                                                    */
/*                                                                             */
/* PORTABILITY: pure array and integer work, no platform surface.              */
/*-----------------------------------------------------------------------------*/

/* The codec's own declarations; IMGDEC_TryValidateWindow, the window check    */
/* the decoders share; the byte reader and the fixed writer; TRUE, FALSE and   */
/* IMG_REASON_BYTES; PRId64 and the fixed-width integers (int64_t,             */
/* UINT32_C, INT32_MAX); INT_MAX; va_list and vsnprintf for Bmp_SetReason;     */
/* the covers' malloc, calloc, realloc and free; and memset for clearing the   */
/* caller's palette table.                                                     */
#include "BmpCodec.h"
#include "../Core/ImageDecoderDispatch.h"
#include "../Core/ByteReader.h"
#include "../Core/ByteWriter.h"
#include "../ImagingDefs.h"
#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*----------------------------------------------------------------------------*/
/* BMP module:                                                                */
/* Decodes and encodes Windows and OS/2 bitmaps.                              */
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* Header sizes, which are how a BMP declares its own dialect.  The           */
/* DIB header's first field is its own length, and that length is the         */
/* only way to tell the variants apart.                                       */
/*----------------------------------------------------------------------------*/

#define BMP_HDR_CORE 12  // BITMAPCOREHEADER, OS/2 1.x
#define BMP_HDR_INFO 40  // BITMAPINFOHEADER, the common case
#define BMP_HDR_A56 56   // BITMAPV3INFOHEADER: 40 bytes plus four mask words
#define BMP_HDR_V4 108   // BITMAPV4HEADER
#define BMP_HDR_V5 124   // BITMAPV5HEADER

#define BMP_FILE_HEADER_SIZE 14     // "BM", size, two reserved words, pixel offset

/*----------------------------------------------------------------------------*/
/* Compression identifiers from the DIB header.                               */
/*----------------------------------------------------------------------------*/

#define BMP_BI_RGB 0        // no compression
#define BMP_BI_RLE8 1       // 8-bit run length, read and written
#define BMP_BI_RLE4 2       // 4-bit run length, read and written
#define BMP_BI_BITFIELDS 3  // explicit channel masks follow
#define BMP_BI_JPEG 4       // an entire JPEG embedded -- refused
#define BMP_BI_PNG 5        // an entire PNG embedded -- refused

/*----------------------------------------------------------------------------*/
/* Limits.  The palette cap is the format's own -- an 8-bit index             */
/* cannot name more than 256 entries.  The extra-data figure is stb's         */
/* extra_data_limit, which stb applies to a file with NO palette, the         */
/* pixel offset being refused when it lies further past the headers;          */
/* BMP_TryDecodeInto applies it so to the direct-color path, and              */
/* Bmp_TryReadPalette uses it as the slack allowed beyond a full              */
/* table.                                                                     */
/*----------------------------------------------------------------------------*/

#define BMP_MAX_PALETTE 256           // entries an index can address
#define BMP_MAX_EXTRA_DATA (256 * 4)  // slack allowed between header and pixels

/*----------------------------------------------------------------------------*/
/* Words the V4 header carries after its channel mask quad: the               */
/* color space type, the nine words of CIEXYZTRIPLE endpoints, and            */
/* the three gamma words. Thirteen in all.                                    */
/*                                                                            */
/* NAMED, AND DERIVED HERE, BECAUSE GETTING IT WRONG IS SILENT.               */
/* A BITMAPV4HEADER is 108 bytes: 40 for the BITMAPINFOHEADER fields,         */
/* 16 for the four masks, and 52 -- thirteen words -- for this tail.          */
/* An encoder that writes the wrong number produces a header whose            */
/* real length disagrees with the 108 it declares, so the pixel               */
/* offset points to the wrong place.  Too many words, and the offset          */
/* lands among them: header bytes are read as pixels and the file             */
/* decodes, wrong from its first pixel.  Too few, and the pixel data          */
/* ends before the offset says it should, so a decoder that checks            */
/* (this one does) runs out of bytes and refuses it.  Either way              */
/* 24-bit output, which has no such tail, would stay perfect while            */
/* every 32-bit file came out wrong.                                          */
/*----------------------------------------------------------------------------*/

#define BMP_V4_TAIL_WORDS 13        // (108 - 40 - 16) / 4

/*----------------------------------------------------------------------------*/
/* The replication tables from stbi__shiftsigned, indexed by channel          */
/* width in bits.  Entry n turns an n-bit value into an 8-bit one by          */
/* repeating its bit pattern; the multiply can overshoot eight bits           */
/* (5 bits of 31 x 0x21 is 1023), and the shift table brings the              */
/* result back down to them, dropping the surplus low bits.  Read             */
/* only by Bmp_ShiftSigned.                                                   */
/*----------------------------------------------------------------------------*/

static const uint32_t BMP_arrMulTable[9] =
{
    0u,                                          // width 0: unused
    0xFFu,                                       // 1 bit  -> 11111111
    0x55u,                                       // 2 bits -> 01010101
    0x49u,                                       // 3 bits -> 01001001
    0x11u,                                       // 4 bits -> 00010001
    0x21u,                                       // 5 bits -> 00100001
    0x41u,                                       // 6 bits -> 01000001
    0x81u,                                       // 7 bits -> 10000001
    0x01u                                        // 8 bits -> already full width
};

static const int BMP_arrShiftTable[9] =
{
    0,                                           // width 0: unused
    0,                                           // 1 bit
    0,                                           // 2 bits
    1,                                           // 3 bits
    0,                                           // 4 bits
    2,                                           // 5 bits
    4,                                           // 6 bits
    6,                                           // 7 bits
    0                                            // 8 bits
};

/* Private functions -- documentation table. */
static int Bmp_TryParseHeader(BYTER_strctReader *brIo, int *piOffsetOut,
                              int *piHeaderSizeOut, int *piWidthOut,
                              int *piHeightOut, int *piBppOut,
                              int *piCompressOut, uint32_t *puMaskROut,
                              uint32_t *puMaskGOut, uint32_t *puMaskBOut,
                              uint32_t *puMaskAOut, char sReason[]); // read header fields and resolve masks in source order
static void Bmp_SetMaskDefaults(int iBpp, int iCompress, uint32_t *puMaskRIo,
                                uint32_t *puMaskGIo, uint32_t *puMaskBIo,
                                uint32_t *puMaskAIo); // preserve the source dialect/depth default-mask behavior
static int Bmp_TryReadPalette(BYTER_strctReader *brIo, int iHeaderSize,
                              int iPixelOffset, uint8_t arrPaletteOut[],
                              int *piCountOut, char sReason[]); // fill the caller's BMP_DECODE_PALETTE_BYTES table in RGBA and give its entry count
static int Bmp_TryReadLayout(IMG_strctBytes mbufData, int iOffset,
                             int iLength, BYTER_strctReader *brOut,
                             int *piPixelOffset, int *piHeaderSize, int *piWidth,
                             int *piHeightRaw, int *piHeight, int *piBitsPerPixel,
                             int *piCompression, uint32_t *puMaskR, uint32_t *puMaskG,
                             uint32_t *puMaskB, uint32_t *puMaskA, int *piChannels,
                             int *pbBottomUp, char sReason[]); // the header walk the measure and the Into form share
static int Bmp_TryDecodePalettised(BYTER_strctReader *brIo, IMG_strctBuffer *imgIo,
                                   IMG_strctBytes mbufPalette,
                                   int iBpp, int iChannels, char sReason[]); // expand packed palette indices with source padding tolerance
static int Bmp_TryDecodeRle(BYTER_strctReader *brIo, IMG_strctBuffer *imgIo,
                            IMG_strctBytes mbufPalette,
                            int iBpp, int iChannels, char sReason[]); // decode the RLE operation stream into stored rows, refusing a pixel past the bottom
static int Bmp_TryPutRlePixel(IMG_strctBuffer *imgIo, IMG_strctBytes mbufPalette, int iChannels, int iX, int iY,
                              int iIndex, char sReason[]); // check a palette index and write, or past the right edge discard, one stored-row pixel
static int Bmp_TryDecodeDirect(BYTER_strctReader *brIo, IMG_strctBuffer *imgIo,
                               int iBpp, int iChannels, uint32_t uMaskR,
                               uint32_t uMaskG, uint32_t uMaskB, uint32_t uMaskA,
                               uint32_t *puAllAlphaOut, char sReason[]); // preserve direct-color fast paths and mask extraction
static int Bmp_TryEncodePalettised(const IMG_strctBuffer *imgIn,
                                   const BMPOPT_strctEncodeOptions *optIn,
                                   uint8_t arrPalette[], uint8_t arrIndices[],
                                   int aiMap[], IMG_strctBytes mbufOut, int iBound,
                                   int *piWritten, int *pbOverflow,
                                   char sReason[]); // write exact palette/indices, optionally RLE, the pixels in place first and the headers in front
static int Bmp_TryBuildPalette(const IMG_strctBuffer *imgIn, int iMaxColors,
                               uint8_t arrPalette[], int *piCountOut,
                               uint8_t arrIndices[], int aiMap[],
                               char sReason[]); // number first-seen colors into the caller's palette, index and lookup tables
static void Bmp_ReadRgba(const IMG_strctBuffer *imgIn, int iPixel, int *piRed,
                         int *piGreen, int *piBlue, int *piAlpha); // one pixel as R, G, B, A, gray widened and a missing alpha opaque
static int Bmp_WritePackedRow(BYTEW_strctWriter *bwIo, const uint8_t arrIndices[],
                               int iRowStart, int iWidth, int iBpp); // append a packed palette row and propagate write failure
static int Bmp_WriteRle8Row(BYTEW_strctWriter *bwIo, const uint8_t arrIndices[],
                            int iRowStart, int iWidth); // append one row's eight-bit runs and literal groups, no end-of-line
static int Bmp_CountRun8(const uint8_t arrIndices[], int iRowStart,
                         int iWidth, int iX); // count a repeated-index run within its row and byte-count limit
static int Bmp_FlushRle8Literals(BYTEW_strctWriter *bwIo,
                                 const uint8_t arrIndices[], int iStart, int iCount); // append a gathered eight-bit literal sequence and propagate failure
static int Bmp_WriteRle4Row(BYTEW_strctWriter *bwIo, const uint8_t arrIndices[],
                            int iRowStart, int iWidth); // append one row's four-bit alternating-pair runs and literal groups, no end-of-line
static int Bmp_CountRun4(const uint8_t arrIndices[], int iRowStart,
                         int iWidth, int iX); // count an alternating pair within its row and byte-count limit
static int Bmp_FlushRle4Literals(BYTEW_strctWriter *bwIo,
                                 const uint8_t arrIndices[], int iStart, int iCount);  // append gathered four-bit literals and propagate failure
static void Bmp_FlipVertically(IMG_strctBuffer *imgIo);                                // swap stored row pairs in the decoded eight-bit buffer
static void Bmp_ForceOpaque(IMG_strctBuffer *imgIo);                                   // apply the source all-zero-alpha compatibility fixup
static int Bmp_TryExpectByte(BYTER_strctReader *brIo, int iExpected,
                             char sReason[]);                        // consume and check one signature byte
static int Bmp_HighBit(uint32_t uValue);                             // find the highest set bit without platform intrinsics
static int Bmp_BitCount(uint32_t uValue);                            // count set bits with the source parallel sums
static int Bmp_ShiftSigned(uint32_t uValue, int iShift, int iBits);  // preserve the exact source replication tables and mask scaling
static int Bmp_Signed32(uint32_t uValue);                            // preserve unchecked signed-32-bit interpretation without out-of-range signed casts
static void Bmp_SetReason(char sReason[], int iReasonSize,
                           const char *sFormat, ...); // bounded caller-owned diagnostics without allocation

/*----------------------------------------------------------------------------*/
/* BMP_DefaultEncodeOptions:                                                  */
/*                                                                            */
/* Returns the settings used when a caller passes null options: 24-bit        */
/* bottom-up, which is the most widely readable BMP there is.  A              */
/* named factory returns a plain value record without allocation.             */
/*                                                                            */
/* Note that 24 is the default even for a source WITH alpha.  That is         */
/* deliberate: silently promoting to 32-bit would change the file's           */
/* shape based on its content, and a caller who wants alpha preserved         */
/* should say so.  BMP_TryEncodeSizes refuses rather than discards -- see     */
/* there.  In this library BMP_TryEncodeSizes and BMP_TryEncodeInto call it,  */
/* each for a null optIn.                                                     */
/*                                                                            */
/* Arguments:                                                                 */
/*     None.                                                                  */
/*                                                                            */
/* Returns:                                                                   */
/*     BMPOPT_strctEncodeOptions : A value record with defaults set.          */
/*----------------------------------------------------------------------------*/

BMPOPT_strctEncodeOptions BMP_DefaultEncodeOptions(void)
{
    BMPOPT_strctEncodeOptions optNew;

    /* Each field set by name: a local C record has no implicit defaults,   */
    /* zero is a depth the encoder refuses and the other two read better    */
    /* stated.                                                              */
    optNew.BMPOPT_iBitsPerPixel = 24;
    optNew.BMPOPT_bTopDown      = FALSE;
    optNew.BMPOPT_bRleCompress  = FALSE;

    /* The new value record, the caller's to use as it stands. */
    return(optNew);
}

/*----------------------------------------------------------------------------*/
/* BMP_TryDecode:                                                             */
/*                                                                            */
/* Decodes a BMP into an 8-bit buffer with 3 or 4 channels, choosing          */
/* 4 when the masks in force name an alpha channel -- the file's own,         */
/* or the default alpha mask a 32-bit BI_RGB file takes -- and 3              */
/* otherwise.                                                                 */
/*                                                                            */
/* The allocating cover of the buffer forms: BMP_TryMeasureDecode gives the   */
/* picture's shape from a parse that allocates nothing, then a                */
/* BMP_DECODE_PALETTE_BYTES table and the picture are made (IMG_TryAllocate's */
/* own refusal, or an out-of-memory reason for the table, answered FALSE),    */
/* and BMP_TryDecodeInto decodes into them.  The picture is handed back only  */
/* when the decode succeeds; the table is freed either way.                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData : the buffer holding the BMP file; a null pointer is refused. */
/*     iOffset  : index of the first byte of the file.                        */
/*     iLength  : byte count of the whole file.                               */
/*     ppImgOut : receives the decoded image; null on failure.                */
/*     sReason  : receives "" on success, or why the file was rejected.       */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when ppImgOut holds the decoded image; FALSE a refusal,     */
/*           *ppImgOut then null.                                             */
/*----------------------------------------------------------------------------*/

int BMP_TryDecode(IMG_strctBytes mbufData, int iOffset,
                  int iLength, IMG_strctBuffer **ppImgOut,
                  char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    IMG_strctBuffer *imgNew;
    uint8_t *pPalette;
    int iWidth;
    int iHeight;
    int iChannels;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    /* Fail closed: the reason is cleared and nothing is owned yet. */
    imgNew = 0;
    pPalette = 0;
    Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (ppImgOut == 0)
    {   /* No slot can receive ownership of a complete decoded image. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: image output is null");
        return(FALSE);
    }

    /* A refusal never hands back partial pixels. */
    *ppImgOut = 0;

    /* The picture the file describes, from a parse that allocates nothing. */
    if (!BMP_TryMeasureDecode(IMG_Bytes(pData, iDataLength), iOffset, iLength,
                              &iWidth, &iHeight, &iChannels, sReason))
    {   /* The headers are refused; the measure's reason stands. */
        return(FALSE);
    }

    /* The picture, and the palette table the Into form reads colors into. */
    pPalette = calloc((size_t)BMP_DECODE_PALETTE_BYTES, 1);

    if (pPalette == 0 ||
        !IMG_TryAllocate(iWidth, iHeight, iChannels, IMG_BITS_8, &imgNew,
                         sReason))
    {   /* Geometry rejected by the allocator, which gives its reason, or   */
        /* no memory for the palette table.                                 */
        if (pPalette == 0)
        {   /* The table could not be made. */
            Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: not enough memory for palette");
        }
        free(pPalette);
        return(FALSE);
    }

    /* The one implementation, into the picture and table just made. */
    if (!BMP_TryDecodeInto(IMG_Bytes(pData, iDataLength), iOffset, iLength, IMG_Bytes(pPalette, BMP_DECODE_PALETTE_BYTES), imgNew, sReason))
    {   /* A refusal of the pixel data; both are released. */
        free(pPalette);
        IMG_Release(&imgNew);
        return(FALSE);
    }

    /* Handed back only now, so no failure above left a half-made image. */
    *ppImgOut = imgNew;
    free(pPalette);

    /* Header understood, pixels read, row order corrected. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* BMP_TryMeasureDecode:                                                      */
/*                                                                            */
/* Parses a BMP file's headers and says the picture BMP_TryDecodeInto will    */
/* need: width, height and channel count (3, or 4 when an alpha mask is       */
/* present), always 8-bit.  It allocates nothing and reads no pixel; every    */
/* header refusal is made here, in the decoder's words.                       */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData   : the buffer holding the BMP file; a null pointer is        */
/*                  refused.                                                  */
/*     iOffset    : index of the file's first byte.                           */
/*     iLength    : byte count of the whole file.                             */
/*     piWidth    : receives the width; 0 on failure.  A null pointer is      */
/*                  refused.                                                  */
/*     piHeight   : receives the height; 0 on failure.  A null pointer is     */
/*                  refused.                                                  */
/*     piChannels : receives 3 or 4; 0 on failure.  A null pointer is         */
/*                  refused.                                                  */
/*     sReason    : receives "" on success, or why the file was refused.      */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the three sizes describe the file's picture.           */
/*----------------------------------------------------------------------------*/

int BMP_TryMeasureDecode(IMG_strctBytes mbufData, int iOffset,
                         int iLength, int *piWidth, int *piHeight,
                         int *piChannels, char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    BYTER_strctReader brIn;
    uint32_t uMaskR;
    uint32_t uMaskG;
    uint32_t uMaskB;
    uint32_t uMaskA;
    int iPixelOffset;
    int iHeaderSize;
    int iHeightRaw;
    int iBitsPerPixel;
    int iCompression;
    int bBottomUp;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    /* Fail closed: the reason is cleared before any test. */
    Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (piWidth == 0 || piHeight == 0 || piChannels == 0)
    {   /* The sizes have nowhere to go. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: size output is null");
        return(FALSE);
    }

    /* The one header walk the decoder itself uses, so both refuse alike. */
    if (!Bmp_TryReadLayout(IMG_Bytes(pData, iDataLength), iOffset, iLength, &brIn,
                           &iPixelOffset, &iHeaderSize, piWidth, &iHeightRaw,
                           piHeight, &iBitsPerPixel, &iCompression, &uMaskR,
                           &uMaskG, &uMaskB, &uMaskA, piChannels, &bBottomUp,
                           sReason))
    {   /* The headers named their own problem. */
        *piWidth = 0;
        *piHeight = 0;
        *piChannels = 0;
        return(FALSE);
    }

    /* The reader is borrowed state only; nothing else was acquired. */
    BYTER_Release(&brIn);

    /* The sizes stand. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Bmp_TryReadLayout:                                                         */
/*                                                                            */
/* The header walk BMP_TryMeasureDecode and BMP_TryDecodeInto share: the      */
/* window checked, a reader set over it, the headers parsed, the row order    */
/* and the real height worked out from the signed height, the dimensions      */
/* range-checked, and the channel count chosen by stb's rule.  The reader is  */
/* left just past the headers, ready for the palette or the pixels.           */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData       : The buffer holding the file, as the decoder takes it. */
/*     iOffset        : Index of the file's first byte.                       */
/*     iLength        : Byte count of the whole file.                         */
/*     brOut          : Receives the reader over the window.                  */
/*     piPixelOffset  : Receives where the pixel data begins.                 */
/*     piHeaderSize   : Receives the DIB header's size, its dialect.          */
/*     piWidth        : Receives the width.                                   */
/*     piHeightRaw    : Receives the signed height as stored.                 */
/*     piHeight       : Receives the real height (its magnitude).             */
/*     piBitsPerPixel : Receives the bit depth.                               */
/*     piCompression  : Receives the compression identifier.                  */
/*     puMaskR        : Receives the red mask in force.                       */
/*     puMaskG        : Receives the green mask in force.                     */
/*     puMaskB        : Receives the blue mask in force.                      */
/*     puMaskA        : Receives the alpha mask in force, 0 for none.         */
/*     piChannels    : Receives 3 or 4.                                       */
/*     pbBottomUp    : Receives TRUE when the rows are stored bottom first.   */
/*     sReason       : The optional diagnostic, IMG_REASON_BYTES long.        */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the layout stands; FALSE with the reason set.          */
/*----------------------------------------------------------------------------*/

static int Bmp_TryReadLayout(IMG_strctBytes mbufData, int iOffset,
                             int iLength, BYTER_strctReader *brOut,
                             int *piPixelOffset, int *piHeaderSize, int *piWidth,
                             int *piHeightRaw, int *piHeight, int *piBitsPerPixel,
                             int *piCompression, uint32_t *puMaskR, uint32_t *puMaskG,
                             uint32_t *puMaskB, uint32_t *puMaskA, int *piChannels,
                             int *pbBottomUp, char sReason[])
{
    uint8_t *pData;
    int iDataLength;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    /* No reader until the window has passed. */
    BYTER_Release(brOut);

    if (pData == 0)
    {   /* Missing argument, not malformed image data: the caller's bug,   */
        /* reported through the FALSE answer and the reason.               */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: input buffer is null");
        return(FALSE);
    }

    if (!IMGDEC_TryValidateWindow(IMG_Bytes(pData, iDataLength), iOffset, iLength, sReason))
    {   /* The window itself is unusable; pass its reason up. */
        return(FALSE);
    }

    /* A reader over the window, so every offset below, the file's     */
    /* own pixel offset included, counts from the file's first byte.   */
    if (!BYTER_Init(brOut, IMG_Bytes(pData, iDataLength), iOffset, iLength))
    {   /* A guard over the shared validator's already checked window. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: reader window is invalid");
        return(FALSE);
    }

    if (!Bmp_TryParseHeader(brOut, piPixelOffset, piHeaderSize, piWidth,
                            piHeightRaw, piBitsPerPixel, piCompression,
                            puMaskR, puMaskG, puMaskB, puMaskA, sReason))
    {   /* The header named its own problem. */
        return(FALSE);
    }

    /* A POSITIVE height means bottom-up, which is the surprising   */
    /* default; negative means top-down.  See the file header.      */
    *pbBottomUp = (*piHeightRaw > 0);

    if (*piHeightRaw < 0)
    {   /* Top-down: the magnitude is the real height. */
        *piHeight = Bmp_Signed32(UINT32_C(0) - (uint32_t)(*piHeightRaw));
    }
    else
    {   /* Bottom-up: the value is the height as it stands. */
        *piHeight = *piHeightRaw;
    }

    if (*piWidth < 1 || *piHeight < 1)
    {   /* A zero or negative width, or a zero height, has no pixels.      */
        /* The height's most negative value lands here too: its unsigned   */
        /* negation reconstructs INT32_MIN, still negative.                */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: dimensions %dx%d are not positive", *piWidth, *piHeight);
        return(FALSE);
    }

    if (*piWidth > IMG_MAX_DIMENSION || *piHeight > IMG_MAX_DIMENSION)
    {   /* Over the buffer's per-side limit, stb's STBI_MAX_DIMENSIONS   */
        /* role: taken as corruption before any allocation is tried.     */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: dimensions %dx%d exceed the limit", *piWidth, *piHeight);
        return(FALSE);
    }

    /* stb's channel rule, kept exactly: an alpha MASK is what makes    */
    /* the image four-channel, not the bit depth.  The 24-bit special   */
    /* case is stb's, for a V4 header declaring an alpha mask beside    */
    /* 24-bit pixels that have nowhere to put alpha.  No file reaches   */
    /* it: Bmp_TryParseHeader refuses BI_BITFIELDS at 24 bits, and      */
    /* Bmp_SetMaskDefaults zeroes every other 24-bit file's masks, as   */
    /* stb does both.  Kept as stb keeps it.                            */
    if (*piBitsPerPixel == 24 && *puMaskA == 0xFF000000u)
    {   /* Alpha mask present but unstorable at this depth; ignore it. */
        *piChannels = 3;
    }
    else if (*puMaskA != 0u)
    {   /* A real alpha mask, so the image has four channels. */
        *piChannels = 4;
    }
    else
    {   /* No alpha anywhere. */
        *piChannels = 3;
    }

    /* The layout stands. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* BMP_TryDecodeInto:                                                         */
/*                                                                            */
/* Decodes a BMP file into a picture the caller passes in.  It allocates      */
/* nothing: the picture must be exactly BMP_TryMeasureDecode's shape, 8-bit,  */
/* its sample array that size or larger, and a palettised file's colors are   */
/* read into the caller's table of BMP_DECODE_PALETTE_BYTES bytes or more     */
/* (unused, and may be null, for a direct-color file).  A wrong shape or a    */
/* short table is refused before a pixel is written.                          */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData    : the buffer holding the BMP file; a null pointer is       */
/*                   refused.                                                 */
/*     iOffset     : index of the file's first byte.                          */
/*     iLength     : byte count of the whole file.                            */
/*     mbufPalette : the caller's palette table (scratch); for a palettised   */
/*                   file a null pointer or one under                         */
/*                   BMP_DECODE_PALETTE_BYTES is refused, and a direct-color  */
/*                   file never reads it.                                     */
/*     imgOut      : the caller's picture, written in place; a null pointer   */
/*                   or a wrong shape is refused.                             */
/*     sReason     : receives "" on success, or why it was refused.           */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when imgOut holds the file's picture, rows in top-down      */
/*           order; FALSE leaves its samples undefined.                       */
/*----------------------------------------------------------------------------*/

int BMP_TryDecodeInto(IMG_strctBytes mbufData, int iOffset,
                      int iLength, IMG_strctBytes mbufPalette,
                      IMG_strctBuffer *imgOut, char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    uint8_t *pPalette;
    int iPaletteLength;
    BYTER_strctReader brIn;
    uint32_t uMaskR;
    uint32_t uMaskG;
    uint32_t uMaskB;
    uint32_t uMaskA;
    uint32_t uAllAlpha;
    int iPixelOffset;
    int iHeaderSize;
    int iWidth;
    int iHeightRaw;
    int iHeight;
    int iBitsPerPixel;
    int iCompression;
    int iPaletteSize;
    int iChannels;
    int bBottomUp;
    int bAlphaFixup;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;
    pPalette = mbufPalette.IMGBY_pData;
    iPaletteLength = mbufPalette.IMGBY_iCount;

    /* Fail closed: the reason is cleared before any test. */
    Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    /* The headers first, every refusal in the measure's words. */
    if (!Bmp_TryReadLayout(IMG_Bytes(pData, iDataLength), iOffset, iLength, &brIn,
                           &iPixelOffset, &iHeaderSize, &iWidth, &iHeightRaw,
                           &iHeight, &iBitsPerPixel, &iCompression, &uMaskR,
                           &uMaskG, &uMaskB, &uMaskA, &iChannels, &bBottomUp,
                           sReason))
    {   /* The file is refused; nothing has been written. */
        goto BMP_TryDecodeInto_error_cleanup;
    }

    if (imgOut == 0 || !IMG_TryValidate(imgOut, sReason))
    {   /* No picture, or one whose own fields cannot be trusted. */
        if (imgOut == 0)
        {   /* The null case has no reason of its own yet. */
            Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: output picture is null");
        }
        goto BMP_TryDecodeInto_error_cleanup;
    }

    if (imgOut->IMG_iWidth != iWidth || imgOut->IMG_iHeight != iHeight ||
        imgOut->IMG_iChannels != iChannels || imgOut->IMG_iBitsPerSample != IMG_BITS_8)
    {   /* Not the file's shape: refused rather than decoded into a   */
        /* picture that would describe the pixels wrongly.            */
        Bmp_SetReason(sReason, IMG_REASON_BYTES,
                      "BMP: the output picture is %dx%d, %d channels, %d-bit; the file needs %dx%d, %d channels, 8-bit",
                      imgOut->IMG_iWidth, imgOut->IMG_iHeight, imgOut->IMG_iChannels,
                      imgOut->IMG_iBitsPerSample, iWidth, iHeight, iChannels);
        goto BMP_TryDecodeInto_error_cleanup;
    }

    /* Palette, for the sub-16-bit depths.  Absent otherwise, and the   */
    /* direct path below never reads these two.                         */
    iPaletteSize = 0;

    if (iBitsPerPixel < 16)
    {   /* Palettised: the table sits between the DIB header and the pixels,   */
        /* and is read into the caller's table, which must hold all 256.       */
        if (pPalette == 0 || iPaletteLength < BMP_DECODE_PALETTE_BYTES)
        {   /* No room for the colors. */
            Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: a palettised file needs a %d-byte palette table",
                          BMP_DECODE_PALETTE_BYTES);
            goto BMP_TryDecodeInto_error_cleanup;
        }

        if (!Bmp_TryReadPalette(&brIn, iHeaderSize, iPixelOffset,
                                pPalette, &iPaletteSize, sReason))
        {   /* The palette could not be read; the reader says why. */
            goto BMP_TryDecodeInto_error_cleanup;
        }
    }
    else if (iPixelOffset < BYTER_Position(&brIn) ||
             (iPixelOffset - BYTER_Position(&brIn)) > BMP_MAX_EXTRA_DATA)
    {   /* Direct color, with no palette, so the pixels follow the         */
        /* consumed header fields -- with at most                          */
        /* BMP_MAX_EXTRA_DATA bytes between, as stb's no-palette test      */
        /* has it. An offset inside consumed fields would decode them as   */
        /* pixels and report success; one far past them is a corrupt       */
        /* file. Nothing has been written to the picture yet.              */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: pixel data offset %d is not within %d bytes after the %d bytes of headers", iPixelOffset, BMP_MAX_EXTRA_DATA, BYTER_Position(&brIn));
        goto BMP_TryDecodeInto_error_cleanup;
    }

    /* Seek to the pixel data.  stb tracks a running "extra_read"      */
    /* count and skips relative to it; using the file's own absolute   */
    /* offset instead is equivalent and removes a whole class of       */
    /* off-by-one, because the offset is exactly what the field        */
    /* means. The tests above have placed it after the headers.        */
    if (!BYTER_TrySeek(&brIn, iPixelOffset))
    {   /* The declared pixel offset is outside the file. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: pixel data offset %d is outside the file", iPixelOffset);
        goto BMP_TryDecodeInto_error_cleanup;
    }

    /* Starts at zero for every path, as the only path that writes it   */
    /* is the direct one.                                               */
    uAllAlpha = 0u;

    /* The fixup is armed only for a 32-bit BI_RGB file, where stb's      */
    /* all_a starts at zero: there the defaults gave the file an alpha    */
    /* mask it never stated.  Every other file keeps its alpha as read.   */
    bAlphaFixup = (iBitsPerPixel == 32 && iCompression == BMP_BI_RGB);

    if (iCompression == BMP_BI_RLE8 || iCompression == BMP_BI_RLE4)
    {   /* Run-length encoded palettised data.  A different shape     */
        /* entirely from the packed-row form below: the stream is a   */
        /* sequence of operations rather than rows of indices.        */
        if (!Bmp_TryDecodeRle(&brIn, imgOut, IMG_Bytes(pPalette, iPaletteSize),
                              iBitsPerPixel, iChannels, sReason))
        {   /* The RLE stream was malformed; the decoder says how. */
            goto BMP_TryDecodeInto_error_cleanup;
        }
    }
    else if (iBitsPerPixel < 16)
    {   /* Palettised path: indices into the table just read. */
        if (!Bmp_TryDecodePalettised(&brIn, imgOut, IMG_Bytes(pPalette, iPaletteSize),
                                     iBitsPerPixel, iChannels, sReason))
        {   /* Pixel data ran out or an index was out of range. */
            goto BMP_TryDecodeInto_error_cleanup;
        }
    }
    else
    {   /* Direct-color path: 16, 24 or 32 bits per pixel. */
        if (!Bmp_TryDecodeDirect(&brIn, imgOut, iBitsPerPixel, iChannels,
                                 uMaskR, uMaskG, uMaskB, uMaskA,
                                 &uAllAlpha, sReason))
        {   /* Pixel data ran out, or the masks were unusable. */
            goto BMP_TryDecodeInto_error_cleanup;
        }
    }

    /* THE COMPATIBILITY FIXUP, from stb; the file header says why.      */
    /* Armed only as above, so a palettised, RLE or BI_BITFIELDS image   */
    /* is never touched, and a stated alpha of zero stays transparent.   */
    if (iChannels == 4 && bAlphaFixup && uAllAlpha == 0u)
    {   /* A 32-bit BI_RGB file whose every alpha was zero: the whole   */
        /* channel is taken as opaque.                                  */
        Bmp_ForceOpaque(imgOut);
    }

    /* The flip comes last, as every path above wrote stored rows from   */
    /* the buffer's top and the fixup is indifferent to row order.       */
    if (bBottomUp)
    {   /* The file stored the bottom row first, so put it back. */
        Bmp_FlipVertically(imgOut);
    }

    /* Only borrowed reader state is held; the picture stays the caller's. */
    BYTER_Release(&brIn);

    /* Header understood, pixels read, row order corrected. */
    return(TRUE);

    /* A refusal: the reader released, the picture's samples undefined. */
BMP_TryDecodeInto_error_cleanup:
    BYTER_Release(&brIn);

    /* The caller decides what to do with its picture. */
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* Bmp_TryParseHeader:                                                        */
/*                                                                            */
/* Reads the 14-byte file header and the DIB header that follows it,          */
/* resolving the channel masks for whichever dialect this is.                 */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo            : Reader positioned at the file's first byte;          */
/*                       left positioned after the DIB header.                */
/*     piOffsetOut     : Receives the pixel-data offset.                      */
/*     piHeaderSizeOut : Receives the DIB header size.                        */
/*     piWidthOut      : Receives the width.                                  */
/*     piHeightOut     : Receives the RAW height, sign included.              */
/*     piBppOut        : Receives the bits per pixel.                         */
/*     piCompressOut   : Receives the compression identifier.                 */
/*     puMaskROut      : Receives the red channel mask.                       */
/*     puMaskGOut      : Receives the green channel mask.                     */
/*     puMaskBOut      : Receives the blue channel mask.                      */
/*     puMaskAOut      : Receives the alpha channel mask, 0 for none.         */
/*     sReason         : Receives "" or the first problem found.              */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the header is a dialect this codec reads; FALSE a      */
/*           refusal, the outs then cleared and not to be used.               */
/*----------------------------------------------------------------------------*/

static int Bmp_TryParseHeader(BYTER_strctReader *brIo, int *piOffsetOut,
                              int *piHeaderSizeOut, int *piWidthOut,
                              int *piHeightOut, int *piBppOut,
                              int *piCompressOut, uint32_t *puMaskROut,
                              uint32_t *puMaskGOut, uint32_t *puMaskBOut,
                              uint32_t *puMaskAOut, char sReason[])
{
    uint32_t uOffset;
    uint32_t uHeaderSize;
    uint32_t uWidth;
    uint32_t uHeight;
    int iPlanes;
    int i;

    /* Every out cleared first, so a refusal anywhere below leaves a   */
    /* defined set behind; the caller reads none of them on false.     */
    (*piOffsetOut)     = 0;
    (*piHeaderSizeOut) = 0;
    (*piWidthOut)      = 0;
    (*piHeightOut)     = 0;
    (*piBppOut)        = 0;
    (*piCompressOut)   = BMP_BI_RGB;
    (*puMaskROut)      = 0u;
    (*puMaskGOut)      = 0u;
    (*puMaskBOut)      = 0u;
    (*puMaskAOut)      = 0u;
    Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (BYTER_Remaining(brIo) < BMP_FILE_HEADER_SIZE)
    {   /* Not even a file header's worth of bytes. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: file is too short to hold a header");
        return(FALSE);
    }

    if (!Bmp_TryExpectByte(brIo, (int)'B', sReason) ||
        !Bmp_TryExpectByte(brIo, (int)'M', sReason))
    {   /* Missing the "BM" signature; not a BMP at all.  One message    */
        /* replaces whichever of Bmp_TryExpectByte's it wrote, as the    */
        /* length test above has already ruled the truncated case out.   */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: missing 'BM' signature");
        return(FALSE);
    }

    /* The file size, which nothing here needs, and two reserved words.   */
    /* The length test above covers all three.                            */
    BYTER_TrySkip(brIo, 4);
    BYTER_TrySkip(brIo, 2);
    BYTER_TrySkip(brIo, 2);

    if (!BYTER_TryReadU32LE(brIo, &uOffset))
    {   /* Truncated before the pixel offset. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: truncated file header");
        return(FALSE);
    }

    if (!BYTER_TryReadU32LE(brIo, &uHeaderSize))
    {   /* Truncated before the DIB header's own length field. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: truncated DIB header");
        return(FALSE);
    }

    /* Read as unsigned then range-checked before narrowing, so a   */
    /* damaged 0xFFFFFFFF cannot arrive as -1 and pass a later      */
    /* "is it positive" test.  stb's own test is the same idea      */
    /* with a signed read.                                          */
    if (uOffset > (uint32_t)INT_MAX || uHeaderSize > (uint32_t)INT_MAX)
    {   /* Absurd values; corrupt header. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: header offset or size is implausibly large");
        return(FALSE);
    }

    /* The narrowing the test above has made safe. */
    (*piOffsetOut)     = (int)uOffset;
    (*piHeaderSizeOut) = (int)uHeaderSize;

    if ((*piHeaderSizeOut) != BMP_HDR_CORE && (*piHeaderSizeOut) != BMP_HDR_INFO &&
        (*piHeaderSizeOut) != BMP_HDR_A56 && (*piHeaderSizeOut) != BMP_HDR_V4 &&
        (*piHeaderSizeOut) != BMP_HDR_V5)
    {   /* An unknown dialect.  Refusing beats guessing at field positions. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: DIB header size %d is not 12, 40, 56, 108 or 124", (*piHeaderSizeOut));
        return(FALSE);
    }

    if ((*piHeaderSizeOut) == BMP_HDR_CORE)
    {   /* OS/2 core header stores the dimensions as 16-bit values. */
        if (!BYTER_TryReadU16LE(brIo, &(*piWidthOut)) ||
            !BYTER_TryReadU16LE(brIo, &(*piHeightOut)))
        {   /* Truncated inside the core header. */
            Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: truncated BITMAPCOREHEADER");
            return(FALSE);
        }
    }
    else
    {   /* Every later header stores them as signed 32-bit values,     */
        /* and the SIGN of the height is what selects the row order.   */
        if (!BYTER_TryReadU32LE(brIo, &uWidth) || !BYTER_TryReadU32LE(brIo, &uHeight))
        {   /* Truncated inside the DIB header. */
            Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: truncated DIB header dimensions");
            return(FALSE);
        }

        /* Reinterpreted, not range-tested: the bit pattern IS the   */
        /* signed value, and the caller judges width and height.     */
        (*piWidthOut)  = Bmp_Signed32(uWidth);
        (*piHeightOut) = Bmp_Signed32(uHeight);
    }

    if (!BYTER_TryReadU16LE(brIo, &iPlanes))
    {   /* Truncated before the plane count. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: truncated before the plane count");
        return(FALSE);
    }

    if (iPlanes != 1)
    {   /* Microsoft's BITMAPINFOHEADER says this value must be 1, and   */
        /* stb refuses anything else too.                                */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: plane count %d is not 1", iPlanes);
        return(FALSE);
    }

    if (!BYTER_TryReadU16LE(brIo, &(*piBppOut)))
    {   /* Truncated before the bit depth. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: truncated before the bit depth");
        return(FALSE);
    }

    if ((*piHeaderSizeOut) == BMP_HDR_CORE)
    {   /* The core header ends here; it has no compression field and   */
        /* no masks, so the defaults stand.                             */
        Bmp_SetMaskDefaults((*piBppOut), BMP_BI_RGB, &(*puMaskROut), &(*puMaskGOut),
                            &(*puMaskBOut), &(*puMaskAOut));
        return(TRUE);
    }

    if (!BYTER_TryReadU32LE(brIo, &uWidth))
    {   /* Truncated before the compression field (uWidth is reused as   */
        /* its scratch read).                                            */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: truncated before the compression field");
        return(FALSE);
    }

    /* Reinterpreted as signed, so a wild value fails the tests below   */
    /* as "not recognised" whichever way its top bit lies.              */
    (*piCompressOut) = Bmp_Signed32(uWidth);

    if ((*piCompressOut) == BMP_BI_RLE8 && (*piBppOut) != 8)
    {   /* BI_RLE8 is defined only for 8-bit images. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: BI_RLE8 requires 8 bits per pixel, not %d", (*piBppOut));
        return(FALSE);
    }

    if ((*piCompressOut) == BMP_BI_RLE4 && (*piBppOut) != 4)
    {   /* BI_RLE4 is defined only for 4-bit images. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: BI_RLE4 requires 4 bits per pixel, not %d", (*piBppOut));
        return(FALSE);
    }

    if ((*piCompressOut) == BMP_BI_JPEG || (*piCompressOut) == BMP_BI_PNG)
    {   /* A whole other file embedded in the BMP container. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: embedded JPEG/PNG compression is not supported");
        return(FALSE);
    }

    if ((*piCompressOut) != BMP_BI_RGB && (*piCompressOut) != BMP_BI_BITFIELDS &&
        (*piCompressOut) != BMP_BI_RLE8 && (*piCompressOut) != BMP_BI_RLE4)
    {   /* A compression identifier this codec does not recognise,   */
        /* whether or not the format defines it.                     */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: compression %d is not recognised", (*piCompressOut));
        return(FALSE);
    }

    if (((*piCompressOut) == BMP_BI_RLE8 || (*piCompressOut) == BMP_BI_RLE4) && (*piHeightOut) < 0)
    {   /* Microsoft's own rule (BITMAPINFOHEADER: for compressed       */
        /* formats biHeight must be positive).  Refusing it is not      */
        /* strictness for its own sake -- the delta is defined as       */
        /* moving UP from the current position, which needs the first   */
        /* stored row to be the bottom one.                             */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: a top-down DIB cannot be RLE compressed");
        return(FALSE);
    }

    if ((*piCompressOut) == BMP_BI_BITFIELDS && (*piBppOut) != 16 && (*piBppOut) != 32)
    {   /* Masks only mean anything at the two depths that have spare bits. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: BI_BITFIELDS requires 16 or 32 bits per pixel, not %d", (*piBppOut));
        return(FALSE);
    }

    /* Image byte size (0 is legal), the two resolutions, colors used    */
    /* and important colors: nothing below reads any of them, but they   */
    /* are part of the header, so a file that ends inside them is        */
    /* refused.  A skip that fails leaves the reader where it was, and   */
    /* nothing later would notice: the pixel offset could then point     */
    /* inside the declared header and its bytes decode as pixels.        */
    if (!BYTER_TrySkip(brIo, 4) || !BYTER_TrySkip(brIo, 4) ||
        !BYTER_TrySkip(brIo, 4) || !BYTER_TrySkip(brIo, 4) ||
        !BYTER_TrySkip(brIo, 4))
    {   /* The declared header runs past the end of the file. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES,
            "BMP: the file ends inside its %d-byte header", *piHeaderSizeOut);
        return(FALSE);
    }

    if ((*piHeaderSizeOut) == BMP_HDR_INFO)
    {   /* BITMAPINFOHEADER: it holds no masks, so at BI_BITFIELDS   */
        /* three follow it, and a direct depth otherwise takes the   */
        /* defaults; a palettised one needs none.                    */
        if ((*piBppOut) == 16 || (*piBppOut) == 32)
        {   /* These depths need masks, from the header or by default. */
            if ((*piCompressOut) == BMP_BI_BITFIELDS)
            {   /* Three explicit masks follow the header proper. */
                if (!BYTER_TryReadU32LE(brIo, &(*puMaskROut)) ||
                    !BYTER_TryReadU32LE(brIo, &(*puMaskGOut)) ||
                    !BYTER_TryReadU32LE(brIo, &(*puMaskBOut)))
                {   /* Truncated inside the mask triple. */
                    Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: truncated BI_BITFIELDS masks");
                    return(FALSE);
                }

                if ((*puMaskROut) == (*puMaskGOut) && (*puMaskGOut) == (*puMaskBOut))
                {   /* Three identical masks cannot separate three      */
                    /* channels.  stb refuses this outright and notes   */
                    /* it is undocumented but produced by Photoshop.    */
                    Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: BI_BITFIELDS masks are all identical");
                    return(FALSE);
                }
            }
            else
            {   /* BI_RGB at these depths uses the standard layouts. */
                Bmp_SetMaskDefaults((*piBppOut), (*piCompressOut), &(*puMaskROut), &(*puMaskGOut),
                                    &(*puMaskBOut), &(*puMaskAOut));
            }
        }
    }
    else
    {   /* The 56-byte BITMAPV3INFOHEADER, V4 and V5: four masks in   */
        /* the header proper.  The 56-byte one ends with them; stb    */
        /* skips them, the departure the file header records.         */
        if (!BYTER_TryReadU32LE(brIo, &(*puMaskROut)) ||
            !BYTER_TryReadU32LE(brIo, &(*puMaskGOut)) ||
            !BYTER_TryReadU32LE(brIo, &(*puMaskBOut)) ||
            !BYTER_TryReadU32LE(brIo, &(*puMaskAOut)))
        {   /* Truncated inside the header's mask quad. */
            Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: truncated header masks");
            return(FALSE);
        }

        if ((*piCompressOut) != BMP_BI_BITFIELDS)
        {   /* Not BI_BITFIELDS, which keeps its stated masks (stb, "as    */
            /* per docs"): the defaults replace R, G and B at 16 bits,     */
            /* keeping the stated alpha, and all four at 32; every other   */
            /* depth zeroes every mask.                                    */
            Bmp_SetMaskDefaults((*piBppOut), (*piCompressOut), &(*puMaskROut), &(*puMaskGOut),
                                &(*puMaskBOut), &(*puMaskAOut));
        }

        if ((*piHeaderSizeOut) != BMP_HDR_A56)
        {   /* V4 or V5: the color space type, then twelve words of      */
            /* endpoints and gamma, none of which affects a pixel this   */
            /* codec writes.  Each skip is tested, so a header cut       */
            /* short is refused by name rather than read as if whole.    */
            if (!BYTER_TrySkip(brIo, 4))
            {   /* Truncated before the color space type. */
                Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: truncated V4/V5 header");
                return(FALSE);
            }

            for (i = 0; i < 12; i++)
            {   /* One color space word per iteration. */
                if (!BYTER_TrySkip(brIo, 4))
                {   /* Truncated inside the endpoints or the gamma. */
                    Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: truncated V4/V5 header");
                    return(FALSE);
                }
            }

            if ((*piHeaderSizeOut) == BMP_HDR_V5)
            {   /* V5 adds rendering intent, the ICC profile's offset   */
                /* and size, and a reserved word.  No profile is ever   */
                /* applied.                                             */
                for (i = 0; i < 4; i++)
                {   /* One V5 word per iteration. */
                    if (!BYTER_TrySkip(brIo, 4))
                    {   /* Truncated inside V5's last four words. */
                        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: truncated V5 header");
                        return(FALSE);
                    }
                }
            }
        }
    }

    /* Header understood and masks resolved. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Bmp_SetMaskDefaults:                                                       */
/*                                                                            */
/* Fills in the channel masks a BI_RGB file does not state.                   */
/*                                                                            */
/* 16-bit BI_RGB is X1R5G5B5 -- five bits each with one wasted, NOT           */
/* R5G6B5 (Microsoft's BITMAPINFOHEADER: "always RGB 555").  Assuming         */
/* 565 reads red and green one bit out of place, halving the red and          */
/* leaning the picture green, which is exactly the kind of "nearly            */
/* right" bug that survives casual inspection.                                */
/*                                                                            */
/* Transcoded from stbi__bmp_set_mask_defaults: at any depth but 16           */
/* and 32 every mask is zero, as stb's last branch has it, since              */
/* masks mean nothing there and an alpha mask left standing would             */
/* give a palettised or 24-bit image a fourth channel.  Only the              */
/* 56-byte, V4 and V5 calls can arrive holding a mask there.  stb             */
/* applies that branch to BI_RGB alone and refuses RLE; this file             */
/* reads RLE and zeroes its masks the same way.                               */
/*                                                                            */
/* Arguments:                                                                 */
/*     iBpp      : Bits per pixel.                                            */
/*     iCompress : Compression identifier.                                    */
/*     puMaskRIo : Red mask, written when a default applies.                  */
/*     puMaskGIo : Green mask.                                                */
/*     puMaskBIo : Blue mask.                                                 */
/*     puMaskAIo : Alpha mask.                                                */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the masks are written through the pointer parameters.           */
/*----------------------------------------------------------------------------*/

static void Bmp_SetMaskDefaults(int iBpp, int iCompress, uint32_t *puMaskRIo,
                                uint32_t *puMaskGIo, uint32_t *puMaskBIo,
                                uint32_t *puMaskAIo)
{
    if (iCompress == BMP_BI_BITFIELDS)
    {   /* The file stated its own masks; never override them. */
        return;
    }

    if (iBpp == 16)
    {   /* X1R5G5B5, the format's actual 16-bit layout.  The alpha    */
        /* mask is left as the header gave it, as stb's 16-bit        */
        /* branch leaves it: a 56-byte, V4 or V5 header naming the    */
        /* spare bit as alpha gives the image a fourth channel from   */
        /* it, and no all-alpha-zero fix-up applies at 16 bits        */
        /* (stb's applies at 32 alone), so a file whose alpha bit     */
        /* is never set reads fully transparent, as it does in stb.   */
        (*puMaskRIo) = 31u << 10;
        (*puMaskGIo) = 31u << 5;
        (*puMaskBIo) = 31u;
    }
    else if (iBpp == 32)
    {   /* B, G, R, A in memory order, so A occupies the top byte.       */
        /* The alpha mask being set here is what makes a 32-bit BI_RGB   */
        /* file decode as four channels, and is why the                  */
        /* all-alpha-zero fixup exists at all.                           */
        (*puMaskRIo) = 0xFFu << 16;
        (*puMaskGIo) = 0xFFu << 8;
        (*puMaskBIo) = 0xFFu;
        (*puMaskAIo) = 0xFFu << 24;
    }
    else
    {   /* Any other depth: no masks apply, so none is left standing. */
        (*puMaskRIo) = 0u;
        (*puMaskGIo) = 0u;
        (*puMaskBIo) = 0u;
        (*puMaskAIo) = 0u;
    }
}

/*----------------------------------------------------------------------------*/
/* Bmp_TryReadPalette:                                                        */
/*                                                                            */
/* Reads the color table that sits between the DIB header and the             */
/* pixel data, for the 1, 4 and 8 bit depths.                                 */
/*                                                                            */
/* Entries are 4 bytes (B, G, R, unused) in every dialect except the          */
/* 12-byte OS/2 core header, where they are 3 bytes with no padding.          */
/*                                                                            */
/* THE ENTRY COUNT IS DERIVED FROM THE PIXEL OFFSET rather than from          */
/* the header's "colors used" field, which is routinely zero even             */
/* when a palette is present.  The space between the end of the               */
/* header and the start of the pixels is the palette, so its size             */
/* divided by the entry size is the count.  stb computes this with a          */
/* running "extra_read" counter; the absolute arithmetic here is              */
/* easier to check against the file layout, and differs in one case:          */
/* for the 12-byte header stb subtracts 24, not 12, and so counts             */
/* four entries fewer in a full 256-entry table than this does.               */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo          : Reader; repositioned to the palette and left           */
/*                     after it.                                              */
/*     iHeaderSize   : DIB header size, which selects the entry size.         */
/*     iPixelOffset  : Where the pixel data begins.                           */
/*     arrPaletteOut : The caller's table of BMP_DECODE_PALETTE_BYTES bytes   */
/*                     (the decoder has checked its size); receives 4 bytes   */
/*                     per entry as R, G, B, A, the unused rest zero.         */
/*     piCountOut    : Receives the entry count.                              */
/*     sReason       : Receives "" or the problem found.                      */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when a usable palette was read; FALSE a refusal, the count  */
/*           then 0.                                                          */
/*----------------------------------------------------------------------------*/

static int Bmp_TryReadPalette(BYTER_strctReader *brIo, int iHeaderSize,
                              int iPixelOffset, uint8_t arrPaletteOut[],
                              int *piCountOut, char sReason[])
{
    int iEntrySize;
    int iPaletteStart;
    int iPaletteBytes;
    int iCount;
    int iRed;
    int iGreen;
    int iBlue;
    int i;

    /* Fail closed: no entries until the last lines. */
    (*piCountOut) = 0;
    Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (iHeaderSize == BMP_HDR_CORE)
    {   /* OS/2 entries are three bytes with no padding byte. */
        iEntrySize = 3;
    }
    else
    {   /* Every later dialect pads each entry to four bytes. */
        iEntrySize = 4;
    }

    /* The gap between the two headers' end and the pixels.  Neither    */
    /* can overflow: the header size is one of five small values, and   */
    /* the offset was range-tested as non-negative.                     */
    iPaletteStart = BMP_FILE_HEADER_SIZE + iHeaderSize;
    iPaletteBytes = iPixelOffset - iPaletteStart;

    if (iPaletteBytes < 0)
    {   /* The pixel data claims to start inside the header. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: pixel offset %d points inside the header", iPixelOffset);
        return(FALSE);
    }

    /* Whole entries only; a partial one at the gap's end is ignored,   */
    /* since the caller seeks to the pixels by the offset regardless.   */
    iCount = iPaletteBytes / iEntrySize;

    if (iCount < 1)
    {   /* A sub-16-bit image with no palette cannot be decoded at all. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: %d-byte palette expected before the pixels, but none is present", iEntrySize);
        return(FALSE);
    }

    if (iCount > BMP_MAX_PALETTE)
    {   /* More entries than an index can name; the gap is not a palette. */
        if (iPaletteBytes > (BMP_MAX_PALETTE * iEntrySize) + BMP_MAX_EXTRA_DATA)
        {   /* And far too large to be slack, so the header is corrupt. */
            Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: %d bytes between header and pixels is not a plausible palette", iPaletteBytes);
            return(FALSE);
        }

        /* Slack after a full table: the table is read and the rest   */
        /* left unread, where stb's "psize > 256" refuses the file.   */
        iCount = BMP_MAX_PALETTE;
    }

    if (!BYTER_TrySeek(brIo, iPaletteStart))
    {   /* The palette would start outside the file. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: palette offset is outside the file");
        return(FALSE);
    }

    /* The caller's table is always the full size, whatever iCount is,    */
    /* and cleared whole first, so the entries past iCount are zero: an   */
    /* index past iCount is refused by its users, never read from here.   */
    memset(arrPaletteOut, 0, (size_t)BMP_DECODE_PALETTE_BYTES);

    for (i = 0; i < iCount; i++)
    {   /* Stored B, G, R -- reversed into R, G, B on the way in, so   */
        /* the rest of this codec never thinks about BMP's order.      */
        if (!BYTER_TryReadU8(brIo, &iBlue) ||
            !BYTER_TryReadU8(brIo, &iGreen) ||
            !BYTER_TryReadU8(brIo, &iRed))
        {   /* Ran out of file inside the palette. */
            Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: truncated palette at entry %d", i);
            return(FALSE);
        }

        if (iEntrySize == 4)
        {   /* Discard the padding byte, which is not an alpha value. */
            BYTER_TrySkip(brIo, 1);
        }

        /* R, G, B, then an opaque alpha the palettised paths never read. */
        arrPaletteOut[(i * 4)]     = (uint8_t)iRed;
        arrPaletteOut[(i * 4) + 1] = (uint8_t)iGreen;
        arrPaletteOut[(i * 4) + 2] = (uint8_t)iBlue;
        arrPaletteOut[(i * 4) + 3] = 255;
    }

    /* The count, now that every entry has been read. */
    (*piCountOut) = iCount;

    /* A palette of iCount entries, in R, G, B, A order. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Bmp_TryDecodePalettised:                                                   */
/*                                                                            */
/* Decodes the 1, 4 and 8 bit depths, expanding each index through            */
/* the color table.                                                           */
/*                                                                            */
/* Rows are written top-to-bottom into the buffer regardless of the           */
/* file's row order; the caller flips afterwards if the file was              */
/* bottom-up.  Doing it in one pass at the end is simpler than                */
/* writing rows backwards here and getting the padding wrong.                 */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo        : Reader positioned at the pixel data.                     */
/*     imgIo       : Destination buffer, written in place.                    */
/*     mbufPalette : Color table, R, G, B, A per entry; its count is the      */
/*                   number of valid ENTRIES, not bytes, and every index is   */
/*                   checked against it.                                      */
/*     iBpp        : 1, 4 or 8.                                               */
/*     iChannels   : 3 or 4, matching the destination.                        */
/*     sReason     : Receives "" or the problem found.                        */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when every row was decoded; FALSE a refusal, the picture's  */
/*           samples then undefined.                                          */
/*----------------------------------------------------------------------------*/

static int Bmp_TryDecodePalettised(BYTER_strctReader *brIo, IMG_strctBuffer *imgIo,
                                   IMG_strctBytes mbufPalette,
                                   int iBpp, int iChannels, char sReason[])
{
    uint8_t *pPalette;
    int iPaletteSize;
    int iRowBytes;
    int iPad;
    int iDest;
    int iIndex;
    int iByte;
    int iBitOffset;
    int iX;
    int iY;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pPalette = mbufPalette.IMGBY_pData;
    iPaletteSize = mbufPalette.IMGBY_iCount;

    /* Stays "" unless a refusal below replaces it. */
    Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (iBpp == 1)
    {   /* One bit per pixel, eight pixels per byte. */
        iRowBytes = (imgIo->IMG_iWidth + 7) >> 3;
    }
    else if (iBpp == 4)
    {   /* Two pixels per byte, high nibble first. */
        iRowBytes = (imgIo->IMG_iWidth + 1) >> 1;
    }
    else if (iBpp == 8)
    {   /* One byte per pixel. */
        iRowBytes = imgIo->IMG_iWidth;
    }
    else
    {   /* Any other depth under 16, 2 bits included: stb's "bad bpp".   */
        /* The picture stays its owner's, to drop or reuse.              */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: %d bits per pixel is not supported", iBpp);
        return(FALSE);
    }

    /* Every row is padded up to a four-byte boundary.  The negation   */
    /* trick is stb's and reads oddly: (-n) & 3 is the number of       */
    /* bytes needed to round n up to a multiple of four, taken         */
    /* unsigned here, as negating a signed int could overflow.  The    */
    /* destination runs straight through the buffer from its start.    */
    iPad  = (int)((UINT32_C(0) - (uint32_t)iRowBytes) & UINT32_C(3));
    iDest = 0;

    for (iY = 0; iY < imgIo->IMG_iHeight; iY++)
    {   /* One stored row per iteration.  The packed byte and its   */
        /* bit position start clean, as a row never continues the   */
        /* last row's byte: the padding sits between them.          */
        iByte      = 0;
        iBitOffset = 0;

        for (iX = 0; iX < imgIo->IMG_iWidth; iX++)
        {   /* Pull the next index out of the packed row. */
            if (iBpp == 8)
            {   /* A whole byte per pixel; no unpacking needed. */
                if (!BYTER_TryReadU8(brIo, &iIndex))
                {   /* Pixel data ran out mid-row. */
                    Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: pixel data ran out at row %d", iY);
                    return(FALSE);
                }
            }
            else if (iBpp == 4)
            {   /* Two pixels per byte, most significant nibble first. */
                if ((iX & 1) == 0)
                {   /* Even column: fetch a fresh byte and take its high nibble. */
                    if (!BYTER_TryReadU8(brIo, &iByte))
                    {   /* Pixel data ran out mid-row. */
                        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: pixel data ran out at row %d", iY);
                        return(FALSE);
                    }

                    iIndex = (iByte >> 4) & 0x0F;
                }
                else
                {   /* Odd column: the low nibble of the byte already read. */
                    iIndex = iByte & 0x0F;
                }
            }
            else
            {   /* One bit per pixel, most significant bit first. */
                if ((iX & 7) == 0)
                {   /* Start of a new byte's worth of pixels. */
                    if (!BYTER_TryReadU8(brIo, &iByte))
                    {   /* Pixel data ran out mid-row. */
                        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: pixel data ran out at row %d", iY);
                        return(FALSE);
                    }

                    iBitOffset = 7;
                }

                /* The current bit, then on to the next one down. */
                iIndex     = (iByte >> iBitOffset) & 0x01;
                iBitOffset = iBitOffset - 1;
            }

            if (iIndex >= iPaletteSize)
            {   /* An index past the end of the table.  Refusing beats   */
                /* reading whatever happens to be in the array.          */
                Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: palette index %d is beyond the %d entry table", iIndex, iPaletteSize);
                return(FALSE);
            }

            /* The table is R, G, B already, so the pixel copies across. */
            imgIo->IMG_pSamples8[iDest]     = pPalette[(iIndex * 4)];
            imgIo->IMG_pSamples8[iDest + 1] = pPalette[(iIndex * 4) + 1];
            imgIo->IMG_pSamples8[iDest + 2] = pPalette[(iIndex * 4) + 2];
            iDest = iDest + 3;

            if (iChannels == 4)
            {   /* Palettised images have no alpha, so every pixel is opaque. */
                imgIo->IMG_pSamples8[iDest] = 255;
                iDest = iDest + 1;
            }
        }

        /* A failed skip is not tested: the last row's padding may be   */
        /* missing from a file that still holds every pixel, and the    */
        /* next row's read catches anything that matters.               */
        BYTER_TrySkip(brIo, iPad);
    }

    /* Every row expanded through the palette. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Bmp_TryDecodeRle:                                                          */
/*                                                                            */
/* Decodes BI_RLE8 and BI_RLE4 run-length compressed palettised data.         */
/*                                                                            */
/* WRITTEN FROM MICROSOFT'S SPECIFICATION ("Bitmap Compression" in            */
/* the Windows GDI documentation), NOT TRANSCODED, because stb's              */
/* header declares its scope as "BMP non-1bpp, non-RLE" and refuses           */
/* these two compressions outright.  Where a capability is needed and         */
/* no usable source exists, this library writes its own from the              */
/* specification rather than narrowing what it supports.                      */
/*                                                                            */
/* THE STREAM IS OPERATIONS, NOT ROWS.  Everywhere else in BMP the            */
/* pixel data is rows of packed samples with a known length; here it          */
/* is a sequence of byte pairs, each an instruction:                          */
/*                                                                            */
/*   n>0, v      ENCODED MODE.  Emit n pixels.  For RLE8 all of them          */
/*               are index v; for RLE4 they alternate between v's             */
/*               high and low nibble, starting high.                          */
/*   0, 0        END OF LINE.  Move to the start of the next row.             */
/*   0, 1        END OF BITMAP.  Stop.                                        */
/*   0, 2, dx,dy DELTA.  Move right dx and up dy, LEAVING THE                 */
/*               SKIPPED PIXELS ALONE.                                        */
/*   0, n>=3     ABSOLUTE MODE.  n literal pixels follow, packed as           */
/*               for the depth, then padded so the run occupies an            */
/*               even number of bytes.                                        */
/*                                                                            */
/* THE DELTA IS THE OPERATION THAT MAKES THIS MORE THAN A RUN CODEC,          */
/* and it is the one worth being careful about. It skips forward              */
/* without writing anything, so the pixels it passes over keep                */
/* whatever the image already held -- and the specification does not          */
/* say what that should be.                                                   */
/*                                                                            */
/* SKIPPED PIXELS ARE MEANT TO BE BLACK, not palette entry 0.  GDI+ leaves    */
/* them opaque black whatever entry 0 holds (as found; not re-run             */
/* here).  Since the format is silent, the platform's behaviour is            */
/* the tie-breaker.  This decoder clears the whole picture before the stream  */
/* runs, so they are zero, so black, whichever form called it.                */
/*                                                                            */
/* Microsoft's "up" is the next STORED row, since a compressed file           */
/* is always bottom-up, so dy adds to iY here. The rows go into the           */
/* buffer in stored order and the caller flips afterwards, exactly as         */
/* the uncompressed palettised path does, so nothing in this function         */
/* has to know the file is bottom-up.                                         */
/*                                                                            */
/* TRUNCATION POLICY: running out of data in the MIDDLE of a delta or         */
/* an absolute run is a malformed file and is refused. Fewer than two         */
/* bytes left where an operation should start is accepted as an               */
/* implicit end of bitmap, a lone stray byte included. How common a           */
/* missing final (0,1) is in real files is not established here;              */
/* pixels not supplied by the stream stay black, as the delta's do.           */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo        : Reader positioned at the pixel data.                     */
/*     imgIo       : Destination buffer, written in place.                    */
/*     mbufPalette : Color table, R, G, B, A per entry; its count is the      */
/*                   number of valid ENTRIES, not bytes.                      */
/*     iBpp        : 8 for BI_RLE8, 4 for BI_RLE4.                            */
/*     iChannels   : 3 or 4, matching the destination.                        */
/*     sReason     : Receives "" or the problem found.                        */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the stream decoded cleanly; FALSE a refusal, the       */
/*           picture's samples then undefined.                                */
/*----------------------------------------------------------------------------*/

static int Bmp_TryDecodeRle(BYTER_strctReader *brIo, IMG_strctBuffer *imgIo,
                            IMG_strctBytes mbufPalette,
                            int iBpp, int iChannels, char sReason[])
{
    uint8_t *pPalette;
    int iPaletteSize;
    int bDone;
    int iCount;
    int iValue;
    int iDeltaX;
    int iDeltaY;
    int iRunBytes;
    int iPackedByte;
    int iIndex;
    int iX;
    int iY;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pPalette = mbufPalette.IMGBY_pData;
    iPaletteSize = mbufPalette.IMGBY_iCount;

    /* The reason cleared; the packed byte given a value for the         */
    /* compiler -- an absolute run reads it on its first pixel, before   */
    /* any use.                                                          */
    Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "");
    iPackedByte = 0;

    /* The picture cleared first, by its geometry's count (width x        */
    /* height x channels, 8-bit), never the array's length: pixels the    */
    /* stream never covers -- because of a delta, a short row, or an      */
    /* early end of bitmap -- are then zero, black, in a caller's         */
    /* picture given to BMP_TryDecodeInto exactly as in BMP_TryDecode's   */
    /* new one, so both forms decode the same file to the same picture.   */
    memset(imgIo->IMG_pSamples8, 0,
           (size_t)imgIo->IMG_iWidth * (size_t)imgIo->IMG_iHeight * (size_t)iChannels);

    /* The stream starts at the first stored row's first column. */
    iX    = 0;
    iY    = 0;
    bDone = FALSE;

    while (!bDone)
    {   /* One operation per iteration. */
        if (BYTER_Remaining(brIo) < 2)
        {   /* No whole operation left: treat a missing end-of-bitmap   */
            /* marker as an implicit one.                               */
            bDone = TRUE;
            continue;
        }

        /* Neither read can fail: the test above found two bytes. */
        BYTER_TryReadU8(brIo, &iCount);
        BYTER_TryReadU8(brIo, &iValue);

        if (iCount > 0)
        {   /* ENCODED MODE: iCount pixels from the single value byte. */
            for (i = 0; i < iCount; i++)
            {   /* RLE4 alternates nibbles; RLE8 repeats the whole byte. */
                if (iBpp == 4)
                {   /* Even positions in the run take the high nibble. */
                    if ((i & 1) == 0)
                    {   /* High nibble first, per the specification. */
                        iIndex = (iValue >> 4) & 0x0F;
                    }
                    else
                    {   /* Then the low nibble. */
                        iIndex = iValue & 0x0F;
                    }
                }
                else
                {   /* RLE8: every pixel of the run is the same index. */
                    iIndex = iValue;
                }

                if (!Bmp_TryPutRlePixel(imgIo, IMG_Bytes(pPalette, iPaletteSize), iChannels,
                                        iX, iY, iIndex, sReason))
                {   /* Out of bounds or a bad index; the writer says which. */
                    return(FALSE);
                }

                /* Past the right edge is still counted; the writer drops it.    */
                /* Every position step is an unsigned sum taken back to int by   */
                /* Bmp_Signed32, as signed overflow is undefined in C.           */
                iX = Bmp_Signed32((uint32_t)iX + UINT32_C(1));
            }
        }
        else if (iValue == 0)
        {   /* END OF LINE: back to column zero on the next stored row. */
            iX = 0;
            iY = Bmp_Signed32((uint32_t)iY + UINT32_C(1));
        }
        else if (iValue == 1)
        {   /* END OF BITMAP: the stream is finished. */
            bDone = TRUE;
        }
        else if (iValue == 2)
        {   /* DELTA: jump forward, leaving the skipped pixels as they are. */
            if (BYTER_Remaining(brIo) < 2)
            {   /* The two offset bytes are missing: truncated mid-operation. */
                Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: RLE delta is missing its offset bytes");
                return(FALSE);
            }

            /* Two bytes are known to be there, each 0..255. */
            BYTER_TryReadU8(brIo, &iDeltaX);
            BYTER_TryReadU8(brIo, &iDeltaY);

            /* Only the position moves, so a delta past the bottom is   */
            /* not an error until a pixel is attempted there.           */
            iX = Bmp_Signed32((uint32_t)iX + (uint32_t)iDeltaX);
            iY = Bmp_Signed32((uint32_t)iY + (uint32_t)iDeltaY);
        }
        else
        {   /* ABSOLUTE MODE: iValue literal pixels follow. */
            if (iBpp == 4)
            {   /* Two pixels per byte, rounded up. */
                iRunBytes = (iValue + 1) >> 1;
            }
            else
            {   /* One byte per pixel. */
                iRunBytes = iValue;
            }

            if (BYTER_Remaining(brIo) < iRunBytes)
            {   /* The literal run is cut short: truncated mid-operation. */
                Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: RLE absolute run of %d pixels is truncated", iValue);
                return(FALSE);
            }

            for (i = 0; i < iValue; i++)
            {   /* One literal pixel per iteration, from the packed run;   */
                /* the length test above makes every read below succeed.   */
                if (iBpp == 4)
                {   /* A fresh byte on even pixels, its low nibble on odd. */
                    if ((i & 1) == 0)
                    {   /* Read the byte and take the high nibble. */
                        BYTER_TryReadU8(brIo, &iPackedByte);
                        iIndex = (iPackedByte >> 4) & 0x0F;
                    }
                    else
                    {   /* Low nibble of the byte already read. */
                        iIndex = iPackedByte & 0x0F;
                    }
                }
                else
                {   /* One index per byte. */
                    BYTER_TryReadU8(brIo, &iIndex);
                }

                if (!Bmp_TryPutRlePixel(imgIo, IMG_Bytes(pPalette, iPaletteSize), iChannels,
                                        iX, iY, iIndex, sReason))
                {   /* Out of bounds or a bad index. */
                    return(FALSE);
                }

                /* Past the right edge is still counted; the writer drops it. */
                iX = Bmp_Signed32((uint32_t)iX + UINT32_C(1));
            }

            if ((iRunBytes & 1) != 0)
            {   /* An absolute run is padded so it occupies an even    */
                /* number of bytes (Microsoft: "a 16-bit word          */
                /* boundary").  Missing this desynchronises the        */
                /* stream one operation later, which then decodes as   */
                /* plausible nonsense.  A missing pad byte at the      */
                /* very end fails the skip harmlessly.                 */
                BYTER_TrySkip(brIo, 1);
            }
        }
    }

    /* The stream ended, whether by an explicit end-of-bitmap marker   */
    /* or by running out at an operation boundary.                     */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Bmp_TryPutRlePixel:                                                        */
/*                                                                            */
/* Writes one palette-indexed pixel at a stored-row coordinate,               */
/* checking both the coordinate and the index.                                */
/*                                                                            */
/* A COORDINATE PAST THE RIGHT EDGE IS TOLERATED, NOT REFUSED, and            */
/* that is a deliberate softening: a run that overshoots the last             */
/* column loses its surplus and the image stays usable.  Microsoft's          */
/* text does not say what a reader should do; how often encoders do           */
/* this is not established here.  A coordinate past the BOTTOM is             */
/* different: it means the row count itself is wrong, so it is                */
/* refused.  The index is tested first, so a bad index in a discarded         */
/* pixel still refuses the file.                                              */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIo       : Destination buffer.                                      */
/*     mbufPalette : Color table, R, G, B, A per entry; its count is the      */
/*                   number of valid ENTRIES, which the index is checked      */
/*                   against.                                                 */
/*     iChannels   : 3 or 4.                                                  */
/*     iX          : Column, may exceed the width.                            */
/*     iY          : Stored row.                                              */
/*     iIndex      : Palette index to write.                                  */
/*     sReason     : Receives "" or the problem found.                        */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the pixel was written or harmlessly discarded; FALSE   */
/*           when the file is malformed.                                      */
/*----------------------------------------------------------------------------*/

static int Bmp_TryPutRlePixel(IMG_strctBuffer *imgIo, IMG_strctBytes mbufPalette, int iChannels, int iX, int iY,
                              int iIndex, char sReason[])
{
    uint8_t *pPalette;
    int iPaletteSize;
    int iDest;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pPalette = mbufPalette.IMGBY_pData;
    iPaletteSize = mbufPalette.IMGBY_iCount;

    /* Stays "" unless a refusal below replaces it. */
    Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (iIndex >= iPaletteSize || iIndex < 0)
    {   /* An index outside the table cannot be resolved to a color. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: RLE palette index %d is beyond the %d entry table", iIndex, iPaletteSize);
        return(FALSE);
    }

    if (iY < 0 || iY >= imgIo->IMG_iHeight)
    {   /* Past the bottom means the stream disagrees with the header. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: RLE data runs past row %d", (imgIo->IMG_iHeight - 1));
        return(FALSE);
    }

    if (iX < 0 || iX >= imgIo->IMG_iWidth)
    {   /* Past the right edge: discard silently, per the header note. */
        return(TRUE);
    }

    /* Both tests above bound the coordinate, and the buffer holds   */
    /* width x height x channels samples, so this cannot overflow.   */
    iDest = ((iY * imgIo->IMG_iWidth) + iX) * iChannels;

    /* The table is R, G, B already, so the pixel copies across. */
    imgIo->IMG_pSamples8[iDest]     = pPalette[(iIndex * 4)];
    imgIo->IMG_pSamples8[iDest + 1] = pPalette[(iIndex * 4) + 1];
    imgIo->IMG_pSamples8[iDest + 2] = pPalette[(iIndex * 4) + 2];

    if (iChannels == 4)
    {   /* Palettised images carry no alpha, so opaque. */
        imgIo->IMG_pSamples8[iDest + 3] = 255;
    }

    /* Written, or discarded as an overshoot past the right edge. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Bmp_TryDecodeDirect:                                                       */
/*                                                                            */
/* Decodes the 16, 24 and 32 bit depths, where the color is in the            */
/* pixel rather than in a table.                                              */
/*                                                                            */
/* Two fast paths are recognised, exactly as stb does: 24-bit is              */
/* always plain B, G, R, and 32-bit with the standard masks is plain          */
/* B, G, R, A.  Everything else goes through the general                      */
/* mask-and-shift path, which reads any channel of up to eight bits           */
/* -- a mask the format forbids (split, overlapping) read as stb              */
/* reads it, as the mask checks below say -- but does real work per           */
/* channel per pixel.                                                         */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo          : Reader positioned at the pixel data.                   */
/*     imgIo         : Destination buffer, written in place.                  */
/*     iBpp          : 16, 24 or 32.                                          */
/*     iChannels     : 3 or 4, matching the destination.                      */
/*     uMaskR        : Red channel mask.                                      */
/*     uMaskG        : Green channel mask.                                    */
/*     uMaskB        : Blue channel mask.                                     */
/*     uMaskA        : Alpha channel mask, 0 for none.                        */
/*     puAllAlphaOut : Receives the OR of every pixel's alpha -- the          */
/*                     file's, or 255 where the layout has none --            */
/*                     whether or not the destination stores it,              */
/*                     which the caller uses to detect the                    */
/*                     all-zero-alpha case.                                   */
/*     sReason       : Receives "" or the problem found.                      */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when every row was decoded; FALSE a refusal, the picture's  */
/*           samples then undefined.                                          */
/*----------------------------------------------------------------------------*/

static int Bmp_TryDecodeDirect(BYTER_strctReader *brIo, IMG_strctBuffer *imgIo,
                               int iBpp, int iChannels, uint32_t uMaskR,
                               uint32_t uMaskG, uint32_t uMaskB, uint32_t uMaskA,
                               uint32_t *puAllAlphaOut, char sReason[])
{
    uint32_t uPixel;
    uint32_t uAlpha;
    int iRowBytes;
    int iPad;
    int iDest;
    int iEasy;
    int iShiftR;
    int iShiftG;
    int iShiftB;
    int iShiftA;
    int iCountR;
    int iCountG;
    int iCountB;
    int iCountA;
    int iRed;
    int iGreen;
    int iBlue;
    int iValue;
    int iX;
    int iY;

    /* The OR of alphas starts empty; the reason stays "" unless refused. */
    (*puAllAlphaOut) = 0u;
    Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (iBpp == 24)
    {   /* Three bytes per pixel; rows need padding. */
        iRowBytes = 3 * imgIo->IMG_iWidth;
    }
    else if (iBpp == 16)
    {   /* Two bytes per pixel; rows need padding. */
        iRowBytes = 2 * imgIo->IMG_iWidth;
    }
    else if (iBpp == 32)
    {   /* Four bytes per pixel, so rows are always aligned already;   */
        /* stb sets its width to 0 the same way, so the pad is 0.      */
        iRowBytes = 0;
    }
    else
    {   /* Any other depth at or above 16 is not a BMP layout. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: %d bits per pixel is not supported", iBpp);
        return(FALSE);
    }

    /* Bytes to the next four-byte boundary; Bmp_TryDecodePalettised   */
    /* says how the negation gives it.                                 */
    iPad = (int)((UINT32_C(0) - (uint32_t)iRowBytes) & UINT32_C(3));

    /* The two shortcuts stb recognises, kept by the same numbers: 1   */
    /* for B, G, R and 2 for B, G, R, A straight through.              */
    iEasy = 0;

    if (iBpp == 24)
    {   /* Always plain B, G, R with no masks involved. */
        iEasy = 1;
    }
    else if (iBpp == 32)
    {   /* Only when the masks are the conventional ones. */
        if (uMaskB == 0xFFu && uMaskG == 0xFF00u &&
            uMaskR == 0x00FF0000u && uMaskA == 0xFF000000u)
        {   /* Standard 32-bit layout: B, G, R, A straight through. */
            iEasy = 2;
        }
    }

    /* Zero for the fast paths, which never read them; the general path   */
    /* replaces all eight before using them to extract channel values.    */
    iShiftR = 0;
    iShiftG = 0;
    iShiftB = 0;
    iShiftA = 0;
    iCountR = 0;
    iCountG = 0;
    iCountB = 0;
    iCountA = 0;

    if (iEasy == 0)
    {   /* General path: derive a shift and a bit count per channel   */
        /* from its mask, once, before the pixel loop.                */
        if (uMaskR == 0u || uMaskG == 0u || uMaskB == 0u)
        {   /* A zero mask means that channel cannot be extracted at all. */
            Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: channel masks are missing or zero");
            return(FALSE);
        }

        /* The shift that brings each mask's top bit to bit 7, and its   */
        /* width.  A zero alpha mask gives -8 and 0, never used, as      */
        /* the loop below tests the mask before extracting alpha.        */
        iShiftR = Bmp_HighBit(uMaskR) - 7;
        iCountR = Bmp_BitCount(uMaskR);
        iShiftG = Bmp_HighBit(uMaskG) - 7;
        iCountG = Bmp_BitCount(uMaskG);
        iShiftB = Bmp_HighBit(uMaskB) - 7;
        iCountB = Bmp_BitCount(uMaskB);
        iShiftA = Bmp_HighBit(uMaskA) - 7;
        iCountA = Bmp_BitCount(uMaskA);

        if (iCountR > 8 || iCountG > 8 || iCountB > 8 || iCountA > 8)
        {   /* More than eight bits in a channel cannot be narrowed      */
            /* by the replication table below, which only covers 0..8.   */
            Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: a channel mask covers more than 8 bits");
            return(FALSE);
        }

        /* NOT TESTED, as stb tests none of them: that a mask's bits    */
        /* are contiguous, that two masks do not overlap, or that a     */
        /* mask stays inside the pixel's width -- all of which the      */
        /* format requires.  Such a mask is read as stb reads it, its   */
        /* value scaled by its count of set bits, so a malformed file   */
        /* decodes to the same colors there as here.                    */
    }

    /* The destination runs straight through the buffer from its start. */
    iDest = 0;

    for (iY = 0; iY < imgIo->IMG_iHeight; iY++)
    {   /* One stored row per iteration. */
        for (iX = 0; iX < imgIo->IMG_iWidth; iX++)
        {   /* One pixel per iteration. */
            if (iEasy != 0)
            {   /* Fast path: the bytes are already channel values,   */
                /* just in B, G, R order.                             */
                if (!BYTER_TryReadU8(brIo, &iBlue) ||
                    !BYTER_TryReadU8(brIo, &iGreen) ||
                    !BYTER_TryReadU8(brIo, &iRed))
                {   /* Pixel data ran out mid-row. */
                    Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: pixel data ran out at row %d", iY);
                    return(FALSE);
                }

                /* Put back into this library's R, G, B order. */
                imgIo->IMG_pSamples8[iDest]     = (uint8_t)iRed;
                imgIo->IMG_pSamples8[iDest + 1] = (uint8_t)iGreen;
                imgIo->IMG_pSamples8[iDest + 2] = (uint8_t)iBlue;
                iDest = iDest + 3;

                if (iEasy == 2)
                {   /* 32-bit standard layout carries a real alpha byte. */
                    if (!BYTER_TryReadU8(brIo, &iValue))
                    {   /* Pixel data ran out before the alpha byte. */
                        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: pixel data ran out at row %d", iY);
                        return(FALSE);
                    }

                    uAlpha = (uint32_t)iValue;
                }
                else
                {   /* 24-bit has no alpha; treat the pixel as opaque. */
                    uAlpha = 255u;
                }

                /* Tracked for the all-zero fixup in BMP_TryDecodeInto. */
                (*puAllAlphaOut) = (*puAllAlphaOut) | uAlpha;

                if (iChannels == 4)
                {   /* Destination has an alpha channel to fill. */
                    imgIo->IMG_pSamples8[iDest] = (uint8_t)uAlpha;
                    iDest = iDest + 1;
                }
            }
            else
            {   /* General path: read the whole pixel as one value   */
                /* and pull each channel out with its own mask.      */
                if (iBpp == 16)
                {   /* Two-byte pixel. */
                    if (!BYTER_TryReadU16LE(brIo, &iValue))
                    {   /* Pixel data ran out mid-row. */
                        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: pixel data ran out at row %d", iY);
                        return(FALSE);
                    }

                    uPixel = (uint32_t)iValue;
                }
                else
                {   /* Four-byte pixel. */
                    if (!BYTER_TryReadU32LE(brIo, &uPixel))
                    {   /* Pixel data ran out mid-row. */
                        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: pixel data ran out at row %d", iY);
                        return(FALSE);
                    }
                }

                /* Each channel masked out and scaled to the full 8 bits. */
                imgIo->IMG_pSamples8[iDest] =
                    (uint8_t)Bmp_ShiftSigned(uPixel & uMaskR, iShiftR, iCountR);
                imgIo->IMG_pSamples8[iDest + 1] =
                    (uint8_t)Bmp_ShiftSigned(uPixel & uMaskG, iShiftG, iCountG);
                imgIo->IMG_pSamples8[iDest + 2] =
                    (uint8_t)Bmp_ShiftSigned(uPixel & uMaskB, iShiftB, iCountB);
                iDest = iDest + 3;

                if (uMaskA != 0u)
                {   /* An alpha mask was declared, so extract it too. */
                    uAlpha = (uint32_t)Bmp_ShiftSigned(uPixel & uMaskA, iShiftA, iCountA);
                }
                else
                {   /* No alpha mask; the pixel is opaque. */
                    uAlpha = 255u;
                }

                /* Tracked for the all-zero fixup in BMP_TryDecodeInto. */
                (*puAllAlphaOut) = (*puAllAlphaOut) | uAlpha;

                if (iChannels == 4)
                {   /* Destination has an alpha channel to fill. */
                    imgIo->IMG_pSamples8[iDest] = (uint8_t)uAlpha;
                    iDest = iDest + 1;
                }
            }
        }

        /* As in the palettised path: a failed skip is left untested,   */
        /* the next row's read catching anything that matters.          */
        BYTER_TrySkip(brIo, iPad);
    }

    /* Every row decoded, and puAllAlphaOut carries the OR of every   */
    /* alpha seen so the caller can spot the all-zero case.           */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* BMP_TryEncode:                                                             */
/*                                                                            */
/* Encodes a picture as a BMP file in a new array of its own: 24-bit BI_RGB   */
/* with a 40-byte header, 32-bit BI_BITFIELDS with a 108-byte V4 header, or   */
/* 4- or 8-bit palettised with an EXACT palette (never quantised),            */
/* run-length compressed if asked.  The allocating form, kept for every       */
/* existing caller: BMP_TryEncodeSizes gives the largest file and the index   */
/* scratch; this makes a buffer of that size and, at 4 or 8 bits, the three   */
/* scratch tables; then BMP_TryEncodeInto -- the one implementation --        */
/* writes the file, and the buffer is shrunk to it in place.  Running out of  */
/* memory keeps its existing words.                                           */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn       : Source image, 8-bit, 1 to 4 channels; a null pointer is  */
/*                   refused.                                                 */
/*     optIn       : Encoder settings; null means the defaults.               */
/*     ppDataOut   : Receives the complete BMP file; null on failure.         */
/*     piLengthOut : Receives the file's length in bytes; zero on failure.    */
/*     sReason     : Receives "" on success, or why it was refused.           */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when ppDataOut holds a complete BMP file, which the caller  */
/*           frees.  FALSE leaves it null and frees everything this call      */
/*           made.                                                            */
/*----------------------------------------------------------------------------*/

int BMP_TryEncode(const IMG_strctBuffer *imgIn,
                  const BMPOPT_strctEncodeOptions *optIn, uint8_t **ppDataOut,
                  int *piLengthOut, char sReason[])
{
    uint8_t *pBuffer;
    uint8_t *pShrunk;
    uint8_t *pPalette;
    uint8_t *pIndices;
    int *piMap;
    int iBound;
    int iIndexBytes;
    int iWritten;
    int bOverflow;

    /* Fail closed: nothing made yet, and the reason cleared. */
    pBuffer = 0;
    pPalette = 0;
    pIndices = 0;
    piMap = 0;
    Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (ppDataOut == 0 || piLengthOut == 0)
    {   /* Nowhere to hand back the file or its length. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: encode output is null");
        return(FALSE);
    }

    /* No incomplete file is transferred to the caller. */
    *ppDataOut = 0;
    *piLengthOut = 0;

    /* The largest the file can be and the index scratch, from a check   */
    /* that allocates nothing and makes every refusal of the request.    */
    if (!BMP_TryEncodeSizes(imgIn, optIn, &iBound, &iIndexBytes, sReason))
    {   /* The picture or the options are refused; the check's reason stands. */
        return(FALSE);
    }

    /* The file's buffer, of the size that always holds it; this cover   */
    /* owns it until it is handed over or freed.                         */
    pBuffer = malloc((size_t)iBound);

    if (pBuffer == 0)
    {   /* No memory for the output. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: not enough memory for output");
        goto BMP_TryEncode_error_cleanup;
    }

    if (iIndexBytes > 0)
    {   /* A palettised depth: the palette and the color lookup at the   */
        /* sizes any 8-bit palette needs, and one index per pixel.       */
        pPalette = malloc((size_t)BMP_ENCODE_PALETTE_BYTES);
        pIndices = malloc((size_t)iIndexBytes);
        piMap = malloc((size_t)BMP_ENCODE_MAP_INTS * sizeof(*piMap));

        if (pPalette == 0 || pIndices == 0 || piMap == 0)
        {   /* No memory for the palette scratch. */
            Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: not enough memory for palette indices");
            goto BMP_TryEncode_error_cleanup;
        }
    }

    /* The one implementation, into those buffers.  At 24 and 32 bits    */
    /* the tables are not read, so their null pointers are never used.   */
    if (!BMP_TryEncodeInto(imgIn, optIn, IMG_Bytes(pPalette, BMP_ENCODE_PALETTE_BYTES),
                           IMG_Bytes(pIndices, iIndexBytes), IMG_Ints(piMap, BMP_ENCODE_MAP_INTS),
                           IMG_Bytes(pBuffer, iBound), 0, iBound, &iWritten, &bOverflow,
                           sReason))
    {   /* A refusal (never an overflow at the bound); its reason stands. */
        goto BMP_TryEncode_error_cleanup;
    }

    /* The scratch has done its work; only the file is handed over. */
    free(pPalette);
    free(pIndices);
    free(piMap);

    /* The buffer shrunk to the file; a failed shrink leaves the   */
    /* original block valid and whole, handed over as it is.       */
    pShrunk = realloc(pBuffer, (size_t)iWritten);

    if (pShrunk != 0)
    {   /* The allocator gave back the trimmed block. */
        pBuffer = pShrunk;
    }

    /* Handed over only now that the file is complete. */
    *ppDataOut = pBuffer;
    *piLengthOut = iWritten;

    /* A complete BMP file of the requested shape. */
    return(TRUE);

    /* Everything this cover made is freed; the picture stays borrowed. */
BMP_TryEncode_error_cleanup:
    free(pBuffer);
    free(pPalette);
    free(pIndices);
    free(piMap);

    /* No partial file escaped this failed encode. */
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* BMP_TryEncodeSizes:                                                        */
/*                                                                            */
/* Checks that a picture can be encoded with the given options and says how   */
/* large the caller's buffers must be: the file, and the index scratch a      */
/* palettised depth needs (one byte a pixel; 0 at 24 and 32 bits).  At 24     */
/* and 32 bits the file's size is EXACT -- neither shape compresses.  At 4    */
/* and 8 bits it is an UPPER BOUND, since the palette's size is known only    */
/* once its colors are counted and an RLE stream's only once it is written:   */
/* the palette at the depth's whole table, and the RLE stream at two bytes a  */
/* pixel and an end-of-line a row, plus the end-of-bitmap -- the most any     */
/* run, literal group or single-pixel run this encoder writes can cost.       */
/* Every refusal of the request is made here, in the encoder's words; it      */
/* allocates nothing.  The palette and lookup tables have fixed sizes,        */
/* BMP_ENCODE_PALETTE_BYTES and BMP_ENCODE_MAP_INTS.                          */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn         : The picture, 8-bit, 1 to 4 channels; a null pointer is */
/*                     refused.                                               */
/*     optIn         : Encoder settings; null means the defaults.             */
/*     piOutputBytes : Receives the file's size (exact at 24 / 32 bits, a     */
/*                     bound at 4 / 8); 0 on failure.  A null pointer is      */
/*                     refused.                                               */
/*     piIndexBytes  : Receives the index scratch's size; 0 at 24 / 32 bits   */
/*                     and on failure.  A null pointer is refused.            */
/*     sReason       : Receives "" on success, or why it was refused.         */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the picture can be encoded and both sizes stand.       */
/*----------------------------------------------------------------------------*/

int BMP_TryEncodeSizes(const IMG_strctBuffer *imgIn,
                       const BMPOPT_strctEncodeOptions *optIn,
                       int *piOutputBytes, int *piIndexBytes,
                       char sReason[])
{
    const BMPOPT_strctEncodeOptions *optUse;
    BMPOPT_strctEncodeOptions optDefault;
    int64_t lFileSize;
    int64_t lData;
    int iRowBytes;
    int iPad;
    int iHeaderSize;
    int iMaxColors;

    /* Fail closed: the reason is cleared before any test. */
    Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (piOutputBytes == 0 || piIndexBytes == 0)
    {   /* The sizes have nowhere to go. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: size output is null");
        return(FALSE);
    }

    /* No size is reported by any refusal below. */
    *piOutputBytes = 0;
    *piIndexBytes = 0;

    if (!IMG_TryValidate(imgIn, sReason))
    {   /* Source is malformed; the validator's reason is the right one. */
        return(FALSE);
    }

    if (imgIn->IMG_iBitsPerSample != IMG_BITS_8)
    {   /* BMP has no 16-bit-per-channel form, and narrowing is lossy,   */
        /* so the caller must decide -- same rule as the QOI encoder.    */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: the format stores only 8-bit samples; convert the 16-bit source first");
        return(FALSE);
    }

    if (optIn == 0)
    {   /* No options supplied, which is legal and means the defaults. */
        optDefault = BMP_DefaultEncodeOptions();
        optUse = &optDefault;
    }
    else
    {   /* Caller supplied settings. */
        optUse = optIn;
    }

    if (optUse->BMPOPT_iBitsPerPixel != 4 && optUse->BMPOPT_iBitsPerPixel != 8 &&
        optUse->BMPOPT_iBitsPerPixel != 24 && optUse->BMPOPT_iBitsPerPixel != 32)
    {   /* Only the four depths this encoder writes. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: encode bit depth %d is not 4, 8, 24 or 32", optUse->BMPOPT_iBitsPerPixel);
        return(FALSE);
    }

    if (optUse->BMPOPT_iBitsPerPixel == 4 || optUse->BMPOPT_iBitsPerPixel == 8)
    {   /* A palettised file: its two refusals, then its bound. */
        if (imgIn->IMG_iChannels == IMG_CHANNELS_GRAY_ALPHA ||
            imgIn->IMG_iChannels == IMG_CHANNELS_RGBA)
        {   /* A palettised BMP has no alpha channel at all, so encoding   */
            /* one would silently discard it. Refuse, as the 24-bit path   */
            /* does for the same reason.                                   */
            Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: a palettised file cannot carry the source's alpha channel; convert to RGB first, or use 32 bits");
            return(FALSE);
        }

        if (optUse->BMPOPT_bRleCompress && optUse->BMPOPT_bTopDown)
        {   /* Microsoft's rule, enforced on the way out as well as in:   */
            /* a top-down DIB cannot be compressed.                       */
            Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: a top-down DIB cannot be RLE compressed");
            return(FALSE);
        }

        if (optUse->BMPOPT_iBitsPerPixel == 4)
        {   /* A four-bit index can name sixteen colors. */
            iMaxColors = 16;
        }
        else
        {   /* An eight-bit index can name two hundred and fifty-six. */
            iMaxColors = 256;
        }

        if (optUse->BMPOPT_bRleCompress)
        {   /* An RLE stream's most: two bytes a pixel (a run of three or   */
            /* more costs two for all of them; a literal group of n costs   */
            /* 2 + n, padded, no more than 2n for n of three or more; and   */
            /* a single-pixel run costs two), an end-of-line a row, and     */
            /* the end-of-bitmap.                                           */
            lData = ((int64_t)imgIn->IMG_iHeight *
                     ((2 * (int64_t)imgIn->IMG_iWidth) + 2)) + 2;
        }
        else
        {   /* Uncompressed: packed indices, each row padded to four. */
            if (optUse->BMPOPT_iBitsPerPixel == 4)
            {   /* Two indices per byte, rounded up. */
                iRowBytes = (imgIn->IMG_iWidth + 1) >> 1;
            }
            else
            {   /* One index per byte. */
                iRowBytes = imgIn->IMG_iWidth;
            }

            /* Bytes to the next four-byte boundary. */
            iPad = (int)((UINT32_C(0) - (uint32_t)iRowBytes) & UINT32_C(3));
            lData = (int64_t)(iRowBytes + iPad) * imgIn->IMG_iHeight;
        }

        /* The headers, the depth's whole palette, and the pixel data.     */
        /* The validator bounds the picture's sample count, so its pixel   */
        /* count -- the index scratch -- fits an int.                      */
        lFileSize = (int64_t)BMP_FILE_HEADER_SIZE + BMP_HDR_INFO +
                    ((int64_t)iMaxColors * 4) + lData;
        *piIndexBytes = imgIn->IMG_iWidth * imgIn->IMG_iHeight;
    }
    else
    {   /* A direct-color file: its two refusals, then its exact size. */
        if (optUse->BMPOPT_bRleCompress)
        {   /* RLE exists only for the palettised depths; the format has      */
            /* no RLE compression at 24 or 32 bits. Refusing beats silently   */
            /* ignoring the request, which would hand back a file the         */
            /* caller believes is compressed.                                 */
            Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: RLE compression requires a bit depth of 4 or 8, not %d", optUse->BMPOPT_iBitsPerPixel);
            return(FALSE);
        }

        if ((imgIn->IMG_iChannels == IMG_CHANNELS_RGBA ||
             imgIn->IMG_iChannels == IMG_CHANNELS_GRAY_ALPHA) &&
            optUse->BMPOPT_iBitsPerPixel == 24)
        {   /* REFUSE rather than silently drop the alpha channel, for       */
            /* either shape that carries one.  This is the same line the     */
            /* QOI encoder draws: a lossless widening is done for the        */
            /* caller, a LOSSY narrowing is theirs to ask for.  Converting   */
            /* to RGB first, or asking for 32 bits, both make the intent     */
            /* explicit.                                                     */
            Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: a 24-bit file cannot carry the source's alpha channel; set BMPOPT_iBitsPerPixel to 32, or convert to RGB first");
            return(FALSE);
        }

        if (optUse->BMPOPT_iBitsPerPixel == 24)
        {   /* Three bytes per pixel, rows padded to four. */
            iRowBytes   = imgIn->IMG_iWidth * 3;
            iHeaderSize = BMP_HDR_INFO;
        }
        else
        {   /* Four bytes per pixel; rows are inherently aligned. */
            iRowBytes   = imgIn->IMG_iWidth * 4;
            iHeaderSize = BMP_HDR_V4;
        }

        /* The file's exact size, stated in its own header.  A widened    */
        /* total keeps row padding and headers representable before the   */
        /* test below narrows it.                                         */
        iPad      = (int)((UINT32_C(0) - (uint32_t)iRowBytes) & UINT32_C(3));
        lFileSize = (int64_t)BMP_FILE_HEADER_SIZE + iHeaderSize +
                    ((int64_t)(iRowBytes + iPad) * imgIn->IMG_iHeight);
    }

    if (lFileSize > (int64_t)INT_MAX)
    {   /* An int file length cannot represent this file. */
        *piIndexBytes = 0;
        Bmp_SetReason(sReason, IMG_REASON_BYTES,
                       "BMP: encoded file needs %" PRId64 " bytes, exceeding the maximum array length", lFileSize);
        return(FALSE);
    }

    /* Both sizes stand. */
    *piOutputBytes = (int)lFileSize;

    /* The picture can be encoded with these options. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* BMP_TryEncodeInto:                                                         */
/*                                                                            */
/* Writes a BMP into a buffer the caller passes in: 24-bit BI_RGB with a      */
/* 40-byte header, or 32-bit BI_BITFIELDS with a 108-byte V4 header; 4 and    */
/* 8 bits go on to Bmp_TryEncodePalettised, with the caller's palette,        */
/* index and lookup tables as its scratch.  It allocates nothing: a picture   */
/* with fewer channels than the file is widened pixel by pixel as it is       */
/* read, not through a converted copy.  A buffer of BMP_TryEncodeSizes'       */
/* size always holds the file; a smaller one may, and when it does not the    */
/* call is refused with *pbOverflow set, never cut short.                     */
/*                                                                            */
/* WHY 32-BIT NEEDS THE V4 HEADER, which is stb's finding and worth           */
/* keeping (stb_image_write.h: "straight BI_RGB with alpha mask               */
/* doesn't work in most readers"): a plain 40-byte BI_RGB header at           */
/* 32 bits per pixel has no way to say that the fourth byte is alpha.         */
/* BI_BITFIELDS with an explicit alpha mask is what stb writes                */
/* instead, in the V4 header that carries that mask.                          */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn        : Source image, 8-bit, 1 to 4 channels; a null pointer is */
/*                    refused.                                                */
/*     optIn        : Encoder settings; null means the defaults.              */
/*     mbufPalette  : Palette scratch, at least 4 bytes per color the depth   */
/*                    can name; unused at 24 / 32 bits.                       */
/*     mbufIndices  : Index scratch, BMP_TryEncodeSizes' index size or more;  */
/*                    unused at 24 / 32 bits.                                 */
/*     mbufMap      : Color lookup scratch, at least 4 ints per color the     */
/*                    depth can name; unused at 24 / 32 bits.                 */
/*     mbufOut      : The caller's file buffer; it stays the caller's.  A     */
/*                    null pointer, or a window not inside it, is refused.    */
/*     iOutOffset   : Where in it the file starts.                            */
/*     iOutCapacity : How many bytes from there it may use.                   */
/*     piWritten    : Receives the file's length; 0 until it is complete.  A  */
/*                    null pointer is refused.                                */
/*     pbOverflow   : Receives TRUE only when the file did not fit -- a       */
/*                    larger buffer would succeed.  A null pointer is         */
/*                    refused.                                                */
/*     sReason      : Receives "" on success, or why it was refused.          */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the buffer holds a complete file of *piWritten bytes   */
/*           from iOutOffset; FALSE leaves its bytes undefined.               */
/*----------------------------------------------------------------------------*/

int BMP_TryEncodeInto(const IMG_strctBuffer *imgIn,
                      const BMPOPT_strctEncodeOptions *optIn,
                      IMG_strctBytes mbufPalette,
                      IMG_strctBytes mbufIndices,
                      IMG_strctInts mbufMap, IMG_strctBytes mbufOut, int iOutOffset, int iOutCapacity,
                      int *piWritten, int *pbOverflow, char sReason[])
{
    uint8_t *pPalette;
    int iPaletteLength;
    uint8_t *pIndices;
    int iIndicesLength;
    int *pMap;
    int iMapLength;
    uint8_t *pOut;
    int iOutLength;
    const BMPOPT_strctEncodeOptions *optUse;
    BMPOPT_strctEncodeOptions optDefault;
    BYTEW_strctWriter bwOut;
    int iRowBytes;
    int iPad;
    int iHeaderSize;
    int iFileSize;
    int iIndexBytes;
    int iMaxColors;
    int iPixel;
    int iRed;
    int iGreen;
    int iBlue;
    int iAlpha;
    int iHeightField;
    int bWriterReady;
    int iX;
    int iY;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pPalette = mbufPalette.IMGBY_pData;
    iPaletteLength = mbufPalette.IMGBY_iCount;
    pIndices = mbufIndices.IMGBY_pData;
    iIndicesLength = mbufIndices.IMGBY_iCount;
    pMap = mbufMap.IMGIN_pData;
    iMapLength = mbufMap.IMGIN_iCount;
    pOut = mbufOut.IMGBY_pData;
    iOutLength = mbufOut.IMGBY_iCount;

    /* Fail closed: the reason is cleared and no writer exists yet. */
    Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "");
    bWriterReady = FALSE;

    if (piWritten == 0 || pbOverflow == 0)
    {   /* The verdict's two outputs need destinations. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: encode output is null");
        return(FALSE);
    }

    /* Nothing written until the file is complete, and no overflow yet. */
    *piWritten = 0;
    *pbOverflow = FALSE;

    /* Every refusal of the request, in the encoder's words; the file's   */
    /* size is the direct-color path's exact size, and the index size     */
    /* the palettised path's scratch.  The request is tested before the   */
    /* output window, so a call wrong in both ways is refused for the     */
    /* request.                                                           */
    if (!BMP_TryEncodeSizes(imgIn, optIn, &iFileSize, &iIndexBytes, sReason))
    {   /* The picture or the options cannot be encoded. */
        return(FALSE);
    }

    if (pOut == 0 || iOutLength < 0 || iOutOffset < 0 || iOutCapacity < 0 ||
        iOutOffset > iOutLength || iOutCapacity > iOutLength - iOutOffset)
    {   /* The output window is not inside the caller's buffer. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: the output window does not lie inside its buffer");
        return(FALSE);
    }

    if (optIn == 0)
    {   /* No options supplied, which is legal and means the defaults. */
        optDefault = BMP_DefaultEncodeOptions();
        optUse = &optDefault;
    }
    else
    {   /* Caller supplied settings. */
        optUse = optIn;
    }

    if (optUse->BMPOPT_iBitsPerPixel == 4 || optUse->BMPOPT_iBitsPerPixel == 8)
    {   /* Palettised output is a different enough shape -- color        */
        /* table, packed indices, optional run-length compression --     */
        /* that it gets its own function rather than more branches in    */
        /* this one.  Its three tables are checked here first, each at   */
        /* the size the depth needs or larger.                           */
        if (optUse->BMPOPT_iBitsPerPixel == 4)
        {   /* A four-bit index can name sixteen colors. */
            iMaxColors = 16;
        }
        else
        {   /* An eight-bit index can name two hundred and fifty-six. */
            iMaxColors = 256;
        }

        if (pPalette == 0 || iPaletteLength < iMaxColors * 4 ||
            pIndices == 0 || iIndicesLength < iIndexBytes ||
            pMap == 0 || iMapLength < iMaxColors * 4)
        {   /* A table missing or shorter than the depth needs: refused,   */
            /* naming all three.                                           */
            Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: a palettised encode needs a %d-byte palette table, a %d-byte index array and a %d-int color lookup",
                          iMaxColors * 4, iIndexBytes, iMaxColors * 4);
            return(FALSE);
        }

        /* The palettised file, into the caller's window; the request's   */
        /* bound goes with it for an overflow's reason.                   */
        return(Bmp_TryEncodePalettised(imgIn, optUse, pPalette, pIndices, pMap,
                                       IMG_Bytes(pOut + iOutOffset, iOutCapacity), iFileSize,
                                       piWritten, pbOverflow, sReason));
    }

    if (optUse->BMPOPT_iBitsPerPixel == 24)
    {   /* Three bytes per pixel, rows padded to four. */
        iRowBytes   = imgIn->IMG_iWidth * 3;
        iHeaderSize = BMP_HDR_INFO;
    }
    else
    {   /* Four bytes per pixel; rows are inherently aligned. */
        iRowBytes   = imgIn->IMG_iWidth * 4;
        iHeaderSize = BMP_HDR_V4;
    }

    /* Bytes to each row's four-byte boundary.  The file's exact size,    */
    /* which its header states, is iFileSize: BMP_TryEncodeSizes worked   */
    /* it out the same way and refused one past an int.                   */
    iPad = (int)((UINT32_C(0) - (uint32_t)iRowBytes) & UINT32_C(3));

    /* The output: a writer over the caller's window that never grows;   */
    /* a write past its capacity is refused and flagged as overflow.     */
    if (!BYTEW_OverBuffer(&bwOut, IMG_Bytes(pOut + iOutOffset, iOutCapacity)))
    {   /* The window could not be taken as a writer. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: the output window could not be written");
        return(FALSE);
    }

    /* From here a refused write may be an overflow, which the cleanup   */
    /* tells apart.                                                      */
    bWriterReady = TRUE;

    /* File header, identical for both shapes apart from the sizes:    */
    /* the signature, the file size, two reserved words, and the       */
    /* pixel data's offset, which directly follows the DIB header as   */
    /* there is no palette.                                            */
    if (!BYTEW_WriteU8(&bwOut, (int)'B')
        || !BYTEW_WriteU8(&bwOut, (int)'M')
        || !BYTEW_WriteU32LE(&bwOut, (uint32_t)iFileSize)
        || !BYTEW_WriteU16LE(&bwOut, 0)
        || !BYTEW_WriteU16LE(&bwOut, 0)
        || !BYTEW_WriteU32LE(&bwOut, (uint32_t)(BMP_FILE_HEADER_SIZE + iHeaderSize)))
    {   /* A failed append stops further output for this operation. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: output append failed");
        goto BMP_TryEncodeInto_error_cleanup;
    }

    /* A NEGATIVE height is what declares a top-down file. Conversion to   */
    /* uint32_t below gives its two's complement wire pattern by defined   */
    /* unsigned reduction, as the format expects.                          */
    if (optUse->BMPOPT_bTopDown)
    {   /* First row in the file is the top row. */
        iHeightField = -imgIn->IMG_iHeight;
    }
    else
    {   /* Conventional bottom-up. */
        iHeightField = imgIn->IMG_iHeight;
    }

    /* The fields both DIB headers share: its size, width, height,   */
    /* one plane (the only legal count), and the depth.              */
    if (!BYTEW_WriteU32LE(&bwOut, (uint32_t)iHeaderSize)
        || !BYTEW_WriteU32LE(&bwOut, (uint32_t)imgIn->IMG_iWidth)
        || !BYTEW_WriteU32LE(&bwOut, (uint32_t)iHeightField)
        || !BYTEW_WriteU16LE(&bwOut, 1)
        || !BYTEW_WriteU16LE(&bwOut, optUse->BMPOPT_iBitsPerPixel))
    {   /* A failed append stops further output for this operation. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: output append failed");
        goto BMP_TryEncodeInto_error_cleanup;
    }

    if (optUse->BMPOPT_iBitsPerPixel == 24)
    {   /* BI_RGB, then the rest of BITMAPINFOHEADER is zeroes: the     */
        /* image byte size (Microsoft allows 0 for uncompressed RGB),   */
        /* the two resolutions, colors used and important colors.       */
        if (!BYTEW_WriteU32LE(&bwOut, (uint32_t)BMP_BI_RGB)
            || !BYTEW_WriteU32LE(&bwOut, 0)
            || !BYTEW_WriteU32LE(&bwOut, 0)
            || !BYTEW_WriteU32LE(&bwOut, 0)
            || !BYTEW_WriteU32LE(&bwOut, 0)
            || !BYTEW_WriteU32LE(&bwOut, 0))
        {   /* A failed append stops further output for this operation. */
            Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: output append failed");
            goto BMP_TryEncodeInto_error_cleanup;
        }
    }
    else
    {   /* BI_BITFIELDS, the same five zero fields as above, then the   */
        /* standard red, green, blue and alpha masks stb writes, and    */
        /* the V4 color space fields, all zero.                         */
        if (!BYTEW_WriteU32LE(&bwOut, (uint32_t)BMP_BI_BITFIELDS)
            || !BYTEW_WriteU32LE(&bwOut, 0)
            || !BYTEW_WriteU32LE(&bwOut, 0)
            || !BYTEW_WriteU32LE(&bwOut, 0)
            || !BYTEW_WriteU32LE(&bwOut, 0)
            || !BYTEW_WriteU32LE(&bwOut, 0)
            || !BYTEW_WriteU32LE(&bwOut, 0x00FF0000u)
            || !BYTEW_WriteU32LE(&bwOut, 0x0000FF00u)
            || !BYTEW_WriteU32LE(&bwOut, 0x000000FFu)
            || !BYTEW_WriteU32LE(&bwOut, 0xFF000000u))
        {   /* A failed append stops further output for this operation. */
            Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: output append failed");
            goto BMP_TryEncodeInto_error_cleanup;
        }

        for (i = 0; i < BMP_V4_TAIL_WORDS; i++)
        {   /* One zero word per iteration: the color space type, the      */
            /* nine endpoint words and the three gamma words.  The         */
            /* count is a named constant because getting it wrong writes   */
            /* a header whose real length disagrees with the length it     */
            /* declares, and the symptom can be decoded garbage or a       */
            /* rejected file -- see BMP_V4_TAIL_WORDS.                     */
            if (!BYTEW_WriteU32LE(&bwOut, 0))
            {   /* A failed append stops further output for this operation. */
                Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: output append failed");
                goto BMP_TryEncodeInto_error_cleanup;
            }
        }
    }

    for (iY = 0; iY < imgIn->IMG_iHeight; iY++)
    {   /* One file row per iteration, which is bottom-up unless the   */
        /* caller asked otherwise.                                     */
        if (optUse->BMPOPT_bTopDown)
        {   /* Top-down: write rows in their natural order. */
            iPixel = iY * imgIn->IMG_iWidth;
        }
        else
        {   /* Bottom-up: the last row of the image goes out first. */
            iPixel = (imgIn->IMG_iHeight - 1 - iY) * imgIn->IMG_iWidth;
        }

        for (iX = 0; iX < imgIn->IMG_iWidth; iX++)
        {   /* One pixel per iteration, B, G, R on the wire, reversed   */
            /* from this library's order.  It is read widened -- gray   */
            /* to three equal colors, a missing alpha opaque -- which   */
            /* is the lossless conversion done for the caller with no   */
            /* converted copy of the picture.                           */
            Bmp_ReadRgba(imgIn, iPixel, &iRed, &iGreen, &iBlue, &iAlpha);

            if (!BYTEW_WriteU8(&bwOut, iBlue)
                || !BYTEW_WriteU8(&bwOut, iGreen)
                || !BYTEW_WriteU8(&bwOut, iRed))
            {   /* A refused append: out of room, or another failure. */
                Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: output append failed");
                goto BMP_TryEncodeInto_error_cleanup;
            }

            if (optUse->BMPOPT_iBitsPerPixel == 32)
            {   /* The fourth byte is a real alpha value here. */
                if (!BYTEW_WriteU8(&bwOut, iAlpha))
                {   /* A refused append: out of room, or another failure. */
                    Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: output append failed");
                    goto BMP_TryEncodeInto_error_cleanup;
                }
            }

            /* On to the next pixel within this row. */
            iPixel = iPixel + 1;
        }

        for (i = 0; i < iPad; i++)
        {   /* One padding byte per iteration, up to the four-byte   */
            /* boundary every row ends on.                           */
            if (!BYTEW_WriteU8(&bwOut, 0))
            {   /* A failed append stops further output for this operation. */
                Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: output append failed");
                goto BMP_TryEncodeInto_error_cleanup;
            }
        }
    }

    /* The file is complete in the caller's buffer: its length is the    */
    /* writer's count, the exact size the header states.  The fixed      */
    /* writer never grew or allocated, so there is nothing to release.   */
    *piWritten = BYTEW_Length(&bwOut);

    /* A complete BMP file of the requested shape. */
    return(TRUE);

    /* A refused write: when the fixed writer ran out of room, the only   */
    /* fault was the buffer's size, which the caller may retry larger.    */
BMP_TryEncodeInto_error_cleanup:
    if (bWriterReady && bwOut.BYTEW_bOverflow)
    {   /* The file would pass the caller's capacity: refused, naming the   */
        /* size that always suffices.                                       */
        *pbOverflow = TRUE;
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP encode: the output buffer of %d bytes was too small (%d always suffice)",
                      iOutCapacity, iFileSize);
    }

    /* Nothing written counts; the buffer's bytes are undefined. */
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* Bmp_ReadRgba:                                                              */
/*                                                                            */
/* Reads one pixel of an 8-bit picture as R, G, B and A, whatever its         */
/* channel count: gray is widened to three equal colors, and a picture with   */
/* no alpha channel reads as opaque.  These are the lossless conversions the  */
/* encoder makes for the caller -- the same values IMG_TryConvertChannels     */
/* gives -- done pixel by pixel so no converted copy of the picture is made.  */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn   : The picture, 8-bit, 1 to 4 channels, already validated.      */
/*     iPixel  : The pixel's index in reading order, inside the picture.      */
/*     piRed   : Receives the red sample.                                     */
/*     piGreen : Receives the green sample.                                   */
/*     piBlue  : Receives the blue sample.                                    */
/*     piAlpha : Receives the alpha sample, 255 when the picture has none.    */
/*                                                                            */
/* Returns:                                                                   */
/*     void : The four samples come back through the output arguments.        */
/*----------------------------------------------------------------------------*/

static void Bmp_ReadRgba(const IMG_strctBuffer *imgIn, int iPixel, int *piRed,
                         int *piGreen, int *piBlue, int *piAlpha)
{
    int iSrc;

    /* The pixel's first sample: its index times the channel count. */
    iSrc = iPixel * imgIn->IMG_iChannels;

    if (imgIn->IMG_iChannels == IMG_CHANNELS_GRAY ||
        imgIn->IMG_iChannels == IMG_CHANNELS_GRAY_ALPHA)
    {   /* Gray, with or without alpha: one value for all three colors. */
        *piRed   = (int)imgIn->IMG_pSamples8[iSrc];
        *piGreen = *piRed;
        *piBlue  = *piRed;
    }
    else
    {   /* RGB or RGBA: the three colors as stored. */
        *piRed   = (int)imgIn->IMG_pSamples8[iSrc];
        *piGreen = (int)imgIn->IMG_pSamples8[iSrc + 1];
        *piBlue  = (int)imgIn->IMG_pSamples8[iSrc + 2];
    }

    if (imgIn->IMG_iChannels == IMG_CHANNELS_GRAY_ALPHA)
    {   /* Gray with alpha: the alpha follows the gray value. */
        *piAlpha = (int)imgIn->IMG_pSamples8[iSrc + 1];
    }
    else if (imgIn->IMG_iChannels == IMG_CHANNELS_RGBA)
    {   /* RGBA: the alpha follows the three colors. */
        *piAlpha = (int)imgIn->IMG_pSamples8[iSrc + 3];
    }
    else
    {   /* No alpha channel: opaque. */
        *piAlpha = 255;
    }
}

/*----------------------------------------------------------------------------*/
/* Bmp_TryBuildPalette:                                                       */
/*                                                                            */
/* Collects the distinct colors of an image into a palette and produces the   */
/* per-pixel index array that names them, both in the caller's tables, with   */
/* the caller's lookup table as its working map.  A gray picture is read      */
/* widened to three equal colors, the lossless conversion made pixel by       */
/* pixel rather than through a converted copy.                                */
/*                                                                            */
/* Colors are numbered in the order they are first ENCOUNTERED,               */
/* scanning top-left to bottom-right. That is arbitrary but it is             */
/* deterministic, which is what matters: the same image always                */
/* produces the same palette and therefore the same file.  The numbering      */
/* depends only on the order colors are met, not on how the lookup hashes or  */
/* marks an empty slot (-1 here).                                             */
/*                                                                            */
/* Refuses rather than quantises when the image has more colors than          */
/* the depth allows -- see Bmp_TryEncodePalettised for why.                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn          : Source image, 8-bit, 1 or 3 channels.                 */
/*     iMaxColors     : 16 for a 4-bit file, 256 for an 8-bit one.            */
/*     arrPalette     : Receives 4 bytes per entry as R, G, B, A; room for    */
/*                      iMaxColors entries, checked by the caller.            */
/*     piCountOut     : Receives the number of distinct colors.               */
/*     arrIndices     : Receives one palette index per pixel; room for the    */
/*                      picture's pixels, checked by the caller.              */
/*     aiMap          : The working lookup: iMaxColors x 4 ints, the keys     */
/*                      then the values; its contents on entry do not         */
/*                      matter.                                               */
/*     sReason        : Receives "" or why the image was refused.             */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the image fits the palette; FALSE a refusal, the       */
/*           tables' contents then undefined.                                 */
/*----------------------------------------------------------------------------*/

static int Bmp_TryBuildPalette(const IMG_strctBuffer *imgIn, int iMaxColors,
                               uint8_t arrPalette[], int *piCountOut,
                               uint8_t arrIndices[], int aiMap[],
                               char sReason[])
{
    int *piSeenValues;
    int iMapSize;
    int iMapSlot;
    int iSlot;
    int bFound;
    int iReasonDepth;
    int iPixels;
    int iCount;
    int iKey;
    int iIndex;
    int iRed;
    int iGreen;
    int iBlue;
    int iAlpha;
    int i;

    /* Fail closed: no colors counted until every pixel has an index. */
    (*piCountOut) = 0;
    Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    /* The index table covers the picture's own pixels; a byte holds   */
    /* any index up to 255, the largest here.                          */
    iPixels = imgIn->IMG_iWidth * imgIn->IMG_iHeight;

    /* The supported color limits are powers of two. Twice that count keeps   */
    /* the table at most half full. The caller's one table holds the keys     */
    /* and then the values; a valid packed RGB key cannot equal the empty     */
    /* sentinel, -1.                                                          */
    iMapSize = iMaxColors * 2;

    /* The value half is the latter part of the caller's table. */
    piSeenValues = aiMap + iMapSize;

    /* Every key emptied, so the table starts with no color in it. */
    for (iSlot = 0; iSlot < iMapSize; iSlot++)
    {   /* One empty key per iteration; values are read only after insertion. */
        aiMap[iSlot] = -1;
    }

    /* No color numbered yet. */
    iCount = 0;

    for (i = 0; i < iPixels; i++)
    {   /* One pixel per iteration, in reading order, read widened:   */
        /* a gray pixel is three equal colors.                        */
        Bmp_ReadRgba(imgIn, i, &iRed, &iGreen, &iBlue, &iAlpha);

        /* Pack the three channels into one int so the lookup has     */
        /* a cheap key. Alpha plays no part: a palettised BMP has     */
        /* none, and a source carrying one was refused before this.   */
        iKey = (iRed << 16) | (iGreen << 8) | iBlue;

        /* Weighted RGB hashing includes every channel. Linear probing tests    */
        /* exact keys, while palette numbering still follows first encounter,   */
        /* never hash-bucket order. There is always an empty bucket.            */
        iMapSlot = ((((iKey >> 16) & 255) * 3) +
                    (((iKey >> 8) & 255) * 5) + ((iKey & 255) * 7)) & (iMapSize - 1);
        iIndex = 0;
        bFound = FALSE;

        /* Probe from the home bucket until this key or an empty one. */
        while (aiMap[iMapSlot] != -1)
        {   /* One occupied bucket per iteration. */
            if (aiMap[iMapSlot] == iKey)
            {   /* This color keeps its first assigned palette number. */
                iIndex = piSeenValues[iMapSlot];
                bFound = TRUE;
                break;
            }

            /* Probe the next bucket, wrapping within the power-of-two table. */
            iMapSlot = (iMapSlot + 1) & (iMapSize - 1);
        }

        if (!bFound)
        {   /* A color not seen before; give it the next slot. */
            if (iCount >= iMaxColors)
            {   /* Out of palette entries. Refuse rather than reduce.    */
                /* THE REFUSAL IS PERMANENT, and the wording says so.    */
                /* A quantiser exists, in GifCodec.c. It is not          */
                /* reached from here because BMP has no option for it,   */
                /* and a hidden undithered reduction is the worst        */
                /* available answer.  That is deliberate, not an         */
                /* omission: a caller who wants a lossy reduction        */
                /* asks GIF for one, where the palette size and the      */
                /* dither ARE options.                                   */
                if (iMaxColors == 16)
                {   /* The smaller supported palette uses four-bit indices. */
                    iReasonDepth = 4;
                }
                else
                {   /* The other supported palette uses eight-bit indices. */
                    iReasonDepth = 8;
                }

                Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: the image has more than %d distinct colors, which a palette of %d-bit indices cannot hold; this encoder takes an EXACT palette and never quantises", iMaxColors, iReasonDepth);
                return(FALSE);
            }

            /* Numbered by first appearance, remembered for later pixels. */
            iIndex = iCount;
            aiMap[iMapSlot] = iKey;
            piSeenValues[iMapSlot] = iIndex;

            /* Stored R, G, B, A; the alpha is never written to a file. */
            arrPalette[(iIndex * 4)]     = (uint8_t)iRed;
            arrPalette[(iIndex * 4) + 1] = (uint8_t)iGreen;
            arrPalette[(iIndex * 4) + 2] = (uint8_t)iBlue;
            arrPalette[(iIndex * 4) + 3] = 255;

            /* One more slot taken. */
            iCount = iCount + 1;
        }

        /* iIndex is the new slot, or the one the key lookup found. */
        arrIndices[i] = (uint8_t)iIndex;
    }

    if (iCount < 1)
    {   /* An image with no pixels cannot have been allocated, so   */
        /* this is unreachable -- stated rather than assumed.       */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: the image yielded no colors");
        return(FALSE);
    }

    /* The count handed back now that the walk has finished; the palette   */
    /* and indices are already in the caller's tables.                     */
    (*piCountOut) = iCount;

    /* Every pixel now has an index, and every index a color. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Bmp_TryEncodePalettised:                                                   */
/*                                                                            */
/* Writes a 4- or 8-bit palettised BMP, optionally run-length                 */
/* compressed.                                                                */
/*                                                                            */
/* THE PALETTE IS EXACT, NEVER QUANTISED. An image with more distinct         */
/* colors than the depth can name is REFUSED rather than reduced.             */
/* That is the same line every encoder in this library draws:                 */
/* lossless conversions are done for the caller, lossy ones are               */
/* theirs to ask for. Color quantisation is real work with real               */
/* choices in it -- palette selection, dithering -- and it belongs in         */
/* the GIF encoder, which needs it and which has options to control           */
/* it. Doing a hidden, undithered, first-256-colors reduction here would be   */
/* the worst of both worlds.  Nothing calls                                   */
/* this but BMP_TryEncodeInto, which has made the request's refusals          */
/* (an alpha channel, RLE with top-down) and checked the three tables.        */
/*                                                                            */
/* THE PIXELS ARE WRITTEN FIRST, IN PLACE, THE HEADERS IN FRONT AFTER.  An    */
/* RLE stream's length is not known until it has been produced, and the       */
/* headers state it; but where the pixels start is known as soon as the       */
/* palette is counted -- after the two headers and the color table -- so the  */
/* stream goes straight to that place in the caller's buffer and the headers  */
/* and table are written in front of it once its length is known.  No         */
/* intermediate copy of the pixel data is made.                               */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn       : Source image, 8-bit, 1 or 3 channels.                    */
/*     optIn       : Encoder settings; never null by the time this runs.      */
/*     arrPalette  : The caller's palette scratch, room for the depth's.      */
/*     arrIndices  : The caller's index scratch, a byte per pixel or more.    */
/*     aiMap       : The caller's color lookup scratch, room for the depth's. */
/*     mbufOut     : Where the file starts in the caller's buffer.            */
/*     iBound      : BMP_TryEncodeSizes' file size, which always suffices --  */
/*                   named in an overflow's reason.                           */
/*     piWritten   : Receives the file's length; left 0 on failure.           */
/*     pbOverflow  : Set TRUE only when the file did not fit.                 */
/*     sReason     : Receives "" on success, or why it was refused.           */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the buffer holds a complete BMP file; FALSE a refusal, */
/*           the buffer's bytes then undefined.                               */
/*----------------------------------------------------------------------------*/

static int Bmp_TryEncodePalettised(const IMG_strctBuffer *imgIn,
                                   const BMPOPT_strctEncodeOptions *optIn,
                                   uint8_t arrPalette[], uint8_t arrIndices[],
                                   int aiMap[], IMG_strctBytes mbufOut, int iBound,
                                   int *piWritten, int *pbOverflow,
                                   char sReason[])
{
    uint8_t *pOut;
    int iOutCapacity;
    BYTEW_strctWriter bwData;
    BYTEW_strctWriter bwOut;
    int iMaxColors;
    int iDataLength;
    int iPaletteCount;
    int iCompression;
    int iRowBytes;
    int iPad;
    int iOffset;
    int iRow;
    int iHeightField;
    int bDataReady;
    int bOutReady;
    int iY;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pOut = mbufOut.IMGBY_pData;
    iOutCapacity = mbufOut.IMGBY_iCount;

    /* Fail closed: no writer exists yet. */
    bDataReady = FALSE;
    bOutReady = FALSE;
    Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (optIn->BMPOPT_iBitsPerPixel == 4)
    {   /* A four-bit index can name sixteen colors. */
        iMaxColors = 16;
    }
    else
    {   /* An eight-bit index can name two hundred and fifty-six. */
        iMaxColors = 256;
    }

    if (!Bmp_TryBuildPalette(imgIn, iMaxColors, arrPalette, &iPaletteCount,
                             arrIndices, aiMap, sReason))
    {   /* Too many distinct colors for the depth. */
        return(FALSE);
    }

    /* Where the pixels start: after the file header, the info header   */
    /* and the color table, four bytes an entry.                        */
    iOffset = BMP_FILE_HEADER_SIZE + BMP_HDR_INFO + (iPaletteCount * 4);

    if (iOffset > iOutCapacity)
    {   /* Not even the headers and table fit the caller's buffer. */
        *pbOverflow = TRUE;
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP encode: the output buffer of %d bytes was too small (%d always suffice)",
                      iOutCapacity, iBound);
        return(FALSE);
    }

    /* The pixel data, straight to its place in the caller's buffer,     */
    /* through a writer that never grows; a write past what is left is   */
    /* refused and flagged as overflow.                                  */
    if (!BYTEW_OverBuffer(&bwData, IMG_Bytes(pOut + iOffset, iOutCapacity - iOffset)))
    {   /* The window could not be taken as a writer. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: the output window could not be written");
        return(FALSE);
    }

    /* From here a refused write may be an overflow, which the cleanup   */
    /* tells apart.                                                      */
    bDataReady = TRUE;

    /* The packed form's row length and padding; RLE needs neither, so   */
    /* they stay zero for it.                                            */
    iRowBytes = 0;
    iPad      = 0;

    if (!optIn->BMPOPT_bRleCompress)
    {   /* Uncompressed: packed indices, each row padded to four bytes. */
        if (optIn->BMPOPT_iBitsPerPixel == 4)
        {   /* Two indices per byte, rounded up. */
            iRowBytes = (imgIn->IMG_iWidth + 1) >> 1;
        }
        else
        {   /* One index per byte. */
            iRowBytes = imgIn->IMG_iWidth;
        }

        /* Bytes to the next four-byte boundary. */
        iPad = (int)((UINT32_C(0) - (uint32_t)iRowBytes) & UINT32_C(3));
    }

    for (iY = 0; iY < imgIn->IMG_iHeight; iY++)
    {   /* One file row per iteration: bottom-up unless asked otherwise. */
        if (optIn->BMPOPT_bTopDown)
        {   /* Top-down: natural order. */
            iRow = iY;
        }
        else
        {   /* Bottom-up: the image's last row is stored first. */
            iRow = imgIn->IMG_iHeight - 1 - iY;
        }

        if (optIn->BMPOPT_bRleCompress)
        {   /* One RLE operation stream per row, terminated by an   */
            /* end-of-line marker.                                  */
            if (optIn->BMPOPT_iBitsPerPixel == 4)
            {   /* Nibble-packed runs. */
                if (!Bmp_WriteRle4Row(&bwData, arrIndices, iRow * imgIn->IMG_iWidth,
                                      imgIn->IMG_iWidth))
                {   /* The row helper stopped at its first refused append. */
                    Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: pixel-data append failed");
                    goto Bmp_TryEncodePalettised_error_cleanup;
                }
            }
            else
            {   /* Byte runs. */
                if (!Bmp_WriteRle8Row(&bwData, arrIndices, iRow * imgIn->IMG_iWidth,
                                      imgIn->IMG_iWidth))
                {   /* The row helper stopped at its first refused append. */
                    Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: pixel-data append failed");
                    goto Bmp_TryEncodePalettised_error_cleanup;
                }
            }

            /* The end-of-line escape: a zero count, then value 0. */
            if (!BYTEW_WriteU8(&bwData, 0)
                || !BYTEW_WriteU8(&bwData, 0))
            {   /* A failed append stops further output for this operation. */
                Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: output append failed");
                goto Bmp_TryEncodePalettised_error_cleanup;
            }
        }
        else
        {   /* Uncompressed: pack the row's indices and pad it. */
            if (!Bmp_WritePackedRow(&bwData, arrIndices, iRow * imgIn->IMG_iWidth,
                                    imgIn->IMG_iWidth, optIn->BMPOPT_iBitsPerPixel))
            {   /* The row helper stopped at its first refused append. */
                Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: pixel-data append failed");
                goto Bmp_TryEncodePalettised_error_cleanup;
            }

            for (i = 0; i < iPad; i++)
            {   /* One padding byte per iteration, up to the row's   */
                /* four-byte boundary.                               */
                if (!BYTEW_WriteU8(&bwData, 0))
                {   /* A failed append stops further output for this operation. */
                    Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: output append failed");
                    goto Bmp_TryEncodePalettised_error_cleanup;
                }
            }
        }
    }

    if (optIn->BMPOPT_bRleCompress)
    {   /* The stream ends with an explicit end-of-bitmap marker.    */
        /* An end-of-line was already written after the final row;   */
        /* that moves this codec's decoder to a row it then never    */
        /* writes, so it is harmless there.                          */
        if (!BYTEW_WriteU8(&bwData, 0)
            || !BYTEW_WriteU8(&bwData, 1))
        {   /* A failed append stops further output for this operation. */
            Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: output append failed");
            goto Bmp_TryEncodePalettised_error_cleanup;
        }

        /* The identifier the header will state, by the depth. */
        if (optIn->BMPOPT_iBitsPerPixel == 4)
        {   /* Four bits per pixel: the 4-bit run-length form. */
            iCompression = BMP_BI_RLE4;
        }
        else
        {   /* Eight bits per pixel: the 8-bit run-length form. */
            iCompression = BMP_BI_RLE8;
        }
    }
    else
    {   /* Uncompressed. */
        iCompression = BMP_BI_RGB;
    }

    /* The pixel data's size is now known, so the header's figures   */
    /* can be: the pixels follow the two headers and the table.      */
    iDataLength = BYTEW_Length(&bwData);

    /* The headers and table, in front of the pixels: a writer over     */
    /* exactly the iOffset bytes reserved for them, so it can neither   */
    /* grow nor reach the pixels.                                       */
    if (!BYTEW_OverBuffer(&bwOut, IMG_Bytes(pOut, iOffset)))
    {   /* The window could not be taken as a writer. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: the output window could not be written");
        goto Bmp_TryEncodePalettised_error_cleanup;
    }

    /* A refused write through it is told apart by the cleanup too. */
    bOutReady = TRUE;

    /* File header: signature, file size, two reserved words, pixel offset. */
    if (!BYTEW_WriteU8(&bwOut, (int)'B')
        || !BYTEW_WriteU8(&bwOut, (int)'M')
        || !BYTEW_WriteU32LE(&bwOut, (uint32_t)(iOffset + iDataLength))
        || !BYTEW_WriteU16LE(&bwOut, 0)
        || !BYTEW_WriteU16LE(&bwOut, 0)
        || !BYTEW_WriteU32LE(&bwOut, (uint32_t)iOffset))
    {   /* A failed append stops further output for this operation. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: output append failed");
        goto Bmp_TryEncodePalettised_error_cleanup;
    }

    if (optIn->BMPOPT_bTopDown)
    {   /* A negative height declares top-down storage. */
        iHeightField = -imgIn->IMG_iHeight;
    }
    else
    {   /* Conventional bottom-up. */
        iHeightField = imgIn->IMG_iHeight;
    }

    /* BITMAPINFOHEADER: its size, width, height, one plane, depth,   */
    /* compression, the image size, the two resolutions (zero), the   */
    /* colors used, and important colors (zero, meaning all).  The    */
    /* image size goes in for every case rather than the 0 that       */
    /* Microsoft allows for uncompressed RGB, since an RLE file's     */
    /* cannot be derived from its dimensions.                         */
    if (!BYTEW_WriteU32LE(&bwOut, (uint32_t)BMP_HDR_INFO)
        || !BYTEW_WriteU32LE(&bwOut, (uint32_t)imgIn->IMG_iWidth)
        || !BYTEW_WriteU32LE(&bwOut, (uint32_t)iHeightField)
        || !BYTEW_WriteU16LE(&bwOut, 1)
        || !BYTEW_WriteU16LE(&bwOut, optIn->BMPOPT_iBitsPerPixel)
        || !BYTEW_WriteU32LE(&bwOut, (uint32_t)iCompression)
        || !BYTEW_WriteU32LE(&bwOut, (uint32_t)iDataLength)
        || !BYTEW_WriteU32LE(&bwOut, 0)
        || !BYTEW_WriteU32LE(&bwOut, 0)
        || !BYTEW_WriteU32LE(&bwOut, (uint32_t)iPaletteCount)
        || !BYTEW_WriteU32LE(&bwOut, 0))
    {   /* A failed append stops further output for this operation. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: output append failed");
        goto Bmp_TryEncodePalettised_error_cleanup;
    }

    for (i = 0; i < iPaletteCount; i++)
    {   /* One color table entry per iteration, in the format's own   */
        /* B, G, R, unused order.                                     */
        if (!BYTEW_WriteU8(&bwOut, (int)arrPalette[(i * 4) + 2])
            || !BYTEW_WriteU8(&bwOut, (int)arrPalette[(i * 4) + 1])
            || !BYTEW_WriteU8(&bwOut, (int)arrPalette[(i * 4)])
            || !BYTEW_WriteU8(&bwOut, 0))
        {   /* A failed append stops further output for this operation. */
            Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "BMP: output append failed");
            goto Bmp_TryEncodePalettised_error_cleanup;
        }
    }

    /* The file is complete in the caller's buffer: the headers and    */
    /* table, then the pixels already in place behind them.  Neither   */
    /* fixed writer allocated, so there is nothing to release.         */
    *piWritten = iOffset + iDataLength;

    /* A complete palettised BMP, compressed or not as asked. */
    return(TRUE);

    /* A refused write: when a fixed writer ran out of room, the only    */
    /* fault was the buffer's size, which the caller may retry larger.   */
Bmp_TryEncodePalettised_error_cleanup:
    if ((bDataReady && bwData.BYTEW_bOverflow) ||
        (bOutReady && bwOut.BYTEW_bOverflow))
    {   /* The file would pass the caller's capacity. */
        *pbOverflow = TRUE;
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP encode: the output buffer of %d bytes was too small (%d always suffice)",
                      iOutCapacity, iBound);
    }

    /* Nothing written counts; the buffer's bytes are undefined. */
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* Bmp_WritePackedRow:                                                        */
/*                                                                            */
/* Writes one uncompressed row of palette indices, packed for the             */
/* depth. The caller adds the row padding.                                    */
/*                                                                            */
/* Arguments:                                                                 */
/*     bwIo         : Writer to append to.                                    */
/*     arrIndices   : Per-pixel palette indices for the whole image.          */
/*     iRowStart    : Index of this row's first pixel.                        */
/*     iWidth       : Pixels in the row.                                      */
/*     iBpp         : 4 or 8.                                                 */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE after the requested bytes are appended; FALSE stops at      */
/*           the first failed writer operation. The caller owns cleanup.      */
/*----------------------------------------------------------------------------*/

static int Bmp_WritePackedRow(BYTEW_strctWriter *bwIo, const uint8_t arrIndices[],
                               int iRowStart, int iWidth, int iBpp)
{
    int iLow;
    int i;

    if (iBpp == 8)
    {   /* One index per byte, so the row is a straight copy and the   */
        /* packing below does not apply.                               */
        for (i = 0; i < iWidth; i++)
        {   /* One pixel, one byte, per iteration. */
            if (!BYTEW_WriteU8(bwIo, (int)arrIndices[iRowStart + i]))
            {   /* A failed append stops further output for this operation. */
                return(FALSE);
            }
        }

        /* The whole row copied. */
        return(TRUE);
    }

    /* Past here the depth is 4, the only other one the caller passes. */
    for (i = 0; i < iWidth; i += 2)
    {   /* One output byte per iteration: two indices, the left pixel   */
        /* in the HIGH nibble.                                          */
        if ((i + 1) < iWidth)
        {   /* A full pair. */
            iLow = (int)arrIndices[iRowStart + i + 1];
        }
        else
        {   /* Odd width: the final byte's low nibble is unused. */
            iLow = 0;
        }

        /* The pair packed into one byte. */
        if (!BYTEW_WriteU8(bwIo, (((int)arrIndices[iRowStart + i] & 0x0F) << 4) | (iLow & 0x0F)))
        {   /* A failed append stops further output for this operation. */
            return(FALSE);
        }
    }

    /* The whole row packed and appended. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Bmp_WriteRle8Row:                                                          */
/*                                                                            */
/* Run-length encodes one row at 8 bits per pixel.                            */
/* The row's operations are appended, without a                               */
/* terminating end-of-line marker.                                            */
/*                                                                            */
/* THE HEURISTIC, and why it is where it is: an encoded run costs two         */
/* bytes whatever its length, while the same pixels inside an                 */
/* absolute run cost one byte each plus a two-byte header for the run         */
/* as a whole. So a repeat of three or more is always worth encoding,         */
/* a repeat of two breaks even, and a repeat of one is worse. This            */
/* encoder therefore takes runs of three or more and gathers                  */
/* everything else into absolute runs -- falling back to                      */
/* single-pixel encoded runs when there are too few literals to reach         */
/* absolute mode's three-pixel minimum.                                       */
/*                                                                            */
/* The result is valid rather than optimal, and that distinction is           */
/* deliberate: the format lets any valid encoding stand, and an               */
/* optimal one would need a search across the row.  What the                  */
/* difference is on real images has not been measured.                        */
/*                                                                            */
/* Arguments:                                                                 */
/*     bwIo         : Writer to append to.                                    */
/*     arrIndices   : Per-pixel palette indices for the whole image.          */
/*     iRowStart    : Index of this row's first pixel.                        */
/*     iWidth       : Pixels in the row.                                      */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE after the requested bytes are appended; FALSE stops at      */
/*           the first failed writer operation. The caller owns cleanup.      */
/*----------------------------------------------------------------------------*/

static int Bmp_WriteRle8Row(BYTEW_strctWriter *bwIo, const uint8_t arrIndices[],
                            int iRowStart, int iWidth)
{
    int iRunLength;
    int iLiteralStart;
    int iX;

    /* A row always starts at its first column. */
    iX = 0;

    while (iX < iWidth)
    {   /* One operation per iteration: what lies ahead decides which. */
        iRunLength = Bmp_CountRun8(arrIndices, iRowStart, iWidth, iX);

        if (iRunLength >= 3)
        {   /* Worth an encoded run on its own: count, then the index. */
            if (!BYTEW_WriteU8(bwIo, iRunLength)
                || !BYTEW_WriteU8(bwIo, (int)arrIndices[iRowStart + iX]))
            {   /* A failed append stops further output for this operation. */
                return(FALSE);
            }

            /* On past the run. */
            iX = iX + iRunLength;
        }
        else
        {   /* Gather literals until a run worth encoding appears,   */
            /* or the 255 a count byte can hold.                     */
            iLiteralStart = iX;

            while (iX < iWidth && (iX - iLiteralStart) < 255)
            {   /* One pixel considered per iteration; stop as soon   */
                /* as a three-or-longer run begins.                   */
                if (Bmp_CountRun8(arrIndices, iRowStart, iWidth, iX) >= 3)
                {   /* Leave that run for the next iteration. */
                    break;
                }

                /* A literal: take it into the gathered run. */
                iX = iX + 1;
            }

            /* The flush picks the form that suits how many gathered. */
            if (!Bmp_FlushRle8Literals(bwIo, arrIndices, iRowStart + iLiteralStart,
                                       iX - iLiteralStart))
            {   /* The row helper stopped at its first refused append. */
                return(FALSE);
            }
        }
    }

    /* The whole row encoded and appended. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Bmp_CountRun8:                                                             */
/*                                                                            */
/* Counts how many consecutive pixels from a position share the same          */
/* index, capped at 255 and at the end of the row.                            */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrIndices  : Per-pixel palette indices.                               */
/*     iRowStart   : Index of the row's first pixel.                          */
/*     iWidth      : Pixels in the row.                                       */
/*     iX          : Column to start counting from.                           */
/*                                                                            */
/* Returns:                                                                   */
/*     int         : Run length, at least 1.                                  */
/*----------------------------------------------------------------------------*/

static int Bmp_CountRun8(const uint8_t arrIndices[], int iRowStart,
                         int iWidth, int iX)
{
    uint8_t byValue;
    int iRun;

    /* The pixel at iX is a run of one by itself. */
    byValue = arrIndices[iRowStart + iX];
    iRun = 1;

    while ((iX + iRun) < iWidth && iRun < 255 &&
           arrIndices[iRowStart + iX + iRun] == byValue)
    {   /* Same index, still inside the row, still inside the count. */
        iRun = iRun + 1;
    }

    /* At least the pixel we started on. */
    return(iRun);
}

/*----------------------------------------------------------------------------*/
/* Bmp_FlushRle8Literals:                                                     */
/*                                                                            */
/* Emits a gathered run of non-repeating pixels, choosing absolute            */
/* mode when there are enough of them and short encoded runs when             */
/* there are not.                                                             */
/*                                                                            */
/* Absolute mode needs at least three pixels -- counts of 0, 1 and 2          */
/* are the escape codes for end-of-line, end-of-bitmap and delta --           */
/* so one or two leftover literals must go out as encoded runs of             */
/* length one each instead. Forgetting that produces a stream that            */
/* reads as an escape and derails the whole row.                              */
/*                                                                            */
/* Arguments:                                                                 */
/*     bwIo        : Writer to append to.                                     */
/*     arrIndices  : Per-pixel palette indices.                               */
/*     iStart      : Absolute index of the first literal.                     */
/*     iCount      : Number of literals.                                      */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE after the requested bytes are appended; FALSE stops at      */
/*           the first failed writer operation. The caller owns cleanup.      */
/*----------------------------------------------------------------------------*/

static int Bmp_FlushRle8Literals(BYTEW_strctWriter *bwIo,
                                 const uint8_t arrIndices[], int iStart, int iCount)
{
    int i;

    if (iCount < 1)
    {   /* Nothing gathered; emit nothing. */
        return(TRUE);
    }

    if (iCount < 3)
    {   /* Too few for absolute mode, whose count byte would collide   */
        /* with an escape code. Emit them as short encoded runs.       */
        for (i = 0; i < iCount; i++)
        {   /* One pixel per two-byte operation; wasteful but valid. */
            if (!BYTEW_WriteU8(bwIo, 1)
                || !BYTEW_WriteU8(bwIo, (int)arrIndices[iStart + i]))
            {   /* A failed append stops further output for this operation. */
                return(FALSE);
            }
        }

        /* The leftovers sent as single-pixel runs. */
        return(TRUE);
    }

    /* The absolute-mode escape: a zero, then the pixel count. */
    if (!BYTEW_WriteU8(bwIo, 0)
        || !BYTEW_WriteU8(bwIo, iCount))
    {   /* A failed append stops further output for this operation. */
        return(FALSE);
    }

    for (i = 0; i < iCount; i++)
    {   /* One literal index per iteration, one byte each. */
        if (!BYTEW_WriteU8(bwIo, (int)arrIndices[iStart + i]))
        {   /* A failed append stops further output for this operation. */
            return(FALSE);
        }
    }

    if ((iCount & 1) != 0)
    {   /* An absolute run occupies an even number of bytes. */
        if (!BYTEW_WriteU8(bwIo, 0))
        {   /* A failed append stops further output for this operation. */
            return(FALSE);
        }
    }

    /* The literal run appended in full, padded to an even length. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Bmp_WriteRle4Row:                                                          */
/*                                                                            */
/* Run-length encodes one row at 4 bits per pixel.                            */
/* The row's operations are appended, without a                               */
/* terminating end-of-line marker.                                            */
/*                                                                            */
/* RLE4'S ENCODED MODE IS NOT A RUN OF ONE COLOR -- it is a run of            */
/* an ALTERNATING PAIR. The value byte holds two indices and the              */
/* decoder emits them alternately, high nibble first, for the whole           */
/* count. A solid run is just the case where both nibbles are equal,          */
/* so writing the general form costs nothing extra and additionally           */
/* compresses two-color dither and hatch patterns.                            */
/*                                                                            */
/* Arguments:                                                                 */
/*     bwIo         : Writer to append to.                                    */
/*     arrIndices   : Per-pixel palette indices for the whole image.          */
/*     iRowStart    : Index of this row's first pixel.                        */
/*     iWidth       : Pixels in the row.                                      */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE after the requested bytes are appended; FALSE stops at      */
/*           the first failed writer operation. The caller owns cleanup.      */
/*----------------------------------------------------------------------------*/

static int Bmp_WriteRle4Row(BYTEW_strctWriter *bwIo, const uint8_t arrIndices[],
                            int iRowStart, int iWidth)
{
    int iRunLength;
    int iLiteralStart;
    int iFirst;
    int iSecond;
    int iX;

    /* A row always starts at its first column. */
    iX = 0;

    while (iX < iWidth)
    {   /* One operation per iteration: what lies ahead decides which. */
        iRunLength = Bmp_CountRun4(arrIndices, iRowStart, iWidth, iX);

        if (iRunLength >= 3)
        {   /* Worth an encoded run. The two nibbles are this pixel     */
            /* and the next; for a solid run they are the same value.   */
            iFirst = (int)arrIndices[iRowStart + iX];

            if ((iX + 1) < iWidth)
            {   /* The alternating partner. */
                iSecond = (int)arrIndices[iRowStart + iX + 1];
            }
            else
            {   /* A guard only: a run of three or more always has a   */
                /* next pixel, so this cannot fire.                    */
                iSecond = iFirst;
            }

            /* Count, then the pair; the decoder alternates them. */
            if (!BYTEW_WriteU8(bwIo, iRunLength)
                || !BYTEW_WriteU8(bwIo, ((iFirst & 0x0F) << 4) | (iSecond & 0x0F)))
            {   /* A failed append stops further output for this operation. */
                return(FALSE);
            }

            /* On past the run. */
            iX = iX + iRunLength;
        }
        else
        {   /* Gather literals until a run worth encoding appears,   */
            /* or the 255 a count byte can hold.                     */
            iLiteralStart = iX;

            while (iX < iWidth && (iX - iLiteralStart) < 255)
            {   /* One pixel considered per iteration; stop as soon   */
                /* as a three-or-longer run begins.                   */
                if (Bmp_CountRun4(arrIndices, iRowStart, iWidth, iX) >= 3)
                {   /* Leave that run for the next iteration. */
                    break;
                }

                /* A literal: take it into the gathered run. */
                iX = iX + 1;
            }

            /* The flush picks the form that suits how many gathered. */
            if (!Bmp_FlushRle4Literals(bwIo, arrIndices, iRowStart + iLiteralStart,
                                       iX - iLiteralStart))
            {   /* The row helper stopped at its first refused append. */
                return(FALSE);
            }
        }
    }

    /* The whole row encoded and appended. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Bmp_CountRun4:                                                             */
/*                                                                            */
/* Counts how far an ALTERNATING PAIR pattern continues from a                */
/* position -- a, b, a, b, ... -- capped at 255 and the row end.              */
/*                                                                            */
/* A solid run of one color is the case a == b, so this single                */
/* function serves both and there is no separate solid-run path to            */
/* keep in step with it.                                                      */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrIndices  : Per-pixel palette indices.                               */
/*     iRowStart   : Index of the row's first pixel.                          */
/*     iWidth      : Pixels in the row.                                       */
/*     iX          : Column to start counting from.                           */
/*                                                                            */
/* Returns:                                                                   */
/*     int         : Run length, at least 1.                                  */
/*----------------------------------------------------------------------------*/

static int Bmp_CountRun4(const uint8_t arrIndices[], int iRowStart,
                         int iWidth, int iX)
{
    uint8_t byFirst;
    uint8_t bySecond;
    uint8_t byWanted;
    int iRun;

    /* The pair is whatever the first two pixels are, whether they   */
    /* differ or not, so any two pixels are a pattern of two.        */
    byFirst = arrIndices[iRowStart + iX];

    if ((iX + 1) >= iWidth)
    {   /* Only one pixel left in the row, so a run of one. */
        return(1);
    }

    /* The second of the pair, and the two pixels counted. */
    bySecond = arrIndices[iRowStart + iX + 1];
    iRun     = 2;

    /* Extended one pixel at a time while the pattern holds. */
    while ((iX + iRun) < iWidth && iRun < 255)
    {   /* One further pixel per iteration: even offsets from the   */
        /* start must match the first value, odd the second.        */
        if ((iRun & 1) == 0)
        {   /* An even step back to the first of the pair. */
            byWanted = byFirst;
        }
        else
        {   /* An odd step, so the second. */
            byWanted = bySecond;
        }

        if (arrIndices[iRowStart + iX + iRun] != byWanted)
        {   /* The pattern broke. */
            break;
        }

        /* It held: one pixel longer. */
        iRun = iRun + 1;
    }

    /* The length of the alternating pattern, at least two here. */
    return(iRun);
}

/*----------------------------------------------------------------------------*/
/* Bmp_FlushRle4Literals:                                                     */
/*                                                                            */
/* Emits gathered non-repeating pixels at 4 bits, in absolute mode            */
/* when there are at least three and as short encoded runs otherwise.         */
/*                                                                            */
/* Arguments:                                                                 */
/*     bwIo        : Writer to append to.                                     */
/*     arrIndices  : Per-pixel palette indices.                               */
/*     iStart      : Absolute index of the first literal.                     */
/*     iCount      : Number of literals.                                      */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE after the requested bytes are appended; FALSE stops at      */
/*           the first failed writer operation. The caller owns cleanup.      */
/*----------------------------------------------------------------------------*/

static int Bmp_FlushRle4Literals(BYTEW_strctWriter *bwIo,
                                 const uint8_t arrIndices[], int iStart, int iCount)
{
    int iRunBytes;
    int iLow;
    int i;

    if (iCount < 1)
    {   /* Nothing gathered. */
        return(TRUE);
    }

    if (iCount < 3)
    {   /* Too few for absolute mode; emit as encoded runs of one. */
        for (i = 0; i < iCount; i++)
        {   /* Both nibbles the same, so the run reads as one pixel. */
            if (!BYTEW_WriteU8(bwIo, 1)
                || !BYTEW_WriteU8(bwIo, (((int)arrIndices[iStart + i] & 0x0F) << 4) |
                                ((int)arrIndices[iStart + i] & 0x0F)))
            {   /* A failed append stops further output for this operation. */
                return(FALSE);
            }
        }

        /* The leftovers sent as single-pixel runs. */
        return(TRUE);
    }

    /* The absolute-mode escape: a zero, then the PIXEL count. */
    if (!BYTEW_WriteU8(bwIo, 0)
        || !BYTEW_WriteU8(bwIo, iCount))
    {   /* A failed append stops further output for this operation. */
        return(FALSE);
    }

    for (i = 0; i < iCount; i += 2)
    {   /* One output byte per iteration: two indices, the first   */
        /* in the high nibble.                                     */
        if ((i + 1) < iCount)
        {   /* A full pair. */
            iLow = (int)arrIndices[iStart + i + 1];
        }
        else
        {   /* Odd count: the final low nibble is unused. */
            iLow = 0;
        }

        /* The pair packed into one byte. */
        if (!BYTEW_WriteU8(bwIo, (((int)arrIndices[iStart + i] & 0x0F) << 4) | (iLow & 0x0F)))
        {   /* A failed append stops further output for this operation. */
            return(FALSE);
        }
    }

    /* The bytes the loop above wrote, for the parity test below. */
    iRunBytes = (iCount + 1) >> 1;

    if ((iRunBytes & 1) != 0)
    {   /* An absolute run occupies an even number of BYTES -- note   */
        /* that is bytes, not pixels, which is why the count is       */
        /* halved before the parity test.                             */
        if (!BYTEW_WriteU8(bwIo, 0))
        {   /* A failed append stops further output for this operation. */
            return(FALSE);
        }
    }

    /* The literal run appended in full, padded to an even length. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Bmp_FlipVertically:                                                        */
/*                                                                            */
/* Reverses the row order of a decoded image in place, to turn a              */
/* bottom-up file into a top-down buffer.                                     */
/*                                                                            */
/* Done as a separate pass after decoding rather than by writing rows         */
/* backwards during it.  The decode loops already juggle bit                  */
/* unpacking and row padding, and adding a reversed destination index         */
/* to that is where off-by-one errors live.  One extra pass over the          */
/* buffer is cheap by comparison.                                             */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIo  : Buffer to flip, modified in place.                            */
/*                                                                            */
/* Returns:                                                                   */
/*     void   : The rows are reversed.                                        */
/*----------------------------------------------------------------------------*/

static void Bmp_FlipVertically(IMG_strctBuffer *imgIo)
{
    uint8_t *pSamples;
    uint8_t bySwap;
    int iStride;
    int iTop;
    int iBottom;
    int iY;
    int i;

    /* Only ever the 8-bit array: this decoder writes only 8-bit pictures. */
    pSamples = imgIo->IMG_pSamples8;
    iStride = imgIo->IMG_iWidth * imgIo->IMG_iChannels;

    for (iY = 0; iY < (imgIo->IMG_iHeight >> 1); iY++)
    {   /* One row pair per iteration: half the rows, each swapped    */
        /* with its mirror, an odd height's middle row staying put.   */
        iTop    = iY * iStride;
        iBottom = (imgIo->IMG_iHeight - 1 - iY) * iStride;

        for (i = 0; i < iStride; i++)
        {   /* One sample swapped per iteration. */
            bySwap                = pSamples[iTop + i];
            pSamples[iTop + i]    = pSamples[iBottom + i];
            pSamples[iBottom + i] = bySwap;
        }
    }
}

/*----------------------------------------------------------------------------*/
/* Bmp_ForceOpaque:                                                           */
/*                                                                            */
/* Sets every alpha sample to 255.  Applied only when the decoded             */
/* image's alpha was zero everywhere -- see the compatibility note in         */
/* the file header for why that case is treated as "opaque" rather            */
/* than "invisible".                                                          */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIo  : A four-channel buffer, modified in place.                     */
/*                                                                            */
/* Returns:                                                                   */
/*     void   : Every alpha sample becomes 255.                               */
/*----------------------------------------------------------------------------*/

static void Bmp_ForceOpaque(IMG_strctBuffer *imgIo)
{
    int i;

    for (i = 3; i < IMG_SampleCount(imgIo); i += 4)
    {   /* Every fourth sample is an alpha, starting at index 3. */
        imgIo->IMG_pSamples8[i] = 255;
    }
}

/*----------------------------------------------------------------------------*/
/* Bmp_TryExpectByte:                                                         */
/*                                                                            */
/* Reads one byte and checks it against an expected value, for the            */
/* two signature bytes.                                                       */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo       : Reader to take the byte from.                             */
/*     iExpected  : The value it must have.                                   */
/*     sReason    : Receives "" or a short description.                       */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when a byte was available and matched; FALSE a refusal.     */
/*----------------------------------------------------------------------------*/

static int Bmp_TryExpectByte(BYTER_strctReader *brIo, int iExpected,
                             char sReason[])
{
    int iGot;

    /* Stays "" unless a refusal below replaces it. */
    Bmp_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (!BYTER_TryReadU8(brIo, &iGot))
    {   /* Ran out of bytes. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: truncated signature");
        return(FALSE);
    }

    if (iGot != iExpected)
    {   /* Wrong byte; the caller phrases the message. */
        Bmp_SetReason(sReason, IMG_REASON_BYTES, "BMP: unexpected signature byte");
        return(FALSE);
    }

    /* The expected byte was present. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Bmp_HighBit:                                                               */
/*                                                                            */
/* Returns the index of the highest set bit, or -1 for zero.                  */
/* Transcoded from stbi__high_bit, including its binary-search shape.         */
/*                                                                            */
/* Arguments:                                                                 */
/*     uValue  : The value to examine.                                        */
/*                                                                            */
/* Returns:                                                                   */
/*     int     : Bit index 0..31, or -1 when uValue is zero.                  */
/*----------------------------------------------------------------------------*/

static int Bmp_HighBit(uint32_t uValue)
{
    uint32_t uWork;
    int iBit;

    if (uValue == 0u)
    {   /* No bits set at all. */
        return(-1);
    }

    /* A binary search down the value's width: each test below that   */
    /* passes adds its half and discards it.                          */
    uWork = uValue;
    iBit  = 0;

    if (uWork >= 0x10000u)
    {   /* Top half occupied; discard the low sixteen bits. */
        iBit  = iBit + 16;
        uWork = uWork >> 16;
    }

    if (uWork >= 0x00100u)
    {   /* Discard the low eight of what remains. */
        iBit  = iBit + 8;
        uWork = uWork >> 8;
    }

    if (uWork >= 0x00010u)
    {   /* Discard the low four. */
        iBit  = iBit + 4;
        uWork = uWork >> 4;
    }

    if (uWork >= 0x00004u)
    {   /* Discard the low two. */
        iBit  = iBit + 2;
        uWork = uWork >> 2;
    }

    if (uWork >= 0x00002u)
    {   /* One more bit above the base. */
        iBit = iBit + 1;
    }

    /* The index of the highest set bit. */
    return(iBit);
}

/*----------------------------------------------------------------------------*/
/* Bmp_BitCount:                                                              */
/*                                                                            */
/* Counts the set bits in a value, by the classic parallel-sum trick.         */
/* Transcoded from stbi__bitcount.                                            */
/*                                                                            */
/* Arguments:                                                                 */
/*     uValue  : The value to examine.                                        */
/*                                                                            */
/* Returns:                                                                   */
/*     int     : Number of set bits, 0..32.                                   */
/*----------------------------------------------------------------------------*/

static int Bmp_BitCount(uint32_t uValue)
{
    uint32_t uWork;

    /* A working copy; the argument stays as passed. */
    uWork = uValue;

    /* Each step folds pairs of counts together: bits, then nibbles,   */
    /* then bytes, then halves.  No branches and no loop.              */
    uWork = (uWork & 0x55555555u) + ((uWork >> 1) & 0x55555555u);
    uWork = (uWork & 0x33333333u) + ((uWork >> 2) & 0x33333333u);
    uWork = (uWork + (uWork >> 4)) & 0x0F0F0F0Fu;
    uWork = uWork + (uWork >> 8);
    uWork = uWork + (uWork >> 16);

    /* The low byte now holds the total. */
    return((int)(uWork & 0xFFu));
}

/*----------------------------------------------------------------------------*/
/* Bmp_ShiftSigned:                                                           */
/*                                                                            */
/* Extracts a channel of up to eight bits and scales it to                    */
/* a full 8-bit range.  Transcoded from stbi__shiftsigned, tables included.   */
/*                                                                            */
/* THE TABLES ARE BIT REPLICATION, NOT ARITHMETIC, and that is the            */
/* part worth understanding.  A five-bit channel holding 31 must              */
/* become 255, not 31 and not 248 -- so the value is not scaled by            */
/* multiplying and dividing but by REPEATING its bit pattern up the           */
/* byte: 11111 becomes 11111111.  The multiplier for a width of n             */
/* is the number whose set bits sit exactly n apart, and the shift            */
/* discards the surplus.  A naive value * 255 / 31 gives the same             */
/* answer for the endpoints and differs in the middle, by one unit,           */
/* which is hard to place when comparing against another decoder.             */
/*                                                                            */
/* Arguments:                                                                 */
/*     uValue  : The masked-off channel bits, still in position.              */
/*     iShift  : Right shift to bring the high bit to position 7;             */
/*               negative means shift left instead.                           */
/*     iBits   : Width of the channel, 0..8.                                  */
/*                                                                            */
/* Returns:                                                                   */
/*     int     : The channel scaled to 0..255.                                */
/*----------------------------------------------------------------------------*/

static int Bmp_ShiftSigned(uint32_t uValue, int iShift, int iBits)
{
    uint32_t uWork;

    if (iBits < 0 || iBits > 8)
    {   /* Outside the tables.  The caller already refuses masks wider   */
        /* than eight bits, so reaching here means a logic error         */
        /* rather than bad data; return black instead of indexing off    */
        /* the end of the table.                                         */
        return(0);
    }

    /* A working copy; stb's asserts on the range have no place here,   */
    /* since the mask and the shift together keep it under 256.         */
    uWork = uValue;

    if (iShift < 0)
    {   /* The channel sits below bit 7 and must move up. */
        uWork = uWork << (-iShift);
    }
    else
    {   /* The channel sits above bit 7 and must move down. */
        uWork = uWork >> iShift;
    }

    /* Drop the bits below the channel's own width, leaving the value   */
    /* right-aligned in iBits bits.                                     */
    uWork = uWork >> (8 - iBits);

    /* Replicate the pattern up to eight bits.  See the header. */
    return((int)((uWork * BMP_arrMulTable[iBits]) >> BMP_arrShiftTable[iBits]));
}

/*------------------------------------------------------------------------------*/
/* Bmp_Signed32:                                                                */
/*                                                                              */
/* Reconstructs the signed value of a 32-bit pattern. Header fields and the     */
/* RLE decoder's unchecked position counters use that interpretation even at    */
/* the top bit. No out-of-range signed cast or signed arithmetic overflow is    */
/* required.                                                                    */
/*                                                                              */
/* Arguments:                                                                   */
/*     uValue : The complete unsigned bit pattern.                              */
/*                                                                              */
/* Returns:                                                                     */
/*     int : The corresponding signed 32-bit value, including INT32_MIN.        */
/*------------------------------------------------------------------------------*/

static int Bmp_Signed32(uint32_t uValue)
{
    if (uValue <= (uint32_t)INT32_MAX)
    {   /* The positive half fits an int directly. */
        return((int)uValue);
    }

    /* The complemented magnitude fits; negation and the final one remain   */
    /* representable, including the most-negative signed 32-bit value.      */
    return(-(int)(UINT32_MAX - uValue) - 1);
}

/*-----------------------------------------------------------------------------*/
/* Bmp_SetReason:                                                              */
/*                                                                             */
/* Formats optional caller-owned diagnostic text without allocating. A short   */
/* buffer truncates safely; operation status remains the authoritative result. */
/*                                                                             */
/* Arguments:                                                                  */
/*     sReason     : Writable text buffer, or null to suppress text.           */
/*     iReasonSize : Capacity including NUL; below 1 suppresses text.          */
/*     sFormat     : A printf format, one of this file's own literals.         */
/*     ...         : Values matching the format.                               */
/*                                                                             */
/* Returns:                                                                    */
/*     void : a non-null buffer of positive size holds terminated text.        */
/*-----------------------------------------------------------------------------*/

static void Bmp_SetReason(char sReason[], int iReasonSize,
                           const char *sFormat, ...)
{
    va_list args;

    if (sReason == 0 || iReasonSize < 1)
    {   /* Status remains meaningful without diagnostic storage. */
        return;
    }

    /* Keep truncated and encoding-error results initialized and terminated. */
    sReason[0] = '\0';
    va_start(args, sFormat);
    vsnprintf(sReason, (size_t)iReasonSize, sFormat, args);
    va_end(args);
    sReason[iReasonSize - 1] = '\0';
}
