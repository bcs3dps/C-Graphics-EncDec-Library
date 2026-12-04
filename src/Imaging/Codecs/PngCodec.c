/*----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                           */
/* Copyright (c) 2026 B. C. Services                                          */
/*                                                                            */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for  */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.        */
/*----------------------------------------------------------------------------*/
/* The chunk layer in this file is written from the PNG specification         */
/* (W3C/ISO 15948) rather than transcoded, because the two candidate sources  */
/* both fold chunk handling into their own I/O abstractions and neither       */
/* transcodes cleanly on its own. The PIXEL paths that follow ARE             */
/* transcoded, and each names its own source:                                 */
/*                                                                            */
/*   DECODE  stb_image.h v2.30 (nothings/stb, commit 2c980bb5)                */
/*   ENCODE  lodepng.cpp (lvandeve/lodepng, version 20260119, ed6fe582)       */
/*                                                                            */
/* THE SOURCE SPLIT IS DELIBERATE AND WAS DECIDED ON THE CODE rather than on  */
/* either project's description of itself. stb's DECODER is complete -- every */
/* bit depth, every color type, tRNS, Adam7 -- and it is the lineage this     */
/* library already uses for BMP. But stb_image_write's PNG ENCODER writes     */
/* only 8-bit non-interlaced truecolor and grayscale: its color-type table    */
/* is literally `int ctype[5] = { -1, 0, 4, 2, 6 }`, indexed by channel       */
/* count, with no palette entry and no depth choice. It cannot write the      */
/* shapes this codec writes. lodepng is spec-complete in both directions AND  */
/* its zlib half is separable by design (LODEPNG_NO_COMPILE_ZLIB, and a       */
/* custom_zlib hook), which matters because this library already has          */
/* the ZLIB module and does not want a second deflate implementation.         */
/*                                                                            */
/* Both licences -- stb dual MIT/public-domain, lodepng zlib -- permit their  */
/* use under this file's MIT OR GPL-2.0-or-later.                             */
/*----------------------------------------------------------------------------*/
/* PngCodec.c -- Portable Network Graphics                           (PNG_)   */
/*----------------------------------------------------------------------------*/
/* WHAT IS BUILT: PNG IN BOTH DIRECTIONS, EVERY IMAGE SHAPE THE SPECIFICATION */
/* DEFINES; ITS ANCILLARY CHUNKS BUT tRNS ARE SKIPPED, NOT INTERPRETED.       */
/*                                                                            */
/*   THE CHUNK LAYER  signature, chunk framing with CRC verification, IHDR    */
/*                    parse and validation, IEND, and the                     */
/*                    critical-versus-ancillary rule.                         */
/*   DECODE           depths 1, 2, 4, 8 and 16; color types 0, 2, 3, 4 and    */
/*                    6; all five scanline filters; palette and sub-byte      */
/*                    grayscale; tRNS in both of its forms -- per-entry       */
/*                    palette alpha, and the single transparent color that    */
/*                    types 0 and 2 name; Adam7 interlacing.                  */
/*   ENCODE           every shape decode can read, which is the same list:    */
/*                    every depth and color type, palettised output with an   */
/*                    exact palette, tRNS, Adam7, and a per-scanline filter   */
/*                    heuristic.                                              */
/*                                                                            */
/* Every legal PNG within this library's size limits is decoded rather than   */
/* refused, and PNG_TryEncode writes every shape PNG_TryDecode reads --       */
/* the limits being the dimension ceiling, the memory available and an int's  */
/* length limit.                                                              */
/*                                                                            */
/* The refusals of a file are statements about the FILE -- a chunk            */
/* combination the specification forbids, a length that contradicts the       */
/* header, a CRC that does not match -- and each says what is wrong; running  */
/* out of memory is reported in words of its own.                             */
/*                                                                            */
/* THE FILE STRUCTURE:                                                        */
/*                                                                            */
/*   8-byte signature   89 50 4E 47 0D 0A 1A 0A                               */
/*   then chunks, each  length (4 bytes, big-endian, of the DATA only)        */
/*                      type   (4 bytes, ASCII)                               */
/*                      data   (length bytes)                                 */
/*                      CRC    (4 bytes, over TYPE AND DATA, not the length)  */
/*                                                                            */
/* THE CRC DOES NOT COVER THE LENGTH FIELD, which is why this file uses       */
/* the CRC32 module's incremental Begin/Update/Finish trio: type and data     */
/* are separate spans and concatenating them just to checksum would           */
/* copy every chunk.                                                          */
/*                                                                            */
/* THE SIGNATURE IS DESIGNED, NOT ARBITRARY. The high bit in 0x89 detects a   */
/* transport that stripped it; "PNG" is readable in a hex dump; the CR-LF     */
/* pair catches a transfer that converted line endings; 0x1A stops MS-DOS     */
/* TYPE from dumping the rest of the file; and the trailing LF catches the    */
/* reverse line-ending conversion. Every byte of it is a different failure    */
/* mode being tested for. That per-byte account is not in the third edition,  */
/* which says only that the signature tells a PNG from other data and allows  */
/* early detection of some transmission errors; it is not verified here.      */
/*                                                                            */
/* CRITICAL VERSUS ANCILLARY, which is the rule that makes PNG extensible:    */
/* bit 5 of a chunk type's FIRST byte -- equivalently, whether that letter is */
/* lower case -- says whether a decoder may ignore the chunk. An ancillary    */
/* chunk it does not understand is skipped.  On a CRITICAL one the            */
/* specification (W3C PNG, third edition, chunk naming) says a decoder shall  */
/* tell the user the image holds what it cannot safely interpret, and this    */
/* one does so by REFUSING THE FILE, as that chunk may change how the pixels  */
/* are to be read.                                                            */
/*                                                                            */
/* A null argument is refused with a reason; each allocation is tested and a  */
/* failure refused; reasons go into the caller's fixed-size buffer through    */
/* Png_SetReason and Png_PrefixReason.                                        */
/*                                                                            */
/* PORTABILITY: pure array and integer work, no platform surface.             */
/*----------------------------------------------------------------------------*/

/* PngCodec.h: this codec's header and options records and prototypes, and     */
/* through it the picture record (IMG_) and the reader (BYTER_).  The rest:    */
/* ImageDecoderDispatch.h for IMGDEC_TryValidateWindow; ByteWriter.h for the   */
/* writer that builds IHDR's payload and the interlaced stream; Crc32.h for    */
/* the chunk CRCs; ZlibStreamCodec.h for the inflate, the deflate and its      */
/* bound; ImagingDefs.h for TRUE / FALSE and IMG_REASON_BYTES; limits.h for    */
/* INT_MAX and CHAR_BIT; stdarg.h and stdio.h for Png_SetReason's vsnprintf;   */
/* stdlib.h for calloc, malloc and free; string.h for memset, memcpy,          */
/* memmove and strlen.                                                         */
#include "PngCodec.h"
#include "../Core/ImageDecoderDispatch.h"
#include "../Core/ByteWriter.h"
#include "../Core/Crc32.h"
#include "../Core/ZlibStreamCodec.h"
#include "../ImagingDefs.h"
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*----------------------------------------------------------------------------*/
/* PNG module:                                                                */
/* The chunk layer, the header reader, and every pixel path above them:       */
/* unfiltering, unpacking, palette expansion and encoding.                    */
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* Structural sizes.                                                          */
/*----------------------------------------------------------------------------*/

#define PNG_SIGNATURE_SIZE 8        // the eight designed bytes
#define PNG_CHUNK_OVERHEAD 12       // 4 length + 4 type + 4 CRC
#define PNG_IHDR_DATA_SIZE 13       // IHDR's data is exactly this long

/*----------------------------------------------------------------------------*/
/* Encoder constants.                                                         */
/*----------------------------------------------------------------------------*/

#define PNG_DEFAULT_DEFLATE_LEVEL 6  // the conventional zlib default effort
#define PNG_ENCODE_OVERHEAD 96       // signature plus IHDR and IEND, with room

/* The longest stage prefix plus a signed int's possible characters. */
#define PNG_REASON_PREFIX_SIZE (sizeof("PNG encode: interlace pass : ") + (sizeof(int) * CHAR_BIT)) // includes NUL and conservatively bounds the pass number

/*----------------------------------------------------------------------------*/
/* Palette limits. A PLTE chunk holds three bytes per entry -- red,           */
/* green, blue, each 8 bits -- and no more than 256 entries, because          */
/* 8 is the deepest an index may be.                                          */
/*----------------------------------------------------------------------------*/

#define PNG_PALETTE_ENTRY_BYTES 3    // red, green, blue; alpha comes from tRNS
#define PNG_PALETTE_MAX_ENTRIES 256  // an 8-bit index cannot reach further
#define PNG_RGBA_ENTRY_BYTES 4       // the working palette's stride, alpha included

/*----------------------------------------------------------------------------*/
/* SUB-BYTE SAMPLE SCALING, indexed by bit depth.                             */
/*                                                                            */
/* A grayscale sample narrower than a byte has to be widened to fill          */
/* 0 to 255, and the right widening is REPLICATION, not division. A           */
/* 4-bit value of 15 must become 255, not 240; a 2-bit value of 3 must        */
/* become 255, not 192. Multiplying by these figures does exactly             */
/* that, because each one is the bit pattern repeated: 0x11 is 0001           */
/* 0001, 0x55 is 01010101, 0xFF is 11111111. So value times multiplier        */
/* copies the value into every field of the byte, which is the same           */
/* answer as value divided by the maximum, times 255, and needs no            */
/* division.                                                                  */
/*                                                                            */
/* This is the same replication rule the BMP module's 16-bit path uses, and   */
/* it is worth recognising as one rule rather than two: a 5-bit BMP           */
/* channel of 31 becomes 255 for the same reason.                             */
/*                                                                            */
/* THE ZERO ENTRIES ARE UNREACHABLE, not defaults. Depths 3, 5, 6 and         */
/* 7 do not exist in PNG and IHDR validation refuses them long before         */
/* this table is indexed. Index 0 is likewise unreachable.                    */
/*                                                                            */
/* PALETTE INDICES ARE NEVER SCALED. An index is a number that names          */
/* an entry, not a light level, so scaling one would look up the              */
/* wrong color. That distinction is why the scale is chosen from the          */
/* COLOR TYPE rather than from the depth alone.                               */
/*----------------------------------------------------------------------------*/

static const uint8_t PNG_arrDepthScale[] = { 0, 0xFF, 0x55, 0, 0x11, 0, 0, 0, 0x01 };  // multiplier per bit depth, 0 to 8

/*----------------------------------------------------------------------------*/
/* ADAM7 INTERLACING -- the seven-pass layout, as four tables.                */
/*                                                                            */
/* An interlaced PNG is not one image with its rows shuffled. It is           */
/* SEVEN COMPLETE SUB-IMAGES, each a sparse sample of the whole on            */
/* its own grid, stored one after another in the same zlib stream.            */
/* Each pass is filtered and packed entirely independently: its own           */
/* width, its own scanline padding, its own filter byte on every row.         */
/*                                                                            */
/* Pass p takes the pixels whose coordinates are                              */
/*                                                                            */
/*     x = PNG_arrAdam7Xorig[p] + (i * PNG_arrAdam7Xspacing[p])               */
/*     y = PNG_arrAdam7Yorig[p] + (j * PNG_arrAdam7Yspacing[p])               */
/*                                                                            */
/* which is the familiar 8x8 tile pattern: pass 0 is one pixel in             */
/* every 8x8 block, and each later pass fills in half the gaps left           */
/* by its predecessors until pass 6 supplies every remaining row.             */
/* The point of the arrangement is that a decoder reading the stream          */
/* progressively can display a whole coarse image after pass 0 rather         */
/* than a correct top third, which mattered a great deal over a               */
/* modem and is why the format carries it at all.                             */
/*                                                                            */
/* A PASS WHOSE WIDTH OR HEIGHT WORKS OUT TO ZERO IS ABSENT FROM THE          */
/* STREAM ENTIRELY -- no rows, and not even a filter byte. This is            */
/* the detail that breaks implementations, because narrow or short            */
/* images have several such passes: a one-pixel-wide image has at             */
/* least three, and consuming so much as one byte for any of them             */
/* puts every later pass out of step.                                         */
/*----------------------------------------------------------------------------*/

static const int PNG_arrAdam7Xorig[] = { 0, 4, 0, 2, 0, 1, 0 };     // pass's first column
static const int PNG_arrAdam7Yorig[] = { 0, 0, 4, 0, 2, 0, 1 };     // pass's first row
static const int PNG_arrAdam7Xspacing[] = { 8, 8, 4, 4, 2, 2, 1 };  // columns between its pixels
static const int PNG_arrAdam7Yspacing[] = { 8, 8, 8, 4, 4, 2, 2 };  // rows between its pixels

#define PNG_ADAM7_PASSES 7          // fixed by the format; never varies

/*----------------------------------------------------------------------------*/
/* Bit 5 of a chunk type's first byte. Set means the letter is lower          */
/* case, which means the chunk is ANCILLARY and may be ignored by a           */
/* decoder that does not understand it. Clear means CRITICAL.                 */
/*----------------------------------------------------------------------------*/

#define PNG_ANCILLARY_BIT 0x20000000u  // bit 5 of the first of the four packed bytes

/*----------------------------------------------------------------------------*/
/* The signature. See the file header for what each byte is for.              */
/*----------------------------------------------------------------------------*/

static uint8_t PNG_arrSignature[] = { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A };  // every file's first eight bytes

/*----------------------------------------------------------------------------*/
/* Exact RGBA palette lookup -- documentation table. Empty slots are marked   */
/* separately because every uint32_t pattern is a usable four-channel key.    */
/*----------------------------------------------------------------------------*/

typedef struct Png_strctPaletteSlot
{
    uint32_t Png_uKey;  // packed RGBA, read only when the index is nonnegative
    int Png_iIndex;     // first-seen palette number; -1 marks an empty lookup slot
} Png_strctPaletteSlot;

/* Private functions -- documentation table. */
static int Png_TryReadSignature(BYTER_strctReader *brIo, char sReason[]); // Consumes and checks the eight-byte signature.
static int Png_TryParseIhdr(const uint8_t arrIhdr[], PNGH_strctHeader *hdrOut,
                            char sReason[]);                             // validate IHDR fields into the caller's header record
static int Png_IsDepthValidForColorType(int iBitDepth, int iColorType);  // apply PNG's depth/color-type legality table
static int Png_TryPlanDecode(IMG_strctBytes mbufData,
                             int iOffset, int iLength, IMG_strctBytes mbufIdatBuf, PNGH_strctHeader *hdrOut,
                             int *piIdatBytes, uint8_t **ppPlteOut,
                             int *piPlteLength, uint8_t **ppTrnsOut,
                             int *piTrnsLength, int *piPackedRowBytes,
                             int64_t *plExpected, int *piChannels,
                             int *piBitsPerSample, int64_t *plStageSamples,
                             char sReason[]); // plan the direct decode; the PLTE / tRNS bodies come back as pointers into mbufData
static int Png_TryGatherChunksInto(IMG_strctBytes mbufData,
                                   int iOffset, int iLength, IMG_strctBytes mbufIdatBuf, PNGH_strctHeader *hdrOut,
                                   int *piIdatLengthOut, uint8_t **ppPlteOut,
                                   int *piPlteLengthOut, uint8_t **ppTrnsOut,
                                   int *piTrnsLengthOut, char sReason[]); // copy IDAT directly into caller storage or count it while checking the same chunk rules; PLTE / tRNS read in place
static int Png_TryCheckDecodeScope(const PNGH_strctHeader *hdrIn,
                                   IMG_strctBytes mbufPlte,
                                   IMG_strctBytes mbufTrns,
                                   char sReason[]); // Decides whether the chunks the walk gathered are legal together.
static int Png_TryUnfilterImage(const uint8_t arrRaw[], int iRawOffset,
                                const PNGH_strctHeader *hdrIn, int iWidth,
                                int iHeight, int iPackedRowBytes, uint8_t arrWorkIo[],
                                uint8_t arrDest8Io[], uint16_t arrDest16Io[],
                                char sReason[]);                   // reconstruct rows in the caller's two-row workspace and unpack file samples at the pass geometry
static int Png_Adam7PassWidth(int iWidth, int iPass);              // calculate one Adam7 pass width, including absent passes
static int Png_Adam7PassHeight(int iHeight, int iPass);            // How many rows one interlace pass has, for a given image height.
static int64_t Png_Adam7RawLength(const PNGH_strctHeader *hdrIn);  // sum exact packed pass rows and filter bytes
static int Png_TryDeinterlace(const uint8_t arrRaw[], const PNGH_strctHeader *hdrIn,
                              uint8_t arrWorkIo[], uint8_t arrPass8Io[], uint16_t arrPass16Io[],
                              uint8_t arrDest8Io[], uint16_t arrDest16Io[],
                              char sReason[]); // reconstruct each pass in the caller's pass buffer and scatter all seven into dense samples
static void Png_DecodeWorkSizes(const PNGH_strctHeader *hdrIn, int iPackedRowBytes,
                                int *piWorkBytes, int *piPassSamples,
                                int *piLargestPass); // the two-row workspace and the largest Adam7 pass's samples a decode needs
static void Png_CombineWideRow(const uint8_t arrWork[], int iWorkOffset,
                               uint16_t arrDestIo[], int iDestOffset, int iSampleCount); // join high/low wire bytes into host-order sixteen-bit samples
static void Png_ExpandPackedRow(const uint8_t arrWork[], int iWorkOffset,
                                uint8_t arrDestIo[], int iDestOffset, int iSampleCount,
                                int iBitDepth, int iColorType);                   // unpack sub-byte levels or unchanged palette indices
static int Png_PaethPredictor(int iA, int iB, int iC);                            // select the nearest-neighbour Paeth prediction
static int Png_DecodedChannelCount(const PNGH_strctHeader *hdrIn, int bHasTrns);  // map file samples and tRNS presence to output channels
static uint8_t *Png_BuildPaletteRgba(IMG_strctBytes mbufPlte,
                                     IMG_strctBytes mbufTrns,
                                     int *piEntryCountOut); // a new RGBA table from PLTE and optional tRNS, the caller's to free
static int Png_TryExpandPalette(const uint8_t arrIndices[], int iPixels,
                                const uint8_t arrPaletteRgba[], int iEntryCount,
                                int iChannels, uint8_t arrDestIo[],
                                char sReason[]); // Replaces every palette index with the color it names.
static void Png_ReadTransparentColor(const PNGH_strctHeader *hdrIn,
                                     const uint8_t arrTrns[], int aiColorOut[]); // fill caller storage with the whole or widened transparent color
static void Png_ApplyTransparentColor(const uint8_t arrSamples[], int iPixels,
                                      int iSamplesPerPixel, const int aiColor[],
                                      uint8_t arrDestIo[]); // append binary alpha while copying byte samples
static void Png_ApplyTransparentColor16(const uint16_t arrSamples[], int iPixels,
                                         int iSamplesPerPixel, const int aiColor[],
                                         uint16_t arrDestIo[]); // append binary sixteen-bit alpha while copying wide samples
static int Png_TryResolveColorType(const IMG_strctBuffer *imgIn,
                                   const PNGOPT_strctEncodeOptions *optIn,
                                   int *piColorTypeOut, int *piWantChannelsOut,
                                   char sReason[]); // resolve the requested color type and lossless source widening
static int Png_TryResolveBitDepth(const IMG_strctBuffer *imgIn,
                                  const PNGOPT_strctEncodeOptions *optIn,
                                  int iColorType, int *piBitDepthOut,
                                  char sReason[]); // resolve a legal exact output depth for the source samples
static int Png_TrySubByteRepresentable(const IMG_strctBuffer *imgIn, int iBitDepth,
                                       char sReason[]); // check every byte sample for exact sub-byte representability
static int Png_TryResolvePaletteDepth(const PNGOPT_strctEncodeOptions *optIn,
                                      int iEntryCount, int *piBitDepthOut,
                                      char sReason[]); // Works out how many bits an index needs, for a palettised file.
static void Png_Adam7Sizes(int iWidth, int iHeight, int iChannels, int iBitDepth,
                           int64_t *plStreamBytesOut, int *piPassSamplesOut); // the exact Adam7 stream's bytes and the largest pass's samples at a shape and depth
static int Png_TryBuildPalette(const IMG_strctBuffer *imgIn, uint8_t **ppPaletteOut,
                               int *piEntryCountOut, IMG_strctBytes mbufIndices,
                               char sReason[]); // return first-seen exact RGBA palette entries; write each pixel's index into the caller's buffer
static void Png_MakeIndexImage(int iWidth, int iHeight, IMG_strctBytes mbufIndices,
                               IMG_strctBuffer *imgIo);                              // lay a one-channel picture record over the palette indices, copying nothing
static uint8_t *Png_BuildPlteData(const uint8_t arrPaletteRgba[], int iEntryCount);  // new RGB-only PLTE bytes, the caller's to free
static uint8_t *Png_BuildPaletteTrnsData(const uint8_t arrPaletteRgba[], int iEntryCount,
                                         int *piLengthOut);  // new palette alphas, trailing opaque entries trimmed, the caller's to free
static int Png_ColorTypeForChannels(int iChannels);          // The color type that stores a given channel count without loss.
static uint8_t *Png_BuildIhdrData(int iWidth, int iHeight, int iBitDepth,
                                  int iColorType, int iInterlace); // The thirteen bytes of an IHDR chunk's payload.
static int Png_WriteChunkInto(IMG_strctBytes mbufOut,
                              int *piPos, uint32_t uType,
                              IMG_strctBytes mbufData,
                              int iOffset, int iLength); // write one pre-sized file chunk and CRC directly, passing on the writer's refusal
static void Png_FilteredStreamSizes(const IMG_strctBuffer *imgIn, int iBitDepth,
                                    int *piRowBytes, int64_t *plStreamBytes); // derive packed-row and complete filtered-stream sizes
static int Png_TryBuildFilteredStreamInto(const IMG_strctBuffer *imgIn,
                                          int iBitDepth, int iColorType,
                                          IMG_strctBytes mbufOut,
                                          int iOutOffset, IMG_strctBytes mbufRow, IMG_strctBytes mbufPrev, IMG_strctBytes mbufAttempt, char sReason[]); // filter directly into checked caller buffers with stable MINSUM ties
static int Png_TryBuildInterlacedStream(const IMG_strctBuffer *imgIn, int iBitDepth,
                                        int iColorType, IMG_strctBytes mbufOut,
                                        IMG_strctBytes mbufPass8, IMG_strctUShorts mbufPass16,
                                        IMG_strctBytes mbufRow, IMG_strctBytes mbufPrev,
                                        IMG_strctBytes mbufAttempt,
                                        int *piLengthOut, char sReason[]); // write the seven independently filtered pass streams end to end into the caller's buffer
static void Png_GatherAdam7Pass(const IMG_strctBuffer *imgIn, int iPass,
                                int iPassWidth, int iPassHeight,
                                IMG_strctBuffer *imgPassIo);  // copy one sparse pass into the caller's dense pass buffer
static int Png_PackScaleFor(int iBitDepth, int iColorType);   // select the inverse sample-widening divisor, leaving indices unchanged
static int Png_FilterStepFor(int iBitDepth, int iChannels);   // select the whole-pixel byte step, rounded up for sub-byte samples
static void Png_PackScanline(const IMG_strctBuffer *imgIn, int iRow, int iBitDepth,
                             int iSamplesPerRow, int iSampleScale,
                             IMG_strctBytes mbufRowIo); // pack one source row into the requested wire sample width
static void Png_FilterScanlineInto(const uint8_t arrSrc[], int iSrcOffset,
                                   const uint8_t arrPrev[], int iLineBytes,
                                   int iByteWidth, int iFilter,
                                   uint8_t arrDestIo[], int iDestOffset); // Applies one filter to one scanline, in the ENCODING direction.
static int64_t Png_ScanlineCost(const uint8_t arrData[], int iOffset,
                                int iLineBytes, int iFilter); // calculate the lodepng MINSUM residual cost
static void Png_SetReason(char sReason[], int iReasonSize,
                          const char *sFormat, ...); // write a refusal into the caller's reason buffer, if given, cut to fit
static void Png_PrefixReason(char sReason[], int iReasonSize,
                             const char *sPrefix); // prepend context in place without overlapping formatted output

/*-----------------------------------------------------------------------------*/
/* PNG_TryReadHeader:                                                          */
/*                                                                             */
/* Reads and validates a PNG's signature and IHDR chunk, without               */
/* decoding any pixels.                                                        */
/*                                                                             */
/* Cheap by construction: it touches the first 33 bytes of the file            */
/* and stops, without paying for a decode -- a caller wanting only the         */
/* dimensions reads them here.                                                 */
/*                                                                             */
/* Arguments:                                                                  */
/*     mbufData : the buffer holding the PNG file.  A null pointer is          */
/*                refused.                                                     */
/*     iOffset  : index of the file's first byte in it.                        */
/*     iLength  : bytes available from iOffset.                                */
/*     hdrOut   : receives the parsed header; usable only on TRUE.  A null     */
/*                pointer is refused.                                          */
/*     sReason  : receives "" on success, or why the file was refused.         */
/*                Truncating the text never changes the answer.                */
/*                                                                             */
/* Returns:                                                                    */
/*     int : TRUE when hdrOut holds a valid, self-consistent IHDR; FALSE       */
/*           for a refusal, hdrOut then cleared and not to be used.            */
/*-----------------------------------------------------------------------------*/

int PNG_TryReadHeader(IMG_strctBytes mbufData, int iOffset,
                      int iLength, PNGH_strctHeader *hdrOut,
                      char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    int iIhdrLength;
    char sTypeText[5];

    BYTER_strctReader brIn;
    uint8_t *pIhdr;
    uint32_t uLength;
    uint32_t uType;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    /* The reader cleared (its release is safe on a record never set up)   */
    /* and the IHDR pointer null, so the shared exit can release both      */
    /* whatever step fails.                                                */
    pIhdr = 0;
    BYTER_Release(&brIn);

    if (hdrOut == 0)
    {   /* No value record can receive a validated header. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: header output is null");
        goto PNG_TryReadHeader_error_cleanup;
    }

    /* Fail closed: no header unless the checks below all pass. */
    memset(hdrOut, 0, sizeof(*hdrOut));
    Png_SetReason(sReason, IMG_REASON_BYTES, "");

    if (pData == 0)
    {   /* Missing argument, not malformed image data. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: input buffer is null");
        goto PNG_TryReadHeader_error_cleanup;
    }

    if (!IMGDEC_TryValidateWindow(IMG_Bytes(pData, iDataLength), iOffset, iLength, sReason))
    {   /* The window itself is unusable; pass its reason up. */
        goto PNG_TryReadHeader_error_cleanup;
    }

    /* A reader over the window, offsets counting from its start. */
    if (!BYTER_Init(&brIn, IMG_Bytes(pData, iDataLength), iOffset, iLength))
    {   /* A guard: IMGDEC_TryValidateWindow has just accepted this window. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: reader window is invalid");
        goto PNG_TryReadHeader_error_cleanup;
    }

    if (!Png_TryReadSignature(&brIn, sReason))
    {   /* Not a PNG at all. */
        goto PNG_TryReadHeader_error_cleanup;
    }

    if (!PNG_TryReadChunkHeader(&brIn, &uLength, &uType, sReason))
    {   /* No chunk header where IHDR must be. */
        goto PNG_TryReadHeader_error_cleanup;
    }

    if (uType != PNG_TYPE_IHDR)
    {   /* The specification requires IHDR to be the very first         */
        /* chunk. A file that starts with anything else is malformed,   */
        /* not merely unusual.                                          */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: first chunk is %s, not IHDR", PNG_TypeToText(uType, sTypeText, (int)sizeof(sTypeText)));
        goto PNG_TryReadHeader_error_cleanup;
    }

    if (uLength != (uint32_t)PNG_IHDR_DATA_SIZE)
    {   /* IHDR is a fixed thirteen bytes; any other length means the   */
        /* file is damaged or was written by something confused.        */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: IHDR is %u bytes, not 13", (unsigned int)(uLength));
        goto PNG_TryReadHeader_error_cleanup;
    }

    if (!PNG_TryReadChunkBody(&brIn, IMG_Bytes(pData, iDataLength), iOffset, uLength, uType, &pIhdr, &iIhdrLength, sReason))
    {   /* Truncated, or the CRC did not match. */
        goto PNG_TryReadHeader_error_cleanup;
    }

    /* Parse and validate the thirteen bytes. */
    if (!Png_TryParseIhdr(pIhdr, hdrOut, sReason))
    {   /* The parsed value is not usable; its diagnostic is already set. */
        goto PNG_TryReadHeader_error_cleanup;
    }

    /* The IHDR copy is no longer needed: the header record holds values,   */
    /* not pointers into it.  Freed with the reader.                        */
    free(pIhdr);
    BYTER_Release(&brIn);

    /* TRUE: hdrOut holds the validated header. */
    return(TRUE);

    /* A refusal: the IHDR copy (if made) and the reader released. */
PNG_TryReadHeader_error_cleanup:
    free(pIhdr);
    BYTER_Release(&brIn);

    /* FALSE: refused; sReason says why. */
    return(FALSE);
}

/*-----------------------------------------------------------------------------*/
/* Png_TryReadSignature:                                                       */
/*                                                                             */
/* Consumes and checks the eight-byte signature.                               */
/*                                                                             */
/* Arguments:                                                                  */
/*     brIo    : reader positioned at the file's first byte; left positioned   */
/*               after the signature on success.                               */
/*     sReason : receives "" or what was wrong; truncating the text never      */
/*               changes the answer.                                           */
/*                                                                             */
/* Returns:                                                                    */
/*     int : TRUE when the signature is present and correct; FALSE when the    */
/*           window is too short or a byte is wrong, sReason naming which.     */
/*-----------------------------------------------------------------------------*/

static int Png_TryReadSignature(BYTER_strctReader *brIo, char sReason[])
{
    int iByte;
    int i;

    /* Stays "" unless a refusal below replaces it. */
    Png_SetReason(sReason, IMG_REASON_BYTES, "");

    for (i = 0; i < PNG_SIGNATURE_SIZE; i++)
    {   /* Compare byte by byte so the failure can name the position,   */
        /* which distinguishes "not a PNG" from "a PNG damaged in       */
        /* transit" -- byte 4 or 7 wrong suggests a line ending         */
        /* conversion, on the file header's account of those bytes.     */
        if (!BYTER_TryReadU8(brIo, &iByte))
        {   /* Fewer than eight bytes in the whole window. */
            Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: file is too short to hold a signature");
            return(FALSE);
        }

        if (iByte != (int)PNG_arrSignature[i])
        {   /* Wrong byte; say which, for the reason above. */
            Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: signature byte %d is 0x%02X, expected 0x%02X", i, (unsigned int)(iByte), (unsigned int)(PNG_arrSignature[i]));
            return(FALSE);
        }
    }

    /* All eight bytes matched. */
    return(TRUE);
}

/*-----------------------------------------------------------------------------*/
/* PNG_TryReadChunkHeader:                                                     */
/*                                                                             */
/* Reads a chunk's length and type -- the eight bytes that precede             */
/* its data.                                                                   */
/*                                                                             */
/* THE LENGTH IS RANGE-CHECKED HERE rather than at the point of use.           */
/* The field is an unsigned 32-bit value and the specification caps            */
/* it at 2^31 - 1, but a corrupt file can hold 0xFFFFFFFF. Read into           */
/* an int that becomes -1, and every later "is it too big" test                */
/* passes. Keeping it unsigned to the check, and refusing anything             */
/* above the cap, is what stops that.                                          */
/*                                                                             */
/* Arguments:                                                                  */
/*     brIo        : reader positioned at the chunk's first byte.              */
/*     puLengthOut : receives the DATA length, excluding type and CRC.  A      */
/*                   null pointer is refused.                                  */
/*     puTypeOut   : receives the type as four packed ASCII bytes.  A null     */
/*                   pointer is refused.                                       */
/*     sReason     : receives "" or what was wrong; truncating the text        */
/*                   never changes the answer.                                 */
/*                                                                             */
/* Returns:                                                                    */
/*     int : TRUE when a plausible chunk header was read; FALSE for a          */
/*           refusal, the outputs then holding whatever was read so far        */
/*           and not to be used.                                               */
/*-----------------------------------------------------------------------------*/

int PNG_TryReadChunkHeader(BYTER_strctReader *brIo, uint32_t *puLengthOut,
                           uint32_t *puTypeOut, char sReason[])
{
    if (puLengthOut == 0 || puTypeOut == 0)
    {   /* Both scalar outputs are required to describe one chunk header. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: chunk header output is null");
        return(FALSE);
    }

    /* Nothing read and no reason, until something below says otherwise. */
    (*puLengthOut) = 0u;
    (*puTypeOut) = 0u;
    Png_SetReason(sReason, IMG_REASON_BYTES, "");

    if (!BYTER_TryReadU32BE(brIo, &(*puLengthOut)))
    {   /* Fewer than four bytes left; there is no chunk here. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: truncated before a chunk length");
        return(FALSE);
    }

    if ((*puLengthOut) > 0x7FFFFFFFu)
    {   /* Beyond the specification's own cap, and beyond anything an   */
        /* int index could address. Refuse before it is narrowed.       */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: chunk length %u exceeds the 2^31-1 maximum", (unsigned int)((*puLengthOut)));
        return(FALSE);
    }

    if (!BYTER_TryReadU32BE(brIo, &(*puTypeOut)))
    {   /* Length present but no type after it. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: truncated before a chunk type");
        return(FALSE);
    }

    /* Length and type both read; the caller decides what to do next. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* PNG_TryReadChunkBody:                                                      */
/*                                                                            */
/* Reads a chunk's data into a new array of its own and verifies its          */
/* CRC, having already consumed the length and type.  The allocating          */
/* form, kept for its callers: it makes the array, after checking the         */
/* file really holds that much data (so a damaged length cannot make          */
/* it allocate for bytes that are not there), and lets                        */
/* PNG_TryReadChunkBodyInto -- the one implementation -- fill it.             */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo            : reader positioned at the chunk's data.               */
/*     mbufData        : the file's buffer, the one the reader's window lies  */
/*                       in, for the CRC.  A null pointer is refused.         */
/*     iOffset         : where the reader's window starts in mbufData.        */
/*     uLength         : the data length from the chunk header.               */
/*     uType           : the chunk type from the chunk header.                */
/*     ppBodyOut       : receives the new array, null on failure.  A null     */
/*                       pointer is refused.                                  */
/*     piBodyLengthOut : receives the data length, 0 on failure.  A null      */
/*                       pointer is refused.                                  */
/*     sReason         : receives "" or why the chunk was refused.            */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE hands over the CRC-verified bytes, the caller freeing       */
/*           them; an empty chunk still gets a one-byte array with a length   */
/*           of 0.  FALSE frees the array; a CRC failure leaves the reader    */
/*           past the chunk.                                                  */
/*----------------------------------------------------------------------------*/

int PNG_TryReadChunkBody(BYTER_strctReader *brIo, IMG_strctBytes mbufData, int iOffset, uint32_t uLength,
                         uint32_t uType, uint8_t **ppBodyOut, int *piBodyLengthOut,
                         char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    uint8_t *pBody;
    char sTypeText[5];
    int iAllocation;
    int iPosition;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    /* The new array stays this function's until the CRC check passes. */
    pBody = 0;
    Png_SetReason(sReason, IMG_REASON_BYTES, "");

    if (ppBodyOut == 0 || piBodyLengthOut == 0)
    {   /* Both outputs are needed: the bytes and their length. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: chunk body output is null");
        return(FALSE);
    }

    /* Fail closed: no body unless the CRC below matches. */
    *ppBodyOut = 0;
    *piBodyLengthOut = 0;

    /* The window and the reader's position checked before anything is   */
    /* allocated or read.                                                */
    iPosition = BYTER_Position(brIo);
    if (brIo == 0 || pData == 0 || iDataLength < 0 || iOffset < 0 ||
        iOffset > iDataLength || iPosition < 0 ||
        iPosition > iDataLength - iOffset)
    {   /* No safe underlying byte position can be formed. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: invalid chunk body extent");
        return(FALSE);
    }

    if ((int64_t)uLength > (int64_t)BYTER_Remaining(brIo))
    {   /* The chunk claims more data than the file holds: refused   */
        /* before anything is allocated for it.                      */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "PNG: %s chunk claims %u bytes but the file is shorter",
                      PNG_TypeToText(uType, sTypeText, (int)sizeof(sTypeText)),
                      (unsigned int)uLength);
        return(FALSE);
    }

    /* The data's own array.  It is sized by the chunk's length, so no       */
    /* memory for it is answered false with the size, as the Try promises.   */
    /* An empty chunk still gets one byte, so a TRUE answer always hands     */
    /* back a pointer to free.                                               */
    iAllocation = (int)uLength;
    if (iAllocation == 0)
    {   /* An empty chunk: one byte allocated, the length reported still 0. */
        iAllocation = 1;
    }

    /* The cover owns this zero-filled storage through any later CRC refusal. */
    pBody = calloc((size_t)iAllocation, sizeof(uint8_t));
    if (pBody == 0)
    {   /* No memory for the copy: refused, saying how large. */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "PNG: no memory for a %u-byte %s chunk",
                      (unsigned int)uLength,
                      PNG_TypeToText(uType, sTypeText, (int)sizeof(sTypeText)));
        return(FALSE);
    }

    if (!PNG_TryReadChunkBodyInto(brIo, IMG_Bytes(pData, iDataLength), iOffset,
                                  uLength, uType, IMG_Bytes(pBody, (int)uLength), 0,
                                  sReason))
    {   /* Truncated before the CRC, or the CRC did not match. */
        goto PNG_TryReadChunkBody_error_cleanup;
    }

    /* Handed back only now that the checksum has passed. */
    *ppBodyOut = pBody;
    *piBodyLengthOut = (int)uLength;

    /* Data read and verified against its own checksum. */
    return(TRUE);

    /* A refusal from the Into form: the array is still this function's,   */
    /* and is freed.                                                       */
PNG_TryReadChunkBody_error_cleanup:
    free(pBody);

    /* FALSE: no unverified bytes are handed back. */
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* PNG_TryReadChunkBodyInto:                                                  */
/*                                                                            */
/* Reads a chunk's data into a buffer the caller passes in and                */
/* verifies its CRC, having already consumed the length and type --           */
/* or, given no buffer, only verifies it and steps past it, which is          */
/* how a walk counts a stream's size before the buffer for it exists.         */
/* It allocates nothing for the data: the CRC is taken over the bytes         */
/* where they lie in the file.                                                */
/*                                                                            */
/* THE CRC COVERS THE TYPE AND THE DATA, NOT THE LENGTH. That is the          */
/* detail worth stating, because the length sits immediately before           */
/* the type and including it produces a checksum that is wrong for            */
/* every chunk in every file -- a mistake that fails loudly and               */
/* immediately, which is the good kind, but only if you know to look          */
/* for it.                                                                    */
/*                                                                            */
/* The type bytes are re-derived from the packed value rather than            */
/* re-read, so the reader never has to seek backwards.                        */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo       : reader positioned at the chunk's data.                    */
/*     mbufData   : the file's buffer, the one the reader's window lies in,   */
/*                  for the CRC.  A null pointer is refused.                  */
/*     iOffset    : where the reader's window starts in mbufData.             */
/*     uLength    : the data length from the chunk header.                    */
/*     uType      : the chunk type from the chunk header.                     */
/*     mbufOut    : the caller's buffer, or a null pointer to verify and      */
/*                  step past the data without copying it.                    */
/*     iOutOffset : where the data goes in mbufOut; ignored when its pointer  */
/*                  is null.                                                  */
/*     sReason    : receives "" or why the chunk was refused; it must not     */
/*                  overlap the input or the output.                          */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when data was read or skipped and its CRC matched.          */
/*           FALSE can leave copied bytes and a partially advanced reader.    */
/*           No buffer is allocated or transferred, even on failure.          */
/*----------------------------------------------------------------------------*/

int PNG_TryReadChunkBodyInto(BYTER_strctReader *brIo, IMG_strctBytes mbufData, int iOffset, uint32_t uLength,
                             uint32_t uType, IMG_strctBytes mbufOut,
                             int iOutOffset, char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    uint8_t *pOut;
    int iOutLength;
    uint8_t arrTypeBytes[4];
    char sTypeText[5];
    uint32_t uStoredCrc;
    uint32_t uActualCrc;
    uint32_t uRunning;
    int iPosition;
    int iDataStart;
    int bRead;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;
    pOut = mbufOut.IMGBY_pData;
    iOutLength = mbufOut.IMGBY_iCount;

    /* Clear until something below is wrong. */
    Png_SetReason(sReason, IMG_REASON_BYTES, "");

    if (pOut != 0 && (iOutLength < 0 || iOutOffset < 0 ||
        iOutOffset > iOutLength || uLength > (uint32_t)(iOutLength - iOutOffset)))
    {   /* The data would run past the caller's buffer: refused,   */
        /* nothing read.                                           */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "PNG: a %u-byte %s chunk does not fit the buffer at offset %d",
                      (unsigned int)uLength,
                      PNG_TypeToText(uType, sTypeText, (int)sizeof(sTypeText)),
                      iOutOffset);
        return(FALSE);
    }

    /* The window and the reader's position checked before the reader     */
    /* moves.  The caller's stated lengths are trusted: C cannot see an   */
    /* allocation's real size.                                            */
    iPosition = BYTER_Position(brIo);
    if (brIo == 0 || pData == 0 || iDataLength < 0 || iOffset < 0 ||
        iOffset > iDataLength || iPosition < 0 ||
        iPosition > iDataLength - iOffset || uLength > (uint32_t)INT_MAX)
    {   /* No safe absolute CRC position can be formed from this input. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: invalid chunk body extent");
        return(FALSE);
    }

    /* Where the data begins in the underlying array, for the CRC. */
    iDataStart = iOffset + iPosition;

    if (pOut == 0)
    {   /* Verify only: the reader steps past the data, which the   */
        /* CRC below reads where it lies.                           */
        bRead = BYTER_TrySkip(brIo, (int)uLength);
    }
    else
    {   /* The data copied into the caller's buffer. */
        bRead = BYTER_TryReadInto(brIo, IMG_Bytes(pOut, iOutLength),
                                 iOutOffset, (int)uLength);
    }

    if (!bRead)
    {   /* The chunk claims more data than the file holds. */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "PNG: %s chunk claims %u bytes but the file is shorter",
                      PNG_TypeToText(uType, sTypeText, (int)sizeof(sTypeText)),
                      (unsigned int)uLength);
        return(FALSE);
    }

    if (!BYTER_TryReadU32BE(brIo, &uStoredCrc))
    {   /* Data present but the four CRC bytes are missing. */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "PNG: truncated before the %s chunk CRC",
                      PNG_TypeToText(uType, sTypeText, (int)sizeof(sTypeText)));
        return(FALSE);
    }

    /* Rebuild the four type bytes from the packed value. */
    arrTypeBytes[0] = (uint8_t)((uType >> 24) & UINT32_C(0xFF));
    arrTypeBytes[1] = (uint8_t)((uType >> 16) & UINT32_C(0xFF));
    arrTypeBytes[2] = (uint8_t)((uType >> 8) & UINT32_C(0xFF));
    arrTypeBytes[3] = (uint8_t)(uType & UINT32_C(0xFF));

    /* The CRC is taken over the data where it lies in the file, after the   */
    /* copy, so no separate copy is checksummed.  An output buffer that      */
    /* overlapped the file's data would change those bytes first (the        */
    /* reader copies with memmove), so the caller keeps the two apart.       */
    /* Type first, then data, in one running CRC: exactly the case the       */
    /* CRC32 module's incremental form was built for.                        */
    uRunning = CRC32_Begin();
    if (!CRC32_Update(uRunning, IMG_Bytes(arrTypeBytes, (int)sizeof(arrTypeBytes)),
                      0, (int)sizeof(arrTypeBytes), &uRunning) ||
        !CRC32_Update(uRunning, IMG_Bytes(pData, iDataLength), iDataStart,
                      (int)uLength, &uRunning))
    {   /* CRC32_Update refuses a span outside its buffer; the reader has   */
        /* just read this data, so this is a guard.                         */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: invalid chunk CRC extent");
        return(FALSE);
    }

    /* Finish the single CRC only after both checked spans contributed. */
    uActualCrc = CRC32_Finish(uRunning);

    if (uActualCrc != uStoredCrc)
    {   /* The chunk is damaged. Refusing is the whole point of the     */
        /* CRC being there; accepting it would mean decoding data the   */
        /* file itself says is wrong.                                   */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "PNG: %s chunk CRC is %08X but the data gives %08X",
                      PNG_TypeToText(uType, sTypeText, (int)sizeof(sTypeText)),
                      (unsigned int)uStoredCrc, (unsigned int)uActualCrc);
        return(FALSE);
    }

    /* Data read (or stepped over) and verified against its own checksum. */
    return(TRUE);
}

/*-----------------------------------------------------------------------------*/
/* PNG_TrySkipChunkBody:                                                       */
/*                                                                             */
/* Steps over a chunk's data and CRC without reading or verifying              */
/* either, for ancillary chunks this decoder does not use.                     */
/*                                                                             */
/* THE CRC IS DELIBERATELY NOT CHECKED HERE. A damaged comment or              */
/* timestamp chunk says nothing about whether the PIXELS are sound,            */
/* and refusing a whole image because its tEXt chunk was corrupted in          */
/* transit would throw away a picture that is sound.                           */
/* The chunks that matter -- IHDR, PLTE, IDAT, tRNS -- are all checked by      */
/* PNG_TryReadChunkBodyInto: IDAT copied straight into the caller's buffer,    */
/* PLTE and tRNS verified in place with no copy, and IHDR through the          */
/* allocating PNG_TryReadChunkBody.                                            */
/*                                                                             */
/* Arguments:                                                                  */
/*     brIo    : reader positioned at the chunk's data.                        */
/*     uLength : the data length from the chunk header.                        */
/*     uType   : the chunk type, for the failure text.                         */
/*     sReason : receives "" or what was wrong; truncating the text never      */
/*               changes the answer.                                           */
/*                                                                             */
/* Returns:                                                                    */
/*     int : TRUE when the data and CRC were stepped over; FALSE when the      */
/*           file ends first or the length is past an int.                     */
/*-----------------------------------------------------------------------------*/

int PNG_TrySkipChunkBody(BYTER_strctReader *brIo, uint32_t uLength,
                         uint32_t uType, char sReason[])
{
    char sTypeText[5];

    if (uLength > (uint32_t)INT_MAX)
    {   /* A length past an int: the reader counts in ints and cannot     */
        /* step that far.  PNG_TryReadChunkHeader refuses such a length   */
        /* first, so this guards a direct caller; the refusal text is     */
        /* kept word for word, for the callers that match it.             */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: chunk length exceeds the native reader range");
        return(FALSE);
    }

    /* Stays "" unless a refusal below replaces it. */
    Png_SetReason(sReason, IMG_REASON_BYTES, "");

    if (!BYTER_TrySkip(brIo, (int)uLength))
    {   /* The chunk claims more data than the file holds. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: %s chunk claims %u bytes but the file is shorter", PNG_TypeToText(uType, sTypeText, (int)sizeof(sTypeText)), (unsigned int)(uLength));
        return(FALSE);
    }

    if (!BYTER_TrySkip(brIo, 4))
    {   /* Data skipped but the CRC bytes are missing. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: truncated before the %s chunk CRC", PNG_TypeToText(uType, sTypeText, (int)sizeof(sTypeText)));
        return(FALSE);
    }

    /* Positioned at the next chunk's length field. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* PNG_IsAncillary:                                                           */
/*                                                                            */
/* Whether a chunk type may be ignored by a decoder that does not             */
/* understand it.                                                             */
/*                                                                            */
/* The answer is one bit: bit 5 of the type's FIRST byte, which is            */
/* the difference between an upper-case and a lower-case ASCII                */
/* letter. Lower case means ancillary. The specification encodes              */
/* three more properties in the other bytes' case bits -- private,            */
/* reserved, and safe-to-copy -- none of which a decoder needs.               */
/*                                                                            */
/* Arguments:                                                                 */
/*     uType : the packed four-byte chunk type.                               */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when ancillary and skippable; FALSE when critical.          */
/*----------------------------------------------------------------------------*/

int PNG_IsAncillary(uint32_t uType)
{
    /* Set bit means lower case means ancillary. */
    return((uType & PNG_ANCILLARY_BIT) != 0u);
}

/*-----------------------------------------------------------------------------*/
/* Png_TryParseIhdr:                                                           */
/*                                                                             */
/* Turns IHDR's thirteen bytes into a validated PNGH_strctHeader.              */
/*                                                                             */
/* THE DEPTH AND COLOR TYPE ARE NOT INDEPENDENT, and that is the               */
/* validation worth doing properly. Each color type permits only               */
/* certain depths:                                                             */
/*                                                                             */
/*   0  grayscale         1, 2, 4, 8, 16                                       */
/*   2  truecolor               8, 16                                          */
/*   3  palette          1, 2, 4, 8                                            */
/*   4  gray + alpha           8, 16                                           */
/*   6  truecolor+alpha        8, 16                                           */
/*                                                                             */
/* The PNG depth/color-type table forbids 16-bit palette indices and           */
/* 1-bit truecolor samples. Depth is per SAMPLE; these are format rules,       */
/* not physical packing limits. Accepting either would put the scanline        */
/* arithmetic into a state no later stage is written for.                      */
/*                                                                             */
/* Arguments:                                                                  */
/*     arrIhdr : IHDR's thirteen data bytes.                                   */
/*     hdrOut  : receives the parsed header; usable only on TRUE.              */
/*     sReason : receives "" or which field was refused; truncating the text   */
/*               never changes the answer.                                     */
/*                                                                             */
/* Returns:                                                                    */
/*     int : TRUE when every field is valid and consistent; FALSE for a        */
/*           refusal, hdrOut then cleared.                                     */
/*-----------------------------------------------------------------------------*/

static int Png_TryParseIhdr(const uint8_t arrIhdr[], PNGH_strctHeader *hdrOut,
                            char sReason[])
{
    PNGH_strctHeader hdrNew;
    uint32_t uWidth;
    uint32_t uHeight;
    int iBitDepth;
    int iColorType;
    int iCompression;
    int iFilter;
    int iInterlace;

    /* Fail closed: no header unless every field below passes. */
    memset(hdrOut, 0, sizeof(*hdrOut));
    Png_SetReason(sReason, IMG_REASON_BYTES, "");

    /* The two sizes, big-endian and unsigned until the range test. */
    uWidth = ((uint32_t)arrIhdr[0] << 24) | ((uint32_t)arrIhdr[1] << 16) |
             ((uint32_t)arrIhdr[2] << 8) | (uint32_t)arrIhdr[3];

    uHeight = ((uint32_t)arrIhdr[4] << 24) | ((uint32_t)arrIhdr[5] << 16) |
              ((uint32_t)arrIhdr[6] << 8) | (uint32_t)arrIhdr[7];

    /* The five one-byte fields, in the specification's order. */
    iBitDepth    = (int)arrIhdr[8];
    iColorType   = (int)arrIhdr[9];
    iCompression = (int)arrIhdr[10];
    iFilter      = (int)arrIhdr[11];
    iInterlace   = (int)arrIhdr[12];

    if (uWidth == 0u || uHeight == 0u)
    {   /* The specification forbids a zero dimension outright. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: IHDR declares %ux%u", (unsigned int)(uWidth), (unsigned int)(uHeight));
        return(FALSE);
    }

    if (uWidth > (uint32_t)IMG_MAX_DIMENSION ||
        uHeight > (uint32_t)IMG_MAX_DIMENSION)
    {   /* Beyond what this library will allocate; treat as corruption. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: %ux%u exceeds the maximum dimension", (unsigned int)(uWidth), (unsigned int)(uHeight));
        return(FALSE);
    }

    if (iBitDepth != 1 && iBitDepth != 2 && iBitDepth != 4 &&
        iBitDepth != 8 && iBitDepth != 16)
    {   /* Only these five depths exist. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: bit depth %d is not 1, 2, 4, 8 or 16", iBitDepth);
        return(FALSE);
    }

    if (iColorType != PNG_COLOR_GRAY && iColorType != PNG_COLOR_RGB &&
        iColorType != PNG_COLOR_PALETTE && iColorType != PNG_COLOR_GRAY_ALPHA &&
        iColorType != PNG_COLOR_RGBA)
    {   /* 1 and 5 are the gaps in the bit-field encoding; see the   */
        /* constants above.                                          */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: color type %d is not 0, 2, 3, 4 or 6", iColorType);
        return(FALSE);
    }

    if (!Png_IsDepthValidForColorType(iBitDepth, iColorType))
    {   /* A legal depth and a legal color type that cannot go   */
        /* together; the table is in this function's header.     */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: bit depth %d is not allowed with color type %d", iBitDepth, iColorType);
        return(FALSE);
    }

    if (iCompression != 0)
    {   /* Deflate is the only method the format has ever defined. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: compression method %d is not 0", iCompression);
        return(FALSE);
    }

    if (iFilter != 0)
    {   /* Likewise the only filter method defined. Note this is the   */
        /* filter METHOD, not the per-scanline filter TYPE -- method   */
        /* 0 is what says each scanline carries one of five filter     */
        /* type bytes, which the unfilter stage implements.            */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: filter method %d is not 0", iFilter);
        return(FALSE);
    }

    if (iInterlace != PNG_INTERLACE_NONE && iInterlace != PNG_INTERLACE_ADAM7)
    {   /* Only none and Adam7 exist. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: interlace method %d is not 0 or 1", iInterlace);
        return(FALSE);
    }

    /* Every test passed: the fields, and the derived three.      */
    /* Every field of the local header value is assigned below.   */
    hdrNew.PNGH_iWidth           = (int)uWidth;
    hdrNew.PNGH_iHeight          = (int)uHeight;
    hdrNew.PNGH_iBitDepth        = iBitDepth;
    hdrNew.PNGH_iColorType       = iColorType;
    hdrNew.PNGH_iInterlace       = iInterlace;
    hdrNew.PNGH_iSamplesPerPixel = PNG_SamplesForColorType(iColorType);
    hdrNew.PNGH_bIsPalettised    = (iColorType == PNG_COLOR_PALETTE);
    hdrNew.PNGH_bHasAlpha        = (iColorType == PNG_COLOR_GRAY_ALPHA ||
                                    iColorType == PNG_COLOR_RGBA);

    /* Handed back only now that it is complete. */
    *hdrOut = hdrNew;

    /* Every field valid, and the derived values filled in. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Png_IsDepthValidForColorType:                                              */
/*                                                                            */
/* Whether a bit depth is permitted with a color type. The table is           */
/* written out in Png_TryParseIhdr's header.                                  */
/*                                                                            */
/* Arguments:                                                                 */
/*     iBitDepth   : 1, 2, 4, 8 or 16.                                        */
/*     iColorType  : 0, 2, 3, 4 or 6.                                         */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the depth/type combination is legal; FALSE otherwise.  */
/*----------------------------------------------------------------------------*/

static int Png_IsDepthValidForColorType(int iBitDepth, int iColorType)
{
    if (iColorType == PNG_COLOR_GRAY)
    {   /* Grayscale is the only type that permits every depth,       */
        /* because one channel can be packed as finely as you like.   */
        return(TRUE);
    }

    if (iColorType == PNG_COLOR_PALETTE)
    {   /* PNG permits palette indices only at depths 1, 2, 4 and 8.       */
        /* The entry's channel width does not determine its index width.   */
        return(iBitDepth == 1 || iBitDepth == 2 || iBitDepth == 4 || iBitDepth == 8);
    }

    /* Truecolor, gray+alpha and truecolor+alpha all carry two or   */
    /* more channels; PNG defines them only at depths 8 and 16.     */
    return(iBitDepth == 8 || iBitDepth == 16);
}

/*----------------------------------------------------------------------------*/
/* PNG_SamplesForColorType:                                                   */
/*                                                                            */
/* How many samples each pixel carries in the FILE, which is not the          */
/* same as how many channels the decoded image will have.                     */
/*                                                                            */
/* The distinction matters and is a standing source of confusion: a           */
/* palettised image has ONE sample per pixel in the file -- an index          */
/* -- and three or four channels after the palette is applied. This           */
/* function answers the file question, which is what the scanline             */
/* arithmetic needs.                                                          */
/*                                                                            */
/* Arguments:                                                                 */
/*     iColorType : 0, 2, 3, 4 or 6.                                          */
/*                                                                            */
/* Returns:                                                                   */
/*     int : samples per pixel in the file: 1, 2, 3 or 4 (1 for any other     */
/*           value, which IHDR validation has already refused).               */
/*----------------------------------------------------------------------------*/

int PNG_SamplesForColorType(int iColorType)
{
    if (iColorType == PNG_COLOR_RGB)
    {   /* Red, green, blue. */
        return(3);
    }

    if (iColorType == PNG_COLOR_GRAY_ALPHA)
    {   /* Grey and alpha. */
        return(2);
    }

    if (iColorType == PNG_COLOR_RGBA)
    {   /* Red, green, blue, alpha. */
        return(4);
    }

    /* Grayscale and palette both store a single sample per pixel --   */
    /* a grey level in one case, an index in the other.                */
    return(1);
}

/*-----------------------------------------------------------------------------*/
/* PNG_TypeToText:                                                             */
/*                                                                             */
/* Renders a packed chunk type as its four ASCII characters, for               */
/* failure messages.                                                           */
/*                                                                             */
/* Non-printable bytes become a dot rather than being emitted raw, so          */
/* a corrupt type in a log line cannot carry control characters into           */
/* whatever reads it.                                                          */
/*                                                                             */
/* Arguments:                                                                  */
/*     uType     : the packed four-byte chunk type.                            */
/*     sTextOut  : the caller's text buffer, or null for no output.            */
/*     iTextSize : its size including the NUL; five bytes hold the whole       */
/*                 rendering.                                                  */
/*                                                                             */
/* Returns:                                                                    */
/*     char * : sTextOut itself, terminated within its size; null when no      */
/*              buffer is given or its size is below 1.                        */
/*-----------------------------------------------------------------------------*/

char *PNG_TypeToText(uint32_t uType, char sTextOut[], int iTextSize)
{
    int iByte;
    int i;

    if (sTextOut == 0 || iTextSize < 1)
    {   /* No buffer to write into: nothing written, and null comes back. */
        return(0);
    }

    /* One character per byte of the packed type. */
    for (i = 0; i < 4 && i < iTextSize - 1; i++)
    {   /* Most significant byte is the first character. */
        iByte = (int)((uType >> (24 - (i * 8))) & 0xFFu);

        if (iByte < 0x20 || iByte > 0x7E)
        {   /* Not printable ASCII; show a placeholder instead. */
            sTextOut[i] = '.';
        }
        else
        {   /* An ordinary printable character. */
            sTextOut[i] = (char)iByte;
        }
    }

    /* The NUL after the last character written, whatever the buffer's size. */
    sTextOut[i] = '\0';

    /* sTextOut, holding up to four characters -- all four when its size is   */
    /* at least five.                                                         */
    return(sTextOut);
}

/*-----------------------------------------------------------------------------*/
/* PNG_TryWalkChunks:                                                          */
/*                                                                             */
/* Walks a whole PNG's chunk sequence, verifying its structure                 */
/* without decoding pixels: IHDR first, IEND last, every critical              */
/* chunk recognised, every ancillary chunk skipped but a tRNS, which this      */
/* decoder knows and so reads and CRC-checks.                                  */
/*                                                                             */
/* NOTHING IN THIS LIBRARY CALLS THIS: it is a public entry point              */
/* answering "is this file structurally sound" for a fraction of the           */
/* cost of a decode. The decoder has its own walk of the same shape,           */
/* Png_TryGatherChunksInto, which reads the bodies it cares about              */
/* instead of counting them.                                                   */
/*                                                                             */
/* AN UNRECOGNISED CRITICAL CHUNK IS FATAL: an ancillary chunk a               */
/* decoder skips cannot change the pixels, and a critical chunk it             */
/* does not know might.                                                        */
/*                                                                             */
/* THE CHUNK ORDERING TABLE IS TESTED FOR WHAT A DECODE TURNS ON: the          */
/* IDATs consecutive, and PLTE and tRNS before the first of them.  It          */
/* is not a full conformance test of every ancillary chunk's place.            */
/* The decoder's own walk, Png_TryGatherChunksInto, refuses a tRNS             */
/* after the first IDAT too, but neither a broken run of IDATs nor a           */
/* late PLTE (what stb does with them is not established here).                */
/* The walk does not apply the decoder's palette/transparency scope checks;    */
/* success here is not a complete PNG conformance verdict.                     */
/*                                                                             */
/* Arguments:                                                                  */
/*     mbufData       : the buffer holding the PNG file.  A null pointer is    */
/*                      refused.                                               */
/*     iOffset        : index of the file's first byte in it.                  */
/*     iLength        : bytes available from iOffset.                          */
/*     hdrOut         : receives the parsed header; usable only on TRUE.  A    */
/*                      null pointer is refused.                               */
/*     piIdatCountOut : receives how many IDAT chunks were found.  A null      */
/*                      pointer is refused.                                    */
/*     plIdatBytesOut : receives their total data length.  A null pointer is   */
/*                      refused.                                               */
/*     sReason        : receives "" or the first structural problem;           */
/*                      truncating the text never changes the answer.          */
/*                                                                             */
/* Returns:                                                                    */
/*     int : TRUE when this walk's checks pass; FALSE for a refusal, the       */
/*           outputs then not to be used.                                      */
/*-----------------------------------------------------------------------------*/

int PNG_TryWalkChunks(IMG_strctBytes mbufData, int iOffset,
                      int iLength, PNGH_strctHeader *hdrOut,
                      int *piIdatCountOut, int64_t *plIdatBytesOut,
                      char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    int iBodyLength;
    char sTypeText[5];

    BYTER_strctReader brIn;
    uint8_t *pBody;
    uint32_t uLength;
    uint32_t uType;
    int bSeenIhdr;
    int bSeenIend;
    int bSeenIdat;
    int bIdatEnded;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    /* pBody holds the current chunk's copy, freed after each chunk; the   */
    /* reader cleared (its release is safe on a record never set up), so   */
    /* the shared exit can release both.                                   */
    pBody = 0;
    BYTER_Release(&brIn);

    if (hdrOut == 0 || piIdatCountOut == 0 || plIdatBytesOut == 0)
    {   /* The inspection result requires all three value destinations. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: chunk walk output is null");
        goto PNG_TryWalkChunks_error_cleanup;
    }

    /* Seed the inspection outputs. A later failure can leave the parsed    */
    /* header and accumulated counts; only TRUE reports a completed walk.   */
    memset(hdrOut, 0, sizeof(*hdrOut));
    (*piIdatCountOut) = 0;
    (*plIdatBytesOut) = 0;
    Png_SetReason(sReason, IMG_REASON_BYTES, "");

    if (pData == 0)
    {   /* Missing argument, not malformed image data. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: input buffer is null");
        goto PNG_TryWalkChunks_error_cleanup;
    }

    if (!IMGDEC_TryValidateWindow(IMG_Bytes(pData, iDataLength), iOffset, iLength, sReason))
    {   /* The window itself is unusable. */
        goto PNG_TryWalkChunks_error_cleanup;
    }

    /* A reader over the window, offsets counting from its start. */
    if (!BYTER_Init(&brIn, IMG_Bytes(pData, iDataLength), iOffset, iLength))
    {   /* IMGDEC_TryValidateWindow passed this window above, so this is   */
        /* a guard.                                                        */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: reader window is invalid");
        goto PNG_TryWalkChunks_error_cleanup;
    }

    if (!Png_TryReadSignature(&brIn, sReason))
    {   /* Not a PNG at all. */
        goto PNG_TryWalkChunks_error_cleanup;
    }

    /* None of the three chunks the rules below turn on is seen yet,   */
    /* and no chunk has yet ended a run of IDATs.                      */
    bSeenIhdr  = FALSE;
    bSeenIend  = FALSE;
    bSeenIdat  = FALSE;
    bIdatEnded = FALSE;

    while (!bSeenIend)
    {   /* One chunk per iteration, until IEND or a failure. */
        if (BYTER_Remaining(&brIn) < 1)
        {   /* Ran out before IEND, so the file is truncated. A PNG   */
            /* without its end marker is incomplete by definition.    */
            Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: file ended without an IEND chunk");
            goto PNG_TryWalkChunks_error_cleanup;
        }

        if (!PNG_TryReadChunkHeader(&brIn, &uLength, &uType, sReason))
        {   /* Malformed chunk header; the reader says how. */
            goto PNG_TryWalkChunks_error_cleanup;
        }

        if (!bSeenIhdr && uType != PNG_TYPE_IHDR)
        {   /* IHDR must come first. */
            Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: first chunk is %s, not IHDR", PNG_TypeToText(uType, sTypeText, (int)sizeof(sTypeText)));
            goto PNG_TryWalkChunks_error_cleanup;
        }

        if (uType == PNG_TYPE_IHDR)
        {   /* The image header. Exactly one, and it must be first. */
            if (bSeenIhdr)
            {   /* A second IHDR is malformed. */
                Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: more than one IHDR chunk");
                goto PNG_TryWalkChunks_error_cleanup;
            }

            if (uLength != (uint32_t)PNG_IHDR_DATA_SIZE)
            {   /* Fixed length; anything else is damage. */
                Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: IHDR is %u bytes, not 13", (unsigned int)(uLength));
                goto PNG_TryWalkChunks_error_cleanup;
            }

            if (!PNG_TryReadChunkBody(&brIn, IMG_Bytes(pData, iDataLength), iOffset, uLength, uType, &pBody, &iBodyLength, sReason))
            {   /* Truncated or CRC mismatch. */
                goto PNG_TryWalkChunks_error_cleanup;
            }

            if (!Png_TryParseIhdr(pBody, hdrOut, sReason))
            {   /* A field was invalid; the parser says which. */
                goto PNG_TryWalkChunks_error_cleanup;
            }

            /* Only a validated IHDR enables interpretation of later chunks. */
            bSeenIhdr = TRUE;
        }
        else if (uType == PNG_TYPE_IEND)
        {   /* The end marker. Its data length must be zero. */
            if (uLength != 0u)
            {   /* IEND carries no data. */
                Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: IEND carries %u bytes of data", (unsigned int)(uLength));
                goto PNG_TryWalkChunks_error_cleanup;
            }

            if (!PNG_TryReadChunkBody(&brIn, IMG_Bytes(pData, iDataLength), iOffset, uLength, uType, &pBody, &iBodyLength, sReason))
            {   /* Even an empty chunk has a CRC to verify. */
                goto PNG_TryWalkChunks_error_cleanup;
            }

            /* The verified empty IEND terminates this chunk walk. */
            bSeenIend = TRUE;
        }
        else if (uType == PNG_TYPE_IDAT)
        {   /* Pixel data. This walk counts and measures it rather   */
            /* than decompressing it; the decoder inflates.          */
            if (bIdatEnded)
            {   /* Another chunk came between this IDAT and the last:    */
                /* the specification's ordering table has the IDATs      */
                /* consecutive, so the file is not structurally sound.   */
                Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: an IDAT chunk follows other chunks after the image data; IDATs must be consecutive");
                goto PNG_TryWalkChunks_error_cleanup;
            }

            if (!PNG_TryReadChunkBody(&brIn, IMG_Bytes(pData, iDataLength), iOffset, uLength, uType, &pBody, &iBodyLength, sReason))
            {   /* Truncated or CRC mismatch. */
                goto PNG_TryWalkChunks_error_cleanup;
            }

            /* Count only complete IDAT bodies whose checksums passed. */
            (*piIdatCountOut) = (*piIdatCountOut) + 1;
            (*plIdatBytesOut) = (*plIdatBytesOut) + (int64_t)uLength;
            bSeenIdat = TRUE;
        }
        else if (uType == PNG_TYPE_PLTE || uType == PNG_TYPE_TRNS)
        {   /* Chunks this decoder KNOWS, so their bodies are read    */
            /* and their CRCs verified. A corrupt palette or          */
            /* transparency table is caught rather than passed on.    */
            /*                                                        */
            /* THIS TEST MUST COME BEFORE THE ANCILLARY TEST BELOW.   */
            /* tRNS begins with a LOWER-CASE letter, so               */
            /* PNG_IsAncillary says yes about it -- and that is       */
            /* correct: the ancillary bit answers "may a decoder      */
            /* that does NOT understand this chunk skip it?", and     */
            /* for tRNS the answer is yes. This decoder keeps it to   */
            /* preserve transparency, and with the two branches       */
            /* the other way round every tRNS chunk would fall into   */
            /* the skip path and never be CRC-checked.                */
            if (bSeenIdat)
            {   /* After the image data: the ordering table puts PLTE   */
                /* and tRNS before the first IDAT.                      */
                Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: a %s chunk follows the image data; it must precede the first IDAT", PNG_TypeToText(uType, sTypeText, (int)sizeof(sTypeText)));
                goto PNG_TryWalkChunks_error_cleanup;
            }

            /* The declared length is held to the specification's most    */
            /* BEFORE the body is copied, as the decoder walk holds it:   */
            /* a palette of 256 three-byte entries,                       */
            /* and a tRNS of one alpha per entry.  A longer chunk is      */
            /* damage, refused before a copy its length would size.       */
            if (uType == PNG_TYPE_PLTE && uLength > (uint32_t)(PNG_PALETTE_MAX_ENTRIES * PNG_PALETTE_ENTRY_BYTES))
            {   /* More than 256 entries can be: damage, not a palette. */
                Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: PLTE is %lu bytes, more than a palette can hold",
                              (unsigned long)uLength);
                goto PNG_TryWalkChunks_error_cleanup;
            }

            if (uType == PNG_TYPE_TRNS && uLength > (uint32_t)PNG_PALETTE_MAX_ENTRIES)
            {   /* More alphas than a palette has entries: damage. */
                Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: tRNS is %lu bytes, more than any tRNS holds",
                              (unsigned long)uLength);
                goto PNG_TryWalkChunks_error_cleanup;
            }

            /* The body copied and its CRC checked. */
            if (!PNG_TryReadChunkBody(&brIn, IMG_Bytes(pData, iDataLength), iOffset, uLength, uType, &pBody, &iBodyLength, sReason))
            {   /* Truncated or CRC mismatch. */
                goto PNG_TryWalkChunks_error_cleanup;
            }
        }
        else if (PNG_IsAncillary(uType))
        {   /* Something optional this decoder does not use -- a      */
            /* comment, a timestamp, a gamma value. Skip it without   */
            /* checking its CRC; see PNG_TrySkipChunkBody.            */
            if (!PNG_TrySkipChunkBody(&brIn, uLength, uType, sReason))
            {   /* The chunk runs past the end of the file. */
                goto PNG_TryWalkChunks_error_cleanup;
            }

            /* Once image data has been seen, any chunk here ends   */
            /* the run of IDATs: one after it is refused above.     */
            bIdatEnded = bSeenIdat;
        }
        else
        {   /* A CRITICAL chunk this decoder does not recognise, refused   */
            /* as the file header says: it may change how the pixels       */
            /* are to be read.                                             */
            Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: unrecognised critical chunk %s", PNG_TypeToText(uType, sTypeText, (int)sizeof(sTypeText)));
            goto PNG_TryWalkChunks_error_cleanup;
        }

        /* The chunk's copy (if one was made) freed before the next. */
        free(pBody);
        pBody = 0;
    }

    if (!bSeenIdat)
    {   /* A PNG with no pixel data at all is not a usable image. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: no IDAT chunk");
        goto PNG_TryWalkChunks_error_cleanup;
    }

    /* The reader released; no chunk copy is held at this point. */
    BYTER_Release(&brIn);

    /* Signature, IHDR, at least one IDAT, IEND, and every chunk   */
    /* between them either understood or safely skipped.           */
    return(TRUE);

    /* A refusal: the current chunk's copy and the reader released.  The   */
    /* outputs may hold a partial header and counts, as seeded above.      */
PNG_TryWalkChunks_error_cleanup:
    free(pBody);
    BYTER_Release(&brIn);

    /* FALSE: refused; sReason says why. */
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* PNG_TryDecode:                                                             */
/*                                                                            */
/* Decodes a PNG into a new IMG_strctBuffer.  The allocating form, kept       */
/* for every existing caller: PNG_TryMeasureDecode says how large each        */
/* buffer must be, this makes them -- the joined compressed stream,           */
/* the inflated stream, the staging array when the file needs one, and        */
/* the image (IMG_TryAllocate) -- and PNG_TryDecodeInto, the one              */
/* implementation, fills them.  The file is therefore walked twice,           */
/* each chunk's CRC checked both times; a caller decoding image after         */
/* image measures and keeps its own buffers instead.                          */
/*                                                                            */
/* EVERY ALLOCATION SIZED BY THE FILE ANSWERS OUT-OF-MEMORY FALSE with        */
/* its size: the buffers here and each interlace pass's samples.  The         */
/* reader and header are local values.  The palette and unfilter work         */
/* arrays' own failures are reported by the functions that make them.         */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData : the buffer holding the PNG file.  A null pointer is         */
/*                refused.                                                    */
/*     iOffset  : index of the file's first byte in it.                       */
/*     iLength  : bytes available from iOffset.                               */
/*     ppImgOut : receives the new picture, null on failure.  A null pointer  */
/*                is refused.                                                 */
/*     sReason  : receives "" or why the file was refused.                    */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE hands over the decoded picture, released with IMG_Release.  */
/*           FALSE leaves *ppImgOut null and frees everything made.           */
/*----------------------------------------------------------------------------*/

int PNG_TryDecode(IMG_strctBytes mbufData, int iOffset,
                  int iLength, IMG_strctBuffer **ppImgOut,
                  char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    IMG_strctBuffer *imgNew;
    uint8_t *pIdat;
    uint8_t *pRaw;
    uint8_t *pStage8;
    uint16_t *pStage16;
    int iWidth;
    int iHeight;
    int iChannels;
    int iBitsPerSample;
    int iIdatBytes;
    int iRawBytes;
    int iStageSamples;
    int iIdatAllocation;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    /* Every buffer is this function's until the finished picture is     */
    /* handed back; all start null, so the shared exit frees any made.   */
    imgNew = 0;
    pIdat = 0;
    pRaw = 0;
    pStage8 = 0;
    pStage16 = 0;
    Png_SetReason(sReason, IMG_REASON_BYTES, "");

    if (ppImgOut == 0)
    {   /* No slot to hand the picture back in: refused before anything   */
        /* is made.                                                       */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: image output is null");
        return(FALSE);
    }

    /* Fail closed: no image unless the decode below reaches its end. */
    *ppImgOut = 0;

    /* Every size the decode needs, from a walk that copies no IDAT bytes. */
    if (!PNG_TryMeasureDecode(IMG_Bytes(pData, iDataLength), iOffset, iLength,
                              &iWidth, &iHeight, &iChannels, &iBitsPerSample,
                              &iIdatBytes, &iRawBytes, &iStageSamples,
                              sReason))
    {   /* The file itself is refused; the walk's reason stands. */
        goto PNG_TryDecode_error_cleanup;
    }

    /* The two streams, each exactly the size the walk gave.  An empty        */
    /* compressed stream still gets a one-byte array, so the Into form sees   */
    /* a buffer rather than a missing one.                                    */
    iIdatAllocation = iIdatBytes;
    if (iIdatAllocation < 1)
    {   /* An empty stream: one byte allocated. */
        iIdatAllocation = 1;
    }

    /* Both allocations remain local through every later refusal. */
    pIdat = calloc((size_t)iIdatAllocation, sizeof(uint8_t));
    pRaw = calloc((size_t)iRawBytes, sizeof(uint8_t));
    if (pIdat == 0 || pRaw == 0)
    {   /* No memory for the streams: refused, their sizes named. */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "PNG: no memory for %d bytes of image data and %d of scanlines",
                      iIdatBytes, iRawBytes);
        goto PNG_TryDecode_error_cleanup;
    }

    /* The staging array, only when a palette or a transparent color   */
    /* has to be resolved, in the samples' own width.                  */
    if (iStageSamples > 0)
    {   /* The file's samples need a buffer of their own. */
        if (iBitsPerSample == IMG_BITS_16)
        {   /* Sixteen-bit samples: a uint16_t each. */
            pStage16 = calloc((size_t)iStageSamples, sizeof(uint16_t));
        }
        else
        {   /* Eight bits or fewer, widened into a byte each. */
            pStage8 = calloc((size_t)iStageSamples, sizeof(uint8_t));
        }

        if (pStage8 == 0 && pStage16 == 0)
        {   /* No memory for the staging: refused, the image named. */
            Png_SetReason(sReason, IMG_REASON_BYTES,
                          "PNG: no memory to stage a %dx%d image's samples",
                          iWidth, iHeight);
            goto PNG_TryDecode_error_cleanup;
        }
    }

    if (!IMG_TryAllocate(iWidth, iHeight, iChannels, iBitsPerSample,
                          &imgNew, sReason))
    {   /* IMG_TryAllocate refused (no memory, or a shape it declines);   */
        /* its reason stands.                                             */
        goto PNG_TryDecode_error_cleanup;
    }

    /* The one implementation, into the buffers just made. */
    if (!PNG_TryDecodeInto(IMG_Bytes(pData, iDataLength), iOffset, iLength,
                           IMG_Bytes(pIdat, iIdatBytes), IMG_Bytes(pRaw, iRawBytes),
                           IMG_Bytes(pStage8, iStageSamples), IMG_UShorts(pStage16, iStageSamples),
                           imgNew, sReason))
    {   /* A refusal of the file; its reason stands. */
        goto PNG_TryDecode_error_cleanup;
    }

    /* Handed back only now that every stage has passed. */
    *ppImgOut = imgNew;

    /* The streams and the staging freed; only the picture is handed over. */
    free(pIdat);
    free(pRaw);
    free(pStage8);
    free(pStage16);

    /* The decoded image, in arrays of its own. */
    return(TRUE);

    /* A refusal: every buffer made here freed, the picture with them. */
PNG_TryDecode_error_cleanup:
    free(pIdat);
    free(pRaw);
    free(pStage8);
    free(pStage16);
    IMG_Release(&imgNew);

    /* FALSE: refused; *ppImgOut stays null. */
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* PNG_TryMeasureDecode:                                                      */
/*                                                                            */
/* Every size PNG_TryDecodeInto's buffers must have for this file,            */
/* from a walk that verifies every chunk the decode reads but copies          */
/* no image data: the image's shape (for the picture the caller               */
/* supplies, whose shape must be exactly that), the joined compressed         */
/* stream's length, the inflated stream's, and the staging array's            */
/* sample count -- zero when the file's samples are the finished              */
/* channels and no staging is needed.  A file this refuses,                   */
/* PNG_TryDecodeInto would refuse too, for the same reason.                   */
/*                                                                            */
/* Arguments (every output pointer is needed; a null one is refused):         */
/*     mbufData        : the buffer holding the PNG file.  A null pointer is  */
/*                       refused.                                             */
/*     iOffset         : index of the file's first byte in it.                */
/*     iLength         : bytes available from iOffset.                        */
/*     piWidth         : receives the image's width.                          */
/*     piHeight        : receives its height.                                 */
/*     piChannels      : receives the decoded channel count.                  */
/*     piBitsPerSample : receives IMG_BITS_8 or IMG_BITS_16.                  */
/*     piIdatBytes     : receives the compressed stream's byte count.         */
/*     piRawBytes      : receives the inflated stream's byte count.           */
/*     piStageSamples  : receives the staging samples, in their own width,    */
/*                       or 0 when none are needed.                           */
/*     sReason         : receives "" or why the file was refused.             */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE with every size set; FALSE with every size it could reach   */
/*           left 0.  Nothing is allocated or handed over either way.         */
/*----------------------------------------------------------------------------*/

int PNG_TryMeasureDecode(IMG_strctBytes mbufData,
                         int iOffset, int iLength, int *piWidth, int *piHeight,
                         int *piChannels, int *piBitsPerSample,
                         int *piIdatBytes, int *piRawBytes, int *piStageSamples,
                         char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    PNGH_strctHeader hdrIn;
    uint8_t *pPlte;
    uint8_t *pTrns;
    int64_t lExpected;
    int64_t lStage;
    uint32_t uStage;
    int iPackedRowBytes;
    int iPlteLength;
    int iTrnsLength;
    int iIdatBytes;
    int iChannels;
    int iBitsPerSample;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    /* Fail closed: every size slot given is set to 0 first, even when    */
    /* another is missing, so no slot keeps an earlier image's size and   */
    /* a refusal hands back no size a caller could allocate from.         */
    if (piWidth != 0)
    {   /* The width slot given: 0 until the plan succeeds. */
        *piWidth = 0;
    }

    if (piHeight != 0)
    {   /* The height slot likewise. */
        *piHeight = 0;
    }

    if (piChannels != 0)
    {   /* The channel count likewise. */
        *piChannels = 0;
    }

    if (piBitsPerSample != 0)
    {   /* The sample width likewise. */
        *piBitsPerSample = 0;
    }

    if (piIdatBytes != 0)
    {   /* The compressed stream's length likewise. */
        *piIdatBytes = 0;
    }

    if (piRawBytes != 0)
    {   /* The inflated stream's length likewise. */
        *piRawBytes = 0;
    }

    if (piStageSamples != 0)
    {   /* The staging count likewise. */
        *piStageSamples = 0;
    }

    /* The plan's PLTE / tRNS come back as pointers into pData: nothing   */
    /* to free.                                                           */
    pPlte = 0;
    pTrns = 0;
    Png_SetReason(sReason, IMG_REASON_BYTES, "");

    if (piWidth == 0 || piHeight == 0 || piChannels == 0 ||
        piBitsPerSample == 0 || piIdatBytes == 0 || piRawBytes == 0 ||
        piStageSamples == 0)
    {   /* Every size output is needed: a caller makes its buffers from   */
        /* all of them together.                                          */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: decode size output is null");
        return(FALSE);
    }

    if (!IMGDEC_TryValidateWindow(IMG_Bytes(pData, iDataLength), iOffset, iLength,
                                  sReason))
    {   /* The window itself is unusable; pass its reason up. */
        return(FALSE);
    }

    /* The shared plan, counting the image data rather than copying it. */
    if (!Png_TryPlanDecode(IMG_Bytes(pData, iDataLength), iOffset, iLength, IMG_Bytes(0, 0),
                           &hdrIn, &iIdatBytes, &pPlte, &iPlteLength,
                           &pTrns, &iTrnsLength, &iPackedRowBytes, &lExpected,
                           &iChannels, &iBitsPerSample, &lStage,
                           sReason))
    {   /* The plan refused; every size stays 0. */
        return(FALSE);
    }

    /* The shape and the stream sizes handed back together, the plan   */
    /* complete.                                                       */
    *piWidth = hdrIn.PNGH_iWidth;
    *piHeight = hdrIn.PNGH_iHeight;
    *piChannels = iChannels;
    *piBitsPerSample = iBitsPerSample;
    *piIdatBytes = iIdatBytes;
    *piRawBytes = (int)lExpected;

    /* The staging count narrowed to an int through its low 32 bits,        */
    /* without an out-of-range signed cast.                                 */
    /* Png_TryPlanDecode has already refused a count past INT_MAX, so the   */
    /* second branch is a guard that does not fire.                         */
    uStage = (uint32_t)lStage;
    if (uStage <= (uint32_t)INT_MAX)
    {   /* In range: the count as it is. */
        *piStageSamples = (int)uStage;
    }
    else
    {   /* A guard: the negative value a two's-complement narrowing   */
        /* gives, computed without an out-of-range cast.              */
        *piStageSamples = -1 - (int)(UINT32_MAX - uStage);
    }

    /* Every buffer's size known.  No palette is built to measure, and the   */
    /* PLTE / tRNS pointers point into the file, so nothing is freed.        */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Png_TryPlanDecode:                                                         */
/*                                                                            */
/* The decode's first stages, shared by PNG_TryMeasureDecode and              */
/* PNG_TryDecodeInto so both reach the same verdict on a file: gather         */
/* the chunks (into the caller's buffer, or counting only), decide            */
/* whether they are legal together, and work out every size the rest          */
/* of the decode needs.                                                       */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData         : the PNG file's bytes, read in place.                */
/*     iOffset          : index of the file's first byte in it.               */
/*     iLength          : bytes available from iOffset.                       */
/*     mbufIdatBuf      : the caller's buffer for the joined compressed       */
/*                        stream, or a null pointer to count only.            */
/*     hdrOut           : receives the parsed header; usable only on TRUE.    */
/*     piIdatBytes      : receives the compressed stream's length.            */
/*     ppPlteOut        : receives the PLTE data, a pointer into mbufData,    */
/*                        or null when there is none.                         */
/*     piPlteLength     : receives the PLTE data's length.                    */
/*     ppTrnsOut        : receives the tRNS data, a pointer into mbufData,    */
/*                        or null when there is none.                         */
/*     piTrnsLength     : receives the tRNS data's length.                    */
/*     piPackedRowBytes : receives one packed row's byte count.               */
/*     plExpected       : receives the inflated stream's exact byte count.    */
/*     piChannels       : receives the decoded channel count.                 */
/*     piBitsPerSample  : receives IMG_BITS_8 or IMG_BITS_16.                 */
/*     plStageSamples   : receives the staging sample count, or 0 for none.   */
/*     sReason          : receives "" or why the file was refused.            */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE with the chunk pointers and every size set; FALSE with the  */
/*           PLTE / tRNS outputs cleared and the rest not to be used.         */
/*----------------------------------------------------------------------------*/

static int Png_TryPlanDecode(IMG_strctBytes mbufData,
                             int iOffset, int iLength, IMG_strctBytes mbufIdatBuf, PNGH_strctHeader *hdrOut,
                             int *piIdatBytes, uint8_t **ppPlteOut,
                             int *piPlteLength, uint8_t **ppTrnsOut,
                             int *piTrnsLength, int *piPackedRowBytes,
                             int64_t *plExpected, int *piChannels,
                             int *piBitsPerSample, int64_t *plStageSamples,
                             char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    uint8_t *pIdatBuf;
    int iIdatCapacity;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;
    pIdatBuf = mbufIdatBuf.IMGBY_pData;
    iIdatCapacity = mbufIdatBuf.IMGBY_iCount;

    /* Fail closed: the sizes are defined before any test runs. */
    *piPackedRowBytes = 0;
    *plExpected = 0;
    *piChannels = 0;
    *piBitsPerSample = 0;
    *plStageSamples = 0;

    if (!Png_TryGatherChunksInto(IMG_Bytes(pData, iDataLength), iOffset, iLength,
                                 IMG_Bytes(pIdatBuf, iIdatCapacity), hdrOut, piIdatBytes,
                                 ppPlteOut, piPlteLength, ppTrnsOut,
                                 piTrnsLength, sReason))
    {   /* Bad signature, bad structure, a chunk failed its CRC, or   */
        /* the compressed stream does not fit the caller's buffer.    */
        goto Png_TryPlanDecode_error_cleanup;
    }

    if (!Png_TryCheckDecodeScope(hdrOut, IMG_Bytes(*ppPlteOut, *piPlteLength),
                                 IMG_Bytes(*ppTrnsOut, *piTrnsLength),
                                 sReason))
    {   /* An illegal chunk combination or length; the reason says   */
        /* which.                                                    */
        goto Png_TryPlanDecode_error_cleanup;
    }

    /*------------------------------------------------------------------------*/
    /* PACKED SCANLINE WIDTH, which below a depth of 8 is not the             */
    /* pixel count times anything obvious.                                    */
    /*                                                                        */
    /* Samples are packed continuously across the row and each                */
    /* scanline restarts on a byte boundary, so the row's byte count          */
    /* is the total bit count ROUNDED UP. A 5-pixel 1-bit grayscale           */
    /* row is five bits, which is one byte with three bits of padding         */
    /* -- and that padding is real, present in the file, and covered          */
    /* by the filters like any other byte. Computing this as anything         */
    /* other than a round-up shears every sub-byte image whose width          */
    /* is not a multiple of the samples per byte.                             */
    /*------------------------------------------------------------------------*/

    *piPackedRowBytes = ((hdrOut->PNGH_iWidth * hdrOut->PNGH_iSamplesPerPixel *
                         hdrOut->PNGH_iBitDepth) + 7) / 8;

    /*------------------------------------------------------------------------*/
    /* HOW MANY BYTES THE STREAM MUST HOLD.                                   */
    /*                                                                        */
    /* Each scanline is preceded by ONE filter byte, so the inflated          */
    /* stream is longer than the packed pixel data by exactly the row         */
    /* count. Computed in int64_t: two dimensions times a channel count       */
    /* overflows an int a long way below the dimension cap that IHDR          */
    /* validation allows, and the overflow would give a small positive        */
    /* expectation that every later check then passed.                        */
    /*                                                                        */
    /* AN INTERLACED FILE IS A SUM OVER ITS SEVEN PASSES, not one             */
    /* row-times-height product, because each pass has its own row            */
    /* width, its own padding and its own filter byte per row -- and          */
    /* because empty passes contribute nothing at all. Since this             */
    /* figure is the inflate CAP and the exact length required, not a         */
    /* hint, computing it the non-interlaced way for an interlaced            */
    /* file would refuse almost every such file -- all but the few            */
    /* small geometries whose passes happen to total the flat figure,         */
    /* as a 1x1 image's single pass does.                                     */
    /*------------------------------------------------------------------------*/

    if (hdrOut->PNGH_iInterlace == PNG_INTERLACE_ADAM7)
    {   /* Seven passes, some of which may be absent. */
        *plExpected = Png_Adam7RawLength(hdrOut);
    }
    else
    {   /* One image, one row width, one filter byte per row. */
        *plExpected = ((int64_t)*piPackedRowBytes + 1) *
                      (int64_t)hdrOut->PNGH_iHeight;
    }

    if (*plExpected > (int64_t)INT_MAX)
    {   /* Legal by IHDR but larger than one array can hold. */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "PNG: %dx%d at depth %d needs %lld bytes of scanline data, which will not fit",
                      hdrOut->PNGH_iWidth, hdrOut->PNGH_iHeight,
                      hdrOut->PNGH_iBitDepth, (long long)*plExpected);
        goto Png_TryPlanDecode_error_cleanup;
    }

    /* What the file means, which may be more than it stores. */
    *piChannels = Png_DecodedChannelCount(hdrOut, *ppTrnsOut != 0);

    if (hdrOut->PNGH_iBitDepth == 16)
    {   /* Two bytes per sample on the wire, one uint16_t in memory. */
        *piBitsPerSample = IMG_BITS_16;
    }
    else
    {   /* Every depth from 1 to 8 widens into a byte. */
        *piBitsPerSample = IMG_BITS_8;
    }

    if (*piChannels != hdrOut->PNGH_iSamplesPerPixel)
    {   /* A palette or a transparent color has to be resolved, so the   */
        /* file's samples need a staging array of their own, one         */
        /* sample per stored sample. A palette cannot be 16-bit (IHDR    */
        /* validation refuses it), so at 16 the reason is tRNS alone.    */
        *plStageSamples = (int64_t)hdrOut->PNGH_iWidth *
                          (int64_t)hdrOut->PNGH_iHeight *
                          (int64_t)hdrOut->PNGH_iSamplesPerPixel;

        if (*plStageSamples > (int64_t)INT_MAX)
        {   /* Legal by IHDR, but the staging array would be larger than   */
            /* one array can hold (a 1-bit palette image packs eight       */
            /* samples to the byte, so its scanline data can fit when      */
            /* this does not): refused here, so no caller sizes a buffer   */
            /* from a count that will not narrow.                          */
            Png_SetReason(sReason, IMG_REASON_BYTES,
                          "PNG: %dx%d needs %lld staging samples, which will not fit",
                          hdrOut->PNGH_iWidth, hdrOut->PNGH_iHeight,
                          (long long)*plStageSamples);
            *plStageSamples = 0;
            goto Png_TryPlanDecode_error_cleanup;
        }
    }

    /* The file is sound and every size is known. */
    return(TRUE);

    /* A refusal: the PLTE / tRNS pointers and lengths cleared -- they   */
    /* point into the file, so there is nothing to free -- and the       */
    /* caller's compressed-stream buffer left as it is.                  */
Png_TryPlanDecode_error_cleanup:
    *ppPlteOut = 0;
    *ppTrnsOut = 0;
    *piPlteLength = 0;
    *piTrnsLength = 0;

    /* The failure reason is already set by the refusing stage. */
    return(FALSE);
}

/*-------------------------------------------------------------------------------*/
/* PNG_TryDecodeIntoWork:                                                        */
/*                                                                               */
/* Decodes a PNG into an IMG_strctBuffer: every depth from 1 to 16, every        */
/* color type including palette, tRNS in both of its forms, and                  */
/* Adam7 interlacing.  A refusal is a statement about the FILE, or               */
/* that its size will not fit one array.                                         */
/*                                                                               */
/* THE DECODED CHANNEL COUNT IS WHAT THE FILE MEANS, NOT WHAT IT                 */
/* STORES, and the two are not the same thing. A                                 */
/* palettised file stores ONE sample per pixel -- an index -- and                */
/* means three channels, or four when tRNS gives its entries alpha. A            */
/* grayscale file with a tRNS chunk stores one sample and means two.             */
/* Png_DecodedChannelCount is the single place that mapping lives.               */
/*                                                                               */
/* Nothing beyond that is widened and nothing is dropped. A caller               */
/* wanting a particular shape converts afterwards with                           */
/* IMG_TryConvertChannels; folding that into the                                 */
/* decoder would give every codec in the library its own copy of the             */
/* same conversion.                                                              */
/*                                                                               */
/* THE STAGES, and why they are separate functions: gather the                   */
/* chunks, decide whether the chunks are legal together, inflate,                */
/* unfilter and unpack, then resolve the palette or the transparent              */
/* color. Each fails for a different reason.                                     */
/*                                                                               */
/* THE LAST STAGE NEEDS A STAGING BUFFER, AND ONLY SOMETIMES. When               */
/* the file's samples ARE the finished channels -- truecolor or                  */
/* grayscale with no tRNS -- the unfilter writes straight into the               */
/* image and there is no second pass at all. When a palette or a                 */
/* transparent color has to be resolved, the file samples are one                */
/* thing and the output channels are another, so they cannot share a             */
/* buffer. Allocating the staging array only in that case keeps the              */
/* common path free of a whole-image copy.                                       */
/*                                                                               */
/* The joined stream, inflated scanlines, full-image staging and picture         */
/* -- and the unfilter's two-row workspace and, for an interlaced file, the      */
/* pass buffer -- are the caller's, their sizes given by                         */
/* PNG_TryMeasureDecodeWork. A caller                                            */
/* decoding image after image keeps them. EVERY BUFFER MAY BE LONGER THAN        */
/* NEEDED -- one large array reused for files of several sizes -- because every  */
/* stage counts the image's own pixels and samples, never an array's             */
/* length; a shorter one is refused.  The picture's SHAPE (width,                */
/* height, channels, bits) must be exactly the file's, since it says             */
/* what the samples mean. The reader and header are local values.                */
/* What still allocates is the palette table (at most 256 four-byte entries,     */
/* whatever the image) and zlib's inflater.                                      */
/* PNG_TryDecodeInto, the old signature, is its cover: it makes the workspace    */
/* and pass buffer itself and calls this.                                        */
/*                                                                               */
/* The PLTE and tRNS bodies are READ IN PLACE -- verified and pointed at in      */
/* the file's buffer, never copied; Png_TryGatherChunksInto refuses a declared   */
/* length past the most either chunk can hold before taking it.  Every           */
/* allocation failure is a refusal in words of its own.  The compressed          */
/* stream and the scanline buffer must not overlap.                              */
/*                                                                               */
/* Arguments:                                                                    */
/*     mbufData    : the PNG file's bytes, read in place.  A null pointer is     */
/*                   refused.                                                    */
/*     iOffset     : index of the file's first byte in it.                       */
/*     iLength     : bytes available from iOffset.                               */
/*     mbufIdat    : the caller's buffer for the joined compressed stream.  A    */
/*                   null pointer is refused.                                    */
/*     mbufRaw     : the caller's buffer for the inflated scanlines, apart from  */
/*                   mbufIdat.  A null pointer is refused.                       */
/*     mbufStage8  : the caller's byte staging, or a null pointer when the file  */
/*                   needs none.                                                 */
/*     mbufStage16 : the caller's 16-bit staging, or a null pointer when the     */
/*                   file needs none.                                            */
/*     mbufWork    : the caller's two-row workspace, the measured work bytes or  */
/*                   more.  A null pointer or a shorter buffer is refused.       */
/*     mbufPass8   : the caller's pass buffer for an interlaced file of 1 to 8   */
/*                   bits, the measured pass samples or more; a null pointer     */
/*                   otherwise.                                                  */
/*     mbufPass16  : the same for an interlaced 16-bit file.  A needed pass      */
/*                   buffer missing or short is refused.                         */
/*     imgOut      : the caller's picture, exactly the measured shape; filled in */
/*                   place.  A null pointer is refused.                          */
/*     sReason     : receives "" or why the file was refused; it must not        */
/*                   overlap any buffer.                                         */
/*                                                                               */
/* Returns:                                                                      */
/*     int : TRUE fills the caller's picture.  FALSE leaves every buffer's       */
/*           contents undefined; nothing of the caller's is freed.               */
/*-------------------------------------------------------------------------------*/

int PNG_TryDecodeIntoWork(IMG_strctBytes mbufData,
                          int iOffset, int iLength, IMG_strctBytes mbufIdat, IMG_strctBytes mbufRaw,
                          IMG_strctBytes mbufStage8, IMG_strctUShorts mbufStage16,
                          IMG_strctBytes mbufWork, IMG_strctBytes mbufPass8,
                          IMG_strctUShorts mbufPass16,
                          IMG_strctBuffer *imgOut, char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    uint8_t *pIdat;
    int iIdatCapacity;
    uint8_t *pRaw;
    int iRawCapacity;
    uint8_t *pStage8;
    int iStage8Capacity;
    uint16_t *pStage16;
    int iStage16Capacity;
    PNGH_strctHeader hdrIn;
    uint8_t *pPlte;
    uint8_t *pTrns;
    uint8_t *pStage;
    uint16_t *pStageWide;
    uint8_t *pPassUse8;
    uint16_t *pPassUse16;
    uint8_t *pPaletteRgba;
    int aiTransColor[3];
    int64_t lExpected;
    int64_t lStageSamples;
    int iPaletteCount;
    int iChannels;
    int iBitsPerSample;
    int iPackedRowBytes;
    int iIdatBytes;
    int iPlteLength;
    int iTrnsLength;
    int iInflated;
    int iPixels;
    int iWorkBytes;
    int iPassSamples;
    int iLargestPass;
    int bOverflow;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;
    pIdat = mbufIdat.IMGBY_pData;
    iIdatCapacity = mbufIdat.IMGBY_iCount;
    pRaw = mbufRaw.IMGBY_pData;
    iRawCapacity = mbufRaw.IMGBY_iCount;
    pStage8 = mbufStage8.IMGBY_pData;
    iStage8Capacity = mbufStage8.IMGBY_iCount;
    pStage16 = mbufStage16.IMGUS_pData;
    iStage16Capacity = mbufStage16.IMGUS_iCount;

    /* Only the palette table belongs to this call (PLTE and tRNS are read   */
    /* in place); the streams, staging, workspace, pass buffer and picture   */
    /* stay the caller's.                                                    */
    pPlte = 0;
    pTrns = 0;
    pPaletteRgba = 0;
    Png_SetReason(sReason, IMG_REASON_BYTES, "");

    if (pData == 0 || pIdat == 0 || pRaw == 0 || imgOut == 0)
    {   /* A missing argument, not malformed image data.  The refusal    */
        /* text keeps the arguments' earlier names, word for word, for   */
        /* the callers that match it.                                    */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "PNG: arrData, arrIdat, arrRaw and imgOut must all be given");
        goto PNG_TryDecodeIntoWork_error_cleanup;
    }

    if (!IMGDEC_TryValidateWindow(IMG_Bytes(pData, iDataLength), iOffset, iLength,
                                  sReason))
    {   /* The window itself is unusable; pass its reason up. */
        goto PNG_TryDecodeIntoWork_error_cleanup;
    }

    /* The shared plan: the chunks gathered into the caller's buffer,   */
    /* their legality, and every size the stages below need.            */
    if (!Png_TryPlanDecode(IMG_Bytes(pData, iDataLength), iOffset, iLength,
                           IMG_Bytes(pIdat, iIdatCapacity), &hdrIn, &iIdatBytes,
                           &pPlte, &iPlteLength, &pTrns, &iTrnsLength,
                           &iPackedRowBytes, &lExpected, &iChannels,
                           &iBitsPerSample, &lStageSamples,
                           sReason))
    {   /* The file is refused, or its image data does not fit mbufIdat. */
        goto PNG_TryDecodeIntoWork_error_cleanup;
    }

    if ((int64_t)iRawCapacity < lExpected)
    {   /* The inflated stream would not fit the caller's buffer. */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "PNG: the scanline buffer holds %d bytes but %lld are needed",
                      iRawCapacity, (long long)lExpected);
        goto PNG_TryDecodeIntoWork_error_cleanup;
    }

    /* The two working buffers, as PNG_TryMeasureDecodeWork names them:   */
    /* the two-row workspace always, and the pass buffer of the file's    */
    /* depth only for an interlaced file.                                 */
    Png_DecodeWorkSizes(&hdrIn, iPackedRowBytes, &iWorkBytes, &iPassSamples, &iLargestPass);

    if (mbufWork.IMGBY_pData == 0 || mbufWork.IMGBY_iCount < iWorkBytes)
    {   /* No workspace, or one shorter than two scanlines: refused. */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "PNG: the row workspace must hold at least %d bytes", iWorkBytes);
        goto PNG_TryDecodeIntoWork_error_cleanup;
    }

    if (iPassSamples > 0 && hdrIn.PNGH_iBitDepth == 16 &&
        (mbufPass16.IMGUS_pData == 0 || mbufPass16.IMGUS_iCount < iPassSamples))
    {   /* An interlaced 16-bit file with no pass buffer, or a short one. */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "PNG: the 16-bit pass buffer must hold at least %d samples", iPassSamples);
        goto PNG_TryDecodeIntoWork_error_cleanup;
    }

    if (iPassSamples > 0 && hdrIn.PNGH_iBitDepth != 16 &&
        (mbufPass8.IMGBY_pData == 0 || mbufPass8.IMGBY_iCount < iPassSamples))
    {   /* An interlaced file of 1 to 8 bits with no pass buffer, or a short one. */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "PNG: the 8-bit pass buffer must hold at least %d samples", iPassSamples);
        goto PNG_TryDecodeIntoWork_error_cleanup;
    }

    if (!IMG_TryValidate(imgOut, sReason))
    {   /* The caller's picture is not a consistent buffer at all. */
        Png_PrefixReason(sReason, IMG_REASON_BYTES, "PNG: the picture given: ");
        goto PNG_TryDecodeIntoWork_error_cleanup;
    }

    if (imgOut->IMG_iWidth != hdrIn.PNGH_iWidth ||
        imgOut->IMG_iHeight != hdrIn.PNGH_iHeight ||
        imgOut->IMG_iChannels != iChannels ||
        imgOut->IMG_iBitsPerSample != iBitsPerSample)
    {   /* The picture is not exactly this image's shape: refused,   */
        /* since filling it would put pixels where none belong.      */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "PNG: the picture given is %dx%d, %d channels at %d bits; the file is %dx%d, %d channels at %d bits",
                      imgOut->IMG_iWidth, imgOut->IMG_iHeight,
                      imgOut->IMG_iChannels, imgOut->IMG_iBitsPerSample,
                      hdrIn.PNGH_iWidth, hdrIn.PNGH_iHeight,
                      iChannels, iBitsPerSample);
        goto PNG_TryDecodeIntoWork_error_cleanup;
    }

    /*------------------------------------------------------------------------*/
    /* THE EXPECTED SIZE IS PASSED AS THE INFLATE CAP, which turns            */
    /* the ZLIB module's general output cap into an exact one.                */
    /* A PNG decoder is in the unusual position of knowing                    */
    /* EXACTLY how many bytes the stream must produce -- IHDR says            */
    /* so -- and anything larger is malformed rather than merely              */
    /* suspicious.                                                            */
    /*                                                                        */
    /* This IS stricter than the declared source. stb_image.h's               */
    /* stbi__create_png_image_raw tests only that there is enough             */
    /* data, not exactly enough, and so accepts a longer stream. A            */
    /* stream that inflates to more than the geometry needs -- an             */
    /* extra scanline, say -- is refused here where stb reads it.             */
    /* This cap bounds the INFLATED output only: bytes left over              */
    /* after the zlib stream's own end, inside the last IDAT, are a           */
    /* different matter that this cap does not see.                           */
    /*------------------------------------------------------------------------*/

    if (!ZLIB_TryInflateInto(IMG_Bytes(pIdat, iIdatCapacity), 0, iIdatBytes,
                             IMG_Bytes(pRaw, iRawCapacity), 0, (int)lExpected,
                             &iInflated, &bOverflow, sReason))
    {   /* Not a zlib stream, a wrong Adler trailer, or more output   */
        /* than the declared geometry can account for.                */
        Png_PrefixReason(sReason, IMG_REASON_BYTES, "PNG: IDAT ");
        goto PNG_TryDecodeIntoWork_error_cleanup;
    }

    if ((int64_t)iInflated < lExpected)
    {   /* Inflated cleanly but produced fewer bytes than the           */
        /* geometry needs, so at least one scanline is simply absent.   */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "PNG: IDAT inflated to %d bytes but %lld are needed for %dx%d",
                      iInflated, (long long)lExpected,
                      hdrIn.PNGH_iWidth, hdrIn.PNGH_iHeight);
        goto PNG_TryDecodeIntoWork_error_cleanup;
    }

    /*------------------------------------------------------------------------*/
    /* Staging, in whichever width the samples are. Exactly one of            */
    /* the two staging references is non-null, and the unfilter pass          */
    /* is told both so it can write into the right one without the            */
    /* caller having to split into two loops.  Where the file's               */
    /* samples ARE the finished channels, the "staging" is the                */
    /* picture itself and there is no second pass; otherwise it is            */
    /* the caller's staging array, which must hold at least the               */
    /* file's sample count -- the unfilter, the palette and the               */
    /* transparent-color passes count the image's pixels, never the           */
    /* array's length, so a longer reused one is fine.                        */
    /*------------------------------------------------------------------------*/

    pStage = 0;
    pStageWide = 0;

    if (lStageSamples == 0)
    {   /* Nothing left to resolve; write straight into the picture. */
        if (iBitsPerSample == IMG_BITS_16)
        {   /* Sixteen-bit samples. */
            pStageWide = imgOut->IMG_pSamples16;
        }
        else
        {   /* Eight bits or fewer. */
            pStage = imgOut->IMG_pSamples8;
        }
    }
    else if (iBitsPerSample == IMG_BITS_16)
    {   /* Sixteen-bit with tRNS (a palette cannot be 16-bit): the   */
        /* caller's 16-bit staging array, at least the size.         */
        if (pStage16 == 0 || (int64_t)iStage16Capacity < lStageSamples)
        {   /* Missing or shorter than the file's sample count: refused. */
            Png_SetReason(sReason, IMG_REASON_BYTES,
                          "PNG: the 16-bit staging array must hold at least %lld samples",
                          (long long)lStageSamples);
            goto PNG_TryDecodeIntoWork_error_cleanup;
        }

        /* The caller's 16-bit staging array, used in place. */
        pStageWide = pStage16;
    }
    else
    {   /* A palette or a transparent color at 8 bits or fewer: the   */
        /* caller's 8-bit staging array, at least the size.           */
        if (pStage8 == 0 || (int64_t)iStage8Capacity < lStageSamples)
        {   /* Missing or shorter than the file's sample count: refused. */
            Png_SetReason(sReason, IMG_REASON_BYTES,
                          "PNG: the 8-bit staging array must hold at least %lld samples",
                          (long long)lStageSamples);
            goto PNG_TryDecodeIntoWork_error_cleanup;
        }

        /* The caller's 8-bit staging array, used in place; only the image's   */
        /* samples are touched, however long it is.                            */
        pStage = pStage8;
    }

    if (hdrIn.PNGH_iInterlace == PNG_INTERLACE_ADAM7)
    {   /* Seven sparse sub-images, each unfiltered on its own            */
        /* geometry and then scattered into place.                        */
        /* Only the pass buffer of the file's depth is handed on: the     */
        /* scatter reads whichever is non-null, so a caller's buffer of   */
        /* the other width must not reach it.                             */
        pPassUse8 = 0;
        pPassUse16 = 0;

        if (hdrIn.PNGH_iBitDepth == 16)
        {   /* Sixteen-bit samples: the wide pass buffer. */
            pPassUse16 = mbufPass16.IMGUS_pData;
        }
        else
        {   /* One to eight bits, widened into bytes. */
            pPassUse8 = mbufPass8.IMGBY_pData;
        }

        if (!Png_TryDeinterlace(pRaw, &hdrIn, mbufWork.IMGBY_pData, pPassUse8,
                                pPassUse16, pStage, pStageWide, sReason))
        {   /* A bad filter byte, or a pass that ran off the stream. */
            goto PNG_TryDecodeIntoWork_error_cleanup;
        }
    }
    else if (!Png_TryUnfilterImage(pRaw, 0, &hdrIn, hdrIn.PNGH_iWidth,
                                    hdrIn.PNGH_iHeight, iPackedRowBytes, mbufWork.IMGBY_pData,
                                    pStage, pStageWide, sReason))
    {   /* Some scanline declared a filter type that does not exist. */
        goto PNG_TryDecodeIntoWork_error_cleanup;
    }

    /* The pixel count fits an int: the picture passed IMG_TryValidate     */
    /* above, which bounds its sample count.  A longer reused array does   */
    /* not change it.                                                      */
    iPixels = hdrIn.PNGH_iWidth * hdrIn.PNGH_iHeight;

    if (hdrIn.PNGH_bIsPalettised)
    {   /* Turn indices into real colors. The palette carries alpha     */
        /* whether or not tRNS supplied any, so one expansion handles   */
        /* both the three- and four-channel cases.                      */
        pPaletteRgba = Png_BuildPaletteRgba(IMG_Bytes(pPlte, iPlteLength), IMG_Bytes(pTrns, iTrnsLength), &iPaletteCount);
        if (pPaletteRgba == 0)
        {   /* No memory for the palette table: refused. */
            Png_SetReason(sReason, IMG_REASON_BYTES,
                          "PNG: not enough memory for resolved palette");
            goto PNG_TryDecodeIntoWork_error_cleanup;
        }

        /* One file sample is one pixel in the palettised case. */
        if (!Png_TryExpandPalette(pStage, iPixels, pPaletteRgba,
                                  iPaletteCount, iChannels,
                                  imgOut->IMG_pSamples8, sReason))
        {   /* An index naming an entry the palette does not have. */
            goto PNG_TryDecodeIntoWork_error_cleanup;
        }
    }
    else if (pTrns != 0)
    {   /* Color type 0 or 2 naming a single fully transparent        */
        /* color. Every pixel matching it becomes transparent and     */
        /* every other pixel opaque, which is why the output gained   */
        /* an alpha channel the file does not store.                  */
        Png_ReadTransparentColor(&hdrIn, pTrns, aiTransColor);

        if (iBitsPerSample == IMG_BITS_16)
        {   /* Same rule, wider samples, and an opaque alpha of   */
            /* 0xFFFF rather than 0xFF.                           */
            Png_ApplyTransparentColor16(pStageWide, iPixels,
                                        hdrIn.PNGH_iSamplesPerPixel,
                                        aiTransColor, imgOut->IMG_pSamples16);
        }
        else
        {   /* Eight bits or fewer, already widened into bytes. */
            Png_ApplyTransparentColor(pStage, iPixels,
                                      hdrIn.PNGH_iSamplesPerPixel,
                                      aiTransColor, imgOut->IMG_pSamples8);
        }
    }

    /* The palette table freed: no output sample points into it.  The     */
    /* PLTE and tRNS data lie in the file's buffer and need no release.   */
    free(pPaletteRgba);

    /* Every scanline reconstructed, unpacked, and resolved through     */
    /* the palette or the transparent color where one applied, in the   */
    /* caller's picture.                                                */
    return(TRUE);

    /* A refusal: only the palette table made by this call is freed (the   */
    /* PLTE / tRNS data lie in the file's buffer).  Every caller buffer    */
    /* and the picture stay the caller's, to reuse.                        */
PNG_TryDecodeIntoWork_error_cleanup:
    free(pPaletteRgba);

    /* The refusing stage has already supplied the reason. */
    return(FALSE);
}

/*------------------------------------------------------------------------------*/
/* PNG_TryDecodeInto:                                                           */
/*                                                                              */
/* PNG_TryDecodeIntoWork under its old signature, kept for every existing       */
/* caller: the streams, staging and picture are the caller's, as before, and    */
/* the unfilter's two-row workspace and, for an interlaced file, the pass       */
/* buffer are made here, at the sizes PNG_TryMeasureDecodeWork gives, and freed */
/* on the way out.  A caller that must not allocate calls the Work form.        */
/*                                                                              */
/* Arguments:                                                                   */
/*     mbufData    : the PNG file's bytes, read in place.                       */
/*     iOffset     : index of the file's first byte in it.                      */
/*     iLength     : bytes available from iOffset.                              */
/*     mbufIdat    : the caller's buffer for the joined compressed stream.      */
/*     mbufRaw     : the caller's buffer for the inflated scanlines.            */
/*     mbufStage8  : the caller's byte staging, or a null pointer.              */
/*     mbufStage16 : the caller's 16-bit staging, or a null pointer.            */
/*     imgOut      : the caller's picture, exactly the measured shape.          */
/*     sReason     : receives "" or why the file was refused.                   */
/*                                                                              */
/* Returns:                                                                     */
/*     int : TRUE fills the caller's picture, as PNG_TryDecodeIntoWork; FALSE   */
/*           for its refusals, or for no memory for the two buffers made here.  */
/*------------------------------------------------------------------------------*/

int PNG_TryDecodeInto(IMG_strctBytes mbufData,
                      int iOffset, int iLength, IMG_strctBytes mbufIdat, IMG_strctBytes mbufRaw,
                      IMG_strctBytes mbufStage8,
                      IMG_strctUShorts mbufStage16,
                      IMG_strctBuffer *imgOut, char sReason[])
{
    PNGH_strctHeader hdrIn;
    uint8_t *pWork;
    uint8_t *pPass8;
    uint16_t *pPass16;
    int iPackedRowBytes;
    int iWorkBytes;
    int iPassSamples;
    int iLargestPass;
    int bOk;

    /* Nothing made yet. */
    pWork = 0;
    pPass8 = 0;
    pPass16 = 0;
    bOk = FALSE;

    if (mbufData.IMGBY_pData == 0)
    {   /* No file: the Work form's own refusal, word for word. */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "PNG: arrData, arrIdat, arrRaw and imgOut must all be given");
        return(FALSE);
    }

    /* The header, which sizes the two buffers.  A file it refuses is   */
    /* refused again by the Work form, so only its sizes are wanted.    */
    if (!PNG_TryReadHeader(mbufData, iOffset, iLength, &hdrIn, sReason))
    {   /* Not a PNG the header reader accepts: refused with its reason. */
        return(FALSE);
    }

    /* The image's packed scanline, then the two buffers' sizes. */
    iPackedRowBytes = (int)((((int64_t)hdrIn.PNGH_iWidth * (int64_t)hdrIn.PNGH_iSamplesPerPixel *
                              (int64_t)hdrIn.PNGH_iBitDepth) + 7) / 8);
    Png_DecodeWorkSizes(&hdrIn, iPackedRowBytes, &iWorkBytes, &iPassSamples, &iLargestPass);

    /* The two-row workspace. */
    pWork = calloc((size_t)iWorkBytes, sizeof(uint8_t));

    if (pWork == 0)
    {   /* No memory for the two-row workspace: refused, in the words   */
        /* the unfilter used when it made its own.                      */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: not enough memory for scanline workspace");
        goto PNG_TryDecodeInto_cleanup;
    }

    if (iPassSamples > 0)
    {   /* An interlaced file: the pass buffer, in the file's width. */
        if (hdrIn.PNGH_iBitDepth == 16)
        {   /* Sixteen-bit samples. */
            pPass16 = calloc((size_t)iPassSamples, sizeof(uint16_t));
        }
        else
        {   /* One to eight bits, widened into bytes. */
            pPass8 = calloc((size_t)iPassSamples, sizeof(uint8_t));
        }

        if (pPass8 == 0 && pPass16 == 0)
        {   /* No memory for it: refused, the largest pass and its size   */
            /* named, in the words the deinterlacer used for each pass.   */
            Png_SetReason(sReason, IMG_REASON_BYTES,
                          "PNG: interlace pass %d: no memory for its %dx%d samples", iLargestPass,
                          Png_Adam7PassWidth(hdrIn.PNGH_iWidth, iLargestPass),
                          Png_Adam7PassHeight(hdrIn.PNGH_iHeight, iLargestPass));
            goto PNG_TryDecodeInto_cleanup;
        }
    }

    /* The one implementation, into the caller's buffers and these two. */
    bOk = PNG_TryDecodeIntoWork(mbufData, iOffset, iLength, mbufIdat, mbufRaw, mbufStage8, mbufStage16,
                                IMG_Bytes(pWork, iWorkBytes), IMG_Bytes(pPass8, iPassSamples),
                                IMG_UShorts(pPass16, iPassSamples), imgOut, sReason);

    /* The two buffers made here are freed; every other stays the caller's. */
PNG_TryDecodeInto_cleanup:
    free(pWork);
    free(pPass8);
    free(pPass16);

    /* The Work form's answer, or FALSE for no memory here. */
    return(bOk);
}

/*------------------------------------------------------------------------------*/
/* PNG_TryMeasureDecodeWork:                                                    */
/*                                                                              */
/* PNG_TryMeasureDecode's answers -- the shape and the stream and staging       */
/* sizes -- and the two more PNG_TryDecodeIntoWork takes: the unfilter's        */
/* two-row workspace in bytes, and for an interlaced file the pass buffer's     */
/* samples (8- or 16-bit, by the depth; 0 for a file not interlaced).  It       */
/* checks what PNG_TryMeasureDecode checks, joins nothing and allocates         */
/* nothing.                                                                     */
/*                                                                              */
/* Arguments:                                                                   */
/*     mbufData        : the PNG file's bytes, read in place.                   */
/*     iOffset         : index of the file's first byte in it.                  */
/*     iLength         : bytes available from iOffset.                          */
/*     piWidth ... piStageSamples : as PNG_TryMeasureDecode's, each refused     */
/*                       null there.                                            */
/*     piWorkBytes     : receives the workspace's bytes.  A null pointer is     */
/*                       refused, as for the next.                              */
/*     piPassSamples   : receives the pass buffer's samples.                    */
/*     sReason         : receives "" or why the file was refused.               */
/*                                                                              */
/* Returns:                                                                     */
/*     int : TRUE with every figure set; FALSE as PNG_TryMeasureDecode refuses, */
/*           the outputs then undefined.                                        */
/*------------------------------------------------------------------------------*/

int PNG_TryMeasureDecodeWork(IMG_strctBytes mbufData,
                             int iOffset, int iLength, int *piWidth, int *piHeight,
                             int *piChannels, int *piBitsPerSample,
                             int *piIdatBytes, int *piRawBytes, int *piStageSamples,
                             int *piWorkBytes, int *piPassSamples, char sReason[])
{
    PNGH_strctHeader hdrIn;
    int iPackedRowBytes;
    int iLargestPass;

    if (piWorkBytes == 0 || piPassSamples == 0)
    {   /* Nowhere for the two new figures to go: the measure's own words. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: decode size output is null");
        return(FALSE);
    }

    /* Everything PNG_TryMeasureDecode checks and answers. */
    if (!PNG_TryMeasureDecode(mbufData, iOffset, iLength, piWidth, piHeight, piChannels,
                              piBitsPerSample, piIdatBytes, piRawBytes, piStageSamples, sReason))
    {   /* The file is refused; its reason stands. */
        return(FALSE);
    }

    /* The header, which the measure has accepted, for the two buffers. */
    if (!PNG_TryReadHeader(mbufData, iOffset, iLength, &hdrIn, sReason))
    {   /* A guard: the measure read this same header. */
        return(FALSE);
    }

    /* The image's packed scanline, then the two buffers' sizes. */
    iPackedRowBytes = (int)((((int64_t)hdrIn.PNGH_iWidth * (int64_t)hdrIn.PNGH_iSamplesPerPixel *
                              (int64_t)hdrIn.PNGH_iBitDepth) + 7) / 8);
    Png_DecodeWorkSizes(&hdrIn, iPackedRowBytes, piWorkBytes, piPassSamples, &iLargestPass);

    /* Every figure the Work form needs. */
    return(TRUE);
}

/*-----------------------------------------------------------------------------*/
/* Png_TryGatherChunksInto:                                                    */
/*                                                                             */
/* Walks the chunk sequence, verifying each chunk, and KEEPS what it           */
/* finds: the parsed IHDR, every IDAT body joined into                         */
/* the caller's buffer, and the PLTE and tRNS bodies when present.             */
/* Given no buffer it joins nothing and only counts the IDAT bytes,            */
/* each chunk still verified -- the measuring walk, so a caller can            */
/* size the buffer for the real one.  The PLTE and tRNS bodies are             */
/* READ IN PLACE: verified, then kept as pointers into the caller's file       */
/* bytes, never copied; a declared length past the most either chunk can       */
/* hold is refused first, and a malformed length within that limit is kept     */
/* and then refused by the scope check.                                        */
/*                                                                             */
/* THE IDAT BODIES ARE ONE ZLIB STREAM, NOT SEVERAL. A PNG may split           */
/* its compressed data across any number of IDAT chunks and the split          */
/* points are arbitrary -- they can fall in the middle of a deflate            */
/* symbol. So the pieces must be concatenated and inflated once;               */
/* inflating them individually cannot work and would fail in a way             */
/* that looks like data corruption rather than like a decoder bug.             */
/*                                                                             */
/* This is a SECOND walk rather than an extension of                           */
/* PNG_TryWalkChunks, which answers "is this file structurally sound"          */
/* without a decode and has no use for the output parameters only a            */
/* decoder wants.  Unlike that walk, it refuses neither a run of IDATs         */
/* broken by another chunk nor a PLTE after the first IDAT: the IDATs          */
/* are joined wherever they stand and the palette is taken as found,           */
/* so such a file decodes where the structural walk calls it unsound.          */
/*                                                                             */
/* Arguments:                                                                  */
/*     mbufData        : the PNG file's bytes, read in place.                  */
/*     iOffset         : index of the file's first byte in it.                 */
/*     iLength         : bytes available from iOffset.                         */
/*     mbufIdatBuf     : the caller's buffer, or a null pointer to count the   */
/*                       IDAT bytes only.                                      */
/*     hdrOut          : receives the parsed header, cleared on failure.       */
/*     piIdatLengthOut : receives the joined IDAT length, 0 on failure.        */
/*     ppPlteOut       : receives the PLTE data, a pointer into mbufData;      */
/*                       null when absent or on failure.                       */
/*     piPlteLengthOut : receives the PLTE data's length.                      */
/*     ppTrnsOut       : receives the tRNS data, a pointer into mbufData;      */
/*                       null when absent or on failure.                       */
/*     piTrnsLengthOut : receives the tRNS data's length.                      */
/*     sReason         : receives "" or why the file was refused.              */
/*                                                                             */
/* Returns:                                                                    */
/*     int : TRUE with the chunk pointers and the joined stream's length.      */
/*           FALSE frees what this walk made; the caller's IDAT bytes are      */
/*           then undefined.                                                   */
/*-----------------------------------------------------------------------------*/

static int Png_TryGatherChunksInto(IMG_strctBytes mbufData,
                                   int iOffset, int iLength, IMG_strctBytes mbufIdatBuf, PNGH_strctHeader *hdrOut,
                                   int *piIdatLengthOut,
                                   uint8_t **ppPlteOut, int *piPlteLengthOut,
                                   uint8_t **ppTrnsOut, int *piTrnsLengthOut,
                                   char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    uint8_t *pIdatBuf;
    int iIdatCapacity;
    int iBodyLength;
    int iBodyIndex;
    char sTypeText[5];

    BYTER_strctReader brIn;
    int64_t lIdat;
    uint8_t *pBody;
    uint32_t uLength;
    uint32_t uType;
    int bSeenIhdr;
    int bSeenIend;
    int bSeenIdat;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;
    pIdatBuf = mbufIdatBuf.IMGBY_pData;
    iIdatCapacity = mbufIdatBuf.IMGBY_iCount;

    /* pBody holds a chunk's copy while one is made; the reader cleared   */
    /* (its release is safe on a record never set up), so the shared      */
    /* exit can release both.  The three lengths start at 0.              */
    pBody = 0;
    BYTER_Release(&brIn);
    *piIdatLengthOut = 0;
    *piPlteLengthOut = 0;
    *piTrnsLengthOut = 0;

    /* Fail closed: nothing comes back unless the walk finishes. */
    memset(hdrOut, 0, sizeof(*hdrOut));
    (*ppPlteOut) = 0;
    (*ppTrnsOut) = 0;
    Png_SetReason(sReason, IMG_REASON_BYTES, "");

    /* A reader over the window, offsets counting from its start. */
    if (!BYTER_Init(&brIn, IMG_Bytes(pData, iDataLength), iOffset, iLength))
    {   /* The public callers validated this window first, so this is a   */
        /* guard.                                                         */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: reader window is invalid");
        goto Png_TryGatherChunksInto_error_cleanup;
    }

    if (!Png_TryReadSignature(&brIn, sReason))
    {   /* Not a PNG at all. */
        goto Png_TryGatherChunksInto_error_cleanup;
    }

    /* No IDAT bytes yet, and none of the three rule chunks seen. */
    lIdat = 0;
    bSeenIhdr = FALSE;
    bSeenIend = FALSE;
    bSeenIdat = FALSE;

    while (!bSeenIend)
    {   /* One chunk per iteration, until IEND or a failure. */
        if (BYTER_Remaining(&brIn) < 1)
        {   /* Ran out before IEND; the file is incomplete. */
            Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: file ended without an IEND chunk");
            goto Png_TryGatherChunksInto_error_cleanup;
        }

        if (!PNG_TryReadChunkHeader(&brIn, &uLength, &uType, sReason))
        {   /* Malformed chunk header; the reader says how. */
            goto Png_TryGatherChunksInto_error_cleanup;
        }

        if (!bSeenIhdr && uType != PNG_TYPE_IHDR)
        {   /* IHDR must come first. */
            Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: first chunk is %s, not IHDR", PNG_TypeToText(uType, sTypeText, (int)sizeof(sTypeText)));
            goto Png_TryGatherChunksInto_error_cleanup;
        }

        if (uType == PNG_TYPE_IHDR)
        {   /* The image header. Exactly one, and it must be first. */
            if (bSeenIhdr)
            {   /* A second IHDR is malformed. */
                Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: more than one IHDR chunk");
                goto Png_TryGatherChunksInto_error_cleanup;
            }

            if (uLength != (uint32_t)PNG_IHDR_DATA_SIZE)
            {   /* Fixed length; anything else is damage. */
                Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: IHDR is %u bytes, not 13", (unsigned int)(uLength));
                goto Png_TryGatherChunksInto_error_cleanup;
            }

            if (!PNG_TryReadChunkBody(&brIn, IMG_Bytes(pData, iDataLength), iOffset, uLength, uType, &pBody, &iBodyLength, sReason))
            {   /* Truncated or CRC mismatch. */
                goto Png_TryGatherChunksInto_error_cleanup;
            }

            if (!Png_TryParseIhdr(pBody, hdrOut, sReason))
            {   /* A field was invalid; the parser says which. */
                goto Png_TryGatherChunksInto_error_cleanup;
            }

            /* Only a validated IHDR enables interpretation of later chunks. */
            bSeenIhdr = TRUE;
        }
        else if (uType == PNG_TYPE_IEND)
        {   /* The end marker. Its data length must be zero. */
            if (uLength != 0u)
            {   /* IEND carries no data. */
                Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: IEND carries %u bytes of data", (unsigned int)(uLength));
                goto Png_TryGatherChunksInto_error_cleanup;
            }

            if (!PNG_TryReadChunkBody(&brIn, IMG_Bytes(pData, iDataLength), iOffset, uLength, uType, &pBody, &iBodyLength, sReason))
            {   /* Even an empty chunk has a CRC to verify. */
                goto Png_TryGatherChunksInto_error_cleanup;
            }

            /* The verified empty IEND terminates this chunk walk. */
            bSeenIend = TRUE;
        }
        else if (uType == PNG_TYPE_IDAT)
        {   /* Pixel data, appended to what came before.                       */
            /* THE IDAT BODIES ARE ONE ZLIB STREAM, NOT SEVERAL. The split     */
            /* points are arbitrary, even in the middle of a deflate symbol,   */
            /* so the pieces must be joined before a single inflate.           */
            if (lIdat + (int64_t)uLength > (int64_t)INT_MAX)
            {   /* The joined stream would pass what one array can hold. */
                Png_SetReason(sReason, IMG_REASON_BYTES,
                              "PNG: the image data passes %d bytes", INT_MAX);
                goto Png_TryGatherChunksInto_error_cleanup;
            }

            if (pIdatBuf != 0 && (iIdatCapacity < 0 ||
                lIdat + (int64_t)uLength > (int64_t)iIdatCapacity))
            {   /* More image data than the caller's buffer holds. */
                Png_SetReason(sReason, IMG_REASON_BYTES,
                              "PNG: the image data passes the %d-byte buffer",
                              iIdatCapacity);
                goto Png_TryGatherChunksInto_error_cleanup;
            }

            /* Verified, and copied straight to its place in the   */
            /* caller's buffer, or only verified when counting.    */
            if (!PNG_TryReadChunkBodyInto(&brIn, IMG_Bytes(pData, iDataLength), iOffset,
                                          uLength, uType, IMG_Bytes(pIdatBuf, iIdatCapacity), (int)lIdat,
                                          sReason))
            {   /* Truncated or CRC mismatch. */
                goto Png_TryGatherChunksInto_error_cleanup;
            }

            /* Counted, whether copied or not. */
            lIdat = lIdat + (int64_t)uLength;
            bSeenIdat = TRUE;
        }
        else if (uType == PNG_TYPE_PLTE || uType == PNG_TYPE_TRNS)
        {   /* The palette and transparency chunks. Their bodies are    */
            /* verified here so a corrupt palette is caught, and        */
            /* kept, because the later stages read them.                */
            /*                                                          */
            /* THE ORDER OF THIS TEST AGAINST THE ANCILLARY ONE         */
            /* BELOW IS LOAD-BEARING. tRNS is ANCILLARY by the case     */
            /* rule -- lower-case 't' -- so with the branches the       */
            /* other way round it would be skipped before ever          */
            /* reaching here, and a truecolor image carrying a          */
            /* transparent color would decode as fully opaque with      */
            /* no complaint.                                            */
            /*                                                          */
            /* The declared length is held to the specification's       */
            /* most BEFORE the body is verified: a palette of 256       */
            /* three-byte entries, and a tRNS of one alpha per entry    */
            /* (a gray or truecolor tRNS is smaller still).  A longer   */
            /* chunk is damage, refused before its CRC is taken.        */
            if (uType == PNG_TYPE_PLTE && uLength > (uint32_t)(PNG_PALETTE_MAX_ENTRIES * PNG_PALETTE_ENTRY_BYTES))
            {   /* More than 256 entries can be: damage, not a palette. */
                Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: PLTE is %lu bytes, more than a palette can hold",
                              (unsigned long)uLength);
                goto Png_TryGatherChunksInto_error_cleanup;
            }

            if (uType == PNG_TYPE_TRNS && uLength > (uint32_t)PNG_PALETTE_MAX_ENTRIES)
            {   /* More alphas than a palette has entries: damage. */
                Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: tRNS is %lu bytes, more than any tRNS holds",
                              (unsigned long)uLength);
                goto Png_TryGatherChunksInto_error_cleanup;
            }

            /* READ IN PLACE: the body's absolute index in the caller's    */
            /* bytes, then the body verified (its CRC) without a copy --   */
            /* the kept pointer points into the caller's file, which       */
            /* outlives the decode, so nothing is allocated for either     */
            /* chunk.                                                      */
            iBodyIndex = iOffset + BYTER_Position(&brIn);

            if (!PNG_TryReadChunkBodyInto(&brIn, IMG_Bytes(pData, iDataLength), iOffset,
                                          uLength, uType, IMG_Bytes(0, 0), 0,
                                          sReason))
            {   /* Truncated or CRC mismatch. */
                goto Png_TryGatherChunksInto_error_cleanup;
            }

            if (uType == PNG_TYPE_PLTE)
            {   /* A palette, whether or not the color type uses one. */
                if ((*ppPlteOut) != 0)
                {   /* The specification allows at most one PLTE, and   */
                    /* two would leave which one wins undefined.        */
                    Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: more than one PLTE chunk");
                    goto Png_TryGatherChunksInto_error_cleanup;
                }

                /* Kept as a pointer into the file's buffer, for the scope   */
                /* check and the expansion.                                  */
                (*ppPlteOut) = &pData[iBodyIndex];
                *piPlteLengthOut = (int)uLength;
            }
            else
            {   /* tRNS, whose two placement rules both matter. */
                if ((*ppTrnsOut) != 0)
                {   /* At most one, for the same reason as PLTE. */
                    Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: more than one tRNS chunk");
                    goto Png_TryGatherChunksInto_error_cleanup;
                }

                if (bSeenIdat)
                {   /* tRNS must precede the pixel data. A decoder     */
                    /* that streams IDAT as it arrives would already   */
                    /* have committed the pixels before learning       */
                    /* which color was meant to be transparent, so     */
                    /* the specification puts the chunk first and a    */
                    /* file that does not is malformed.                */
                    Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: tRNS appears after IDAT");
                    goto Png_TryGatherChunksInto_error_cleanup;
                }

                if (hdrOut->PNGH_bIsPalettised && (*ppPlteOut) == 0)
                {   /* For a palettised image tRNS lists one alpha     */
                    /* per PALETTE ENTRY, so it cannot be read -- or   */
                    /* even length-checked -- before the palette it    */
                    /* annotates has been seen. The specification      */
                    /* requires that order and this enforces it,       */
                    /* rather than deferring and guessing later.       */
                    Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: tRNS appears before PLTE on a palettised image");
                    goto Png_TryGatherChunksInto_error_cleanup;
                }

                /* Kept as a pointer into the file's buffer;   */
                /* Png_TryCheckDecodeScope tests its length.   */
                (*ppTrnsOut) = &pData[iBodyIndex];
                *piTrnsLengthOut = (int)uLength;
            }
        }
        else if (PNG_IsAncillary(uType))
        {   /* Something optional this decoder does not use -- a      */
            /* comment, a timestamp, a gamma value. Skipped without   */
            /* checking its CRC; see PNG_TrySkipChunkBody.            */
            if (!PNG_TrySkipChunkBody(&brIn, uLength, uType, sReason))
            {   /* The chunk runs past the end of the file. */
                goto Png_TryGatherChunksInto_error_cleanup;
            }
        }
        else
        {   /* A CRITICAL chunk this decoder does not recognise, refused   */
            /* as the file header says: it may change how the pixels       */
            /* are to be read.                                             */
            Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: unrecognised critical chunk %s", PNG_TypeToText(uType, sTypeText, (int)sizeof(sTypeText)));
            goto Png_TryGatherChunksInto_error_cleanup;
        }

        /* The IHDR and IEND bodies are copies, disposable now; the kept   */
        /* PLTE and tRNS were never copied.                                */
        free(pBody);
        pBody = 0;
    }

    if (!bSeenIdat)
    {   /* No compressed data at all, so there is nothing to decode. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: no IDAT chunk");
        goto Png_TryGatherChunksInto_error_cleanup;
    }

    /* The joined stream's length, which the walk kept within an int. */
    *piIdatLengthOut = (int)lIdat;

    /* The reader released; the kept PLTE / tRNS pointers stay valid,   */
    /* lying in the caller's buffer.                                    */
    BYTER_Release(&brIn);

    /* A sound container, its whole compressed stream joined or counted. */
    return(TRUE);

    /* A refusal hands back nothing: the IHDR / IEND copy freed, every    */
    /* output cleared -- the PLTE / tRNS pointers only forgotten, since   */
    /* they point into the caller's file -- and the reader released.      */
Png_TryGatherChunksInto_error_cleanup:
    free(pBody);
    *ppPlteOut = 0;
    *ppTrnsOut = 0;
    *piIdatLengthOut = 0;
    *piPlteLengthOut = 0;
    *piTrnsLengthOut = 0;
    memset(hdrOut, 0, sizeof(*hdrOut));
    BYTER_Release(&brIn);

    /* FALSE: refused; sReason says why. */
    return(FALSE);
}

/*-----------------------------------------------------------------------------*/
/* Png_TryCheckDecodeScope:                                                    */
/*                                                                             */
/* Decides whether the chunks the walk gathered are legal together.            */
/* Every check here says the FILE is wrong, whatever the name's                */
/* "scope" suggests.                                                           */
/*                                                                             */
/* THE LEGALITY RULES, and what each one is actually about:                    */
/*                                                                             */
/*   tRNS with color type 4 or 6    Those carry a real alpha sample            */
/*                                  per pixel already, so a second,            */
/*                                  contradictory transparency                 */
/*                                  statement has no defined meaning.          */
/*   PLTE with color type 0 or 4    Grayscale has no indices, so               */
/*                                  there is nothing to look up.               */
/*   PLTE with color type 2 or 6    LEGAL, and ignored. It is a                */
/*                                  suggested palette for a display            */
/*                                  that cannot manage truecolor and           */
/*                                  says nothing about the pixels.             */
/*   No PLTE with color type 3      Every sample is an index into a            */
/*                                  table that is not there.                   */
/*                                                                             */
/* THE LENGTH RULES ARE CHECKED HERE TOO, before anything is decoded,          */
/* because a tRNS of the wrong length is not a transparency the                */
/* decoder can partly honour -- it means the file disagrees with               */
/* itself about its own color type, and going on would apply                   */
/* whichever interpretation the code happened to be written for.               */
/*                                                                             */
/* Arguments:                                                                  */
/*     hdrIn    : the parsed IHDR.                                             */
/*     mbufPlte : the PLTE data, or a null pointer when there is none.         */
/*     mbufTrns : the tRNS data, or a null pointer when there is none.         */
/*     sReason  : receives "" when legal, else why not; truncating the text    */
/*                never changes the answer.                                    */
/*                                                                             */
/* Returns:                                                                    */
/*     int : TRUE when the decoder can proceed; FALSE when the chunks are      */
/*           illegal together or a length is wrong.                            */
/*-----------------------------------------------------------------------------*/

static int Png_TryCheckDecodeScope(const PNGH_strctHeader *hdrIn,
                                   IMG_strctBytes mbufPlte,
                                   IMG_strctBytes mbufTrns,
                                   char sReason[])
{
    uint8_t *pPlte;
    int iPlteLength;
    uint8_t *pTrns;
    int iTrnsLength;
    int iPaletteCount;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pPlte = mbufPlte.IMGBY_pData;
    iPlteLength = mbufPlte.IMGBY_iCount;
    pTrns = mbufTrns.IMGBY_pData;
    iTrnsLength = mbufTrns.IMGBY_iCount;

    /* Stays "" unless a refusal below replaces it. */
    Png_SetReason(sReason, IMG_REASON_BYTES, "");

    /*------------------------------------------------------------------------*/
    /* PLTE rules.                                                            */
    /*------------------------------------------------------------------------*/

    if (pPlte != 0 && (hdrIn->PNGH_iColorType == PNG_COLOR_GRAY ||
                       hdrIn->PNGH_iColorType == PNG_COLOR_GRAY_ALPHA))
    {   /* Grayscale has no indices, so a palette cannot mean          */
        /* anything; the specification forbids the pairing outright.   */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: a PLTE chunk is not allowed with grayscale color type %d", hdrIn->PNGH_iColorType);
        return(FALSE);
    }

    if (hdrIn->PNGH_bIsPalettised && pPlte == 0)
    {   /* Color type 3 stores nothing but indices, so without the   */
        /* table there is no image at all -- not a degraded one.     */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: color type 3 has no PLTE chunk to index");
        return(FALSE);
    }

    if (pPlte != 0)
    {   /* Validate the palette's own shape whether or not this     */
        /* color type will use it, because a malformed chunk is a   */
        /* malformed file either way.                               */
        if ((iPlteLength % PNG_PALETTE_ENTRY_BYTES) != 0 || iPlteLength == 0)
        {   /* Entries are exactly three bytes and there is at least   */
            /* one, so any other length means the chunk is damaged     */
            /* or was written by something confused.                   */
            Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: PLTE is %d bytes, which is not a positive multiple of 3", iPlteLength);
            return(FALSE);
        }

        /* Exactly divisible, as the test above proved. */
        iPaletteCount = iPlteLength / PNG_PALETTE_ENTRY_BYTES;

        if (iPaletteCount > PNG_PALETTE_MAX_ENTRIES)
        {   /* An index is at most 8 bits, so entries past 256 can   */
            /* never be named by anything.                           */
            Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: PLTE declares %d entries, more than the 256 an index can reach", iPaletteCount);
            return(FALSE);
        }

        /* MORE ENTRIES THAN THE DEPTH CAN INDEX ARE ACCEPTED -- three    */
        /* in a one-bit image, say -- though the specification has a      */
        /* palette no longer than the depth allows.  stb accepts them     */
        /* too, testing only the 256 above, and an index cannot reach     */
        /* past its depth, so the surplus is never read and the picture   */
        /* is the one the file describes.                                 */
    }
    else
    {   /* No palette, so nothing to size the tRNS against below. */
        iPaletteCount = 0;
    }

    /*------------------------------------------------------------------------*/
    /* tRNS rules. Its length is determined by the color type, and            */
    /* the three cases are genuinely different chunks wearing one             */
    /* name.                                                                  */
    /*------------------------------------------------------------------------*/

    if (pTrns != 0 && hdrIn->PNGH_bHasAlpha)
    {   /* Color types 4 and 6 already carry alpha per pixel. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: a tRNS chunk is not allowed with color type %d, which already carries alpha", hdrIn->PNGH_iColorType);
        return(FALSE);
    }

    if (pTrns != 0 && hdrIn->PNGH_bIsPalettised &&
        iTrnsLength > iPaletteCount)
    {   /* One alpha per palette entry, and no more. FEWER is legal    */
        /* and common -- entries the chunk does not reach stay fully   */
        /* opaque -- which is why this is a maximum rather than an     */
        /* equality.                                                   */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: tRNS gives %d alphas for a palette of %d entries", iTrnsLength, iPaletteCount);
        return(FALSE);
    }

    if (pTrns != 0 && !hdrIn->PNGH_bIsPalettised &&
        iTrnsLength != (hdrIn->PNGH_iSamplesPerPixel * 2))
    {   /* One 16-BIT value per channel, so two bytes for grayscale   */
        /* and six for truecolor -- and the width is 16 bits even     */
        /* when the image's samples are narrower, which is the part   */
        /* that surprises people. Any other length means the file     */
        /* disagrees with its own color type.                         */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: tRNS is %d bytes, but color type %d requires %d", iTrnsLength, hdrIn->PNGH_iColorType, (hdrIn->PNGH_iSamplesPerPixel * 2));
        return(FALSE);
    }

    /* A palette if the image needs one and a well-formed tRNS if it   */
    /* has one.                                                        */
    return(TRUE);
}

/*-----------------------------------------------------------------------------*/
/* Png_TryUnfilterImage:                                                       */
/*                                                                             */
/* Reverses the per-scanline filters and unpacks sub-byte samples,             */
/* turning the inflated stream into one byte or uint16_t per FILE SAMPLE.      */
/*                                                                             */
/* Transcoded from stb_image.h v2.30 (nothings/stb, commit 2c980bb5),          */
/* stbi__create_png_image_raw, taking its depth-1-to-8 paths where             */
/* the output channel count equals the file's. The alternating                 */
/* two-row workspace, the split of each filter into a first-pixel              */
/* loop and a rest-of-row loop, and the Paeth formulation are all              */
/* kept as they are there, so this function can be diffed against its          */
/* source.                                                                     */
/*                                                                             */
/* THE FILTER STEP IS ONE BYTE BELOW A DEPTH OF 8, NOT ONE PIXEL, and          */
/* that single line is what makes sub-byte images work. The filters            */
/* predict from "the pixel to the left", but when several samples              */
/* share a byte that pixel is a fraction of a byte away and there is           */
/* nothing to index. The specification's answer is that the step is            */
/* the pixel size in bytes ROUNDED UP TO ONE, so below depth 8 every           */
/* filter works byte by byte over the packed row and knows nothing             */
/* about where the sample boundaries fall. Unpacking happens after,            */
/* never before -- filtering the unpacked bytes would give different           */
/* and wrong answers.                                                          */
/*                                                                             */
/* THE PREVIOUS ROW IS THE RECONSTRUCTED ONE, NOT THE FILTERED ONE.            */
/* That is the single detail this whole function turns on. Every               */
/* prediction refers to bytes as they will be AFTER decoding, both             */
/* above and to the left, so the workspace has to hold the finished            */
/* previous scanline while the current one is still being built. Two           */
/* buffers, used alternately by row parity: row j writes into half             */
/* (j & 1) and reads half (~j & 1), which is where row j-1 landed.             */
/*                                                                             */
/* WHY THERE IS NO SPECIAL FIRST-ROW HANDLING, and why that is not a           */
/* deviation. Row 0 has no row above it, so every prediction must              */
/* treat the bytes above as zero. stb cannot simply do that: its               */
/* workspace comes from malloc and holds whatever was there before,            */
/* so it carries a first_row_filter table that rewrites the five               */
/* filters into equivalents that never read the row above -- Up                */
/* becomes None, Paeth becomes Sub, Average becomes a synthetic sixth          */
/* filter. Here the caller's workspace is zero-filled first, so the row above  */
/* genuinely IS all zeroes and the ordinary five filters already               */
/* produce the right answer. The equivalences stb's table encodes are          */
/* the proof: with b = 0, Up gives raw + 0 = None; with b = c = 0,             */
/* Paeth returns a, which is Sub; with b = 0, Average's (a + 0) >> 1           */
/* is stb's avg_first. Same output, one fewer table, and no synthetic          */
/* filter constant that does not exist in the specification.                   */
/*                                                                             */
/* Arguments:                                                                  */
/*     arrRaw           : The inflated stream: for each scanline, one          */
/*                        filter byte then iPackedRowBytes filtered            */
/*                        bytes. Must hold at least that much; the             */
/*                        caller checks.                                       */
/*     iRawOffset       : Where in arrRaw this image's first filter            */
/*                        byte sits. Zero for a whole image; for an            */
/*                        Adam7 pass, wherever the preceding passes            */
/*                        ended.                                               */
/*     hdrIn            : The parsed IHDR, for the depth, the color            */
/*                        type and the samples per pixel. NOT for the          */
/*                        geometry -- see iWidth and iHeight.                  */
/*     iWidth           : Width IN THIS CALL, which is the image's             */
/*                        width for a whole image and the pass's own           */
/*                        width for an Adam7 pass.                             */
/*     iHeight          : Likewise the row count for this call.                */
/*     iPackedRowBytes  : Bytes per scanline in the FILE, which is             */
/*                        the row's bit count rounded up. Computed by          */
/*                        the caller, which needs it anyway to size            */
/*                        the inflate cap.                                     */
/*     arrWorkIo        : The caller's two-row workspace, two scanlines of     */
/*                        iPackedRowBytes or more; zeroed here, then           */
/*                        overwritten.  The caller checks its length.          */
/*     arrDest8Io       : Receives one byte per FILE SAMPLE at every           */
/*                        depth from 1 to 8, row major with no                 */
/*                        padding -- grey levels or palette indices            */
/*                        or color channels, not necessarily                   */
/*                        finished pixels. Null at depth 16.                   */
/*     arrDest16Io      : The same, one uint16_t per sample, at depth          */
/*                        16. Null at every other depth. Exactly one           */
/*                        of the two destinations is non-null.                 */
/*     sReason          : Receives "" or which scanline was bad; truncating    */
/*                        the text never changes the answer.                   */
/*                                                                             */
/* Returns:                                                                    */
/*     int : TRUE when every scanline was reconstructed; FALSE for a bad       */
/*           filter type.  Nothing is allocated.                               */
/*-----------------------------------------------------------------------------*/

static int Png_TryUnfilterImage(const uint8_t arrRaw[], int iRawOffset,
                                const PNGH_strctHeader *hdrIn, int iWidth,
                                int iHeight, int iPackedRowBytes, uint8_t arrWorkIo[],
                                uint8_t arrDest8Io[], uint16_t arrDest16Io[],
                                char sReason[])
{
    uint8_t *pWork;
    int iFilterBytes;
    int iSamplesPerRow;
    int iCur;
    int iPrior;
    int iDest;
    int iRawPos;
    int iFilter;
    int j;
    int k;

    /* The caller's two-row workspace, used in place. */
    pWork = arrWorkIo;

    /* Stays "" unless the refusal below replaces it. */
    Png_SetReason(sReason, IMG_REASON_BYTES, "");

    /* What a finished row holds in the destination: one per sample. */
    iSamplesPerRow = iWidth * hdrIn->PNGH_iSamplesPerPixel;

    if (hdrIn->PNGH_iBitDepth < 8)
    {   /* Several samples share a byte, so the pixel to the left is    */
        /* not a whole number of bytes away; the specification's left   */
        /* neighbour is then the byte immediately before, so the step   */
        /* is one byte and the filters work over                        */
        /* packed bytes without knowing where samples begin.            */
        iFilterBytes = 1;
    }
    else if (hdrIn->PNGH_iBitDepth == 16)
    {   /* TWO bytes per sample, so a pixel is twice its sample         */
        /* count. The filters themselves are unchanged -- they work     */
        /* on BYTES and always have, and a 16-bit sample is simply      */
        /* two neighbouring bytes that get filtered independently       */
        /* against the two bytes one pixel to the left. Only the        */
        /* STEP changes for filtering; the filter recurrences are       */
        /* independent of sample depth. Final unpacking still selects   */
        /* the destination width.                                       */
        iFilterBytes = hdrIn->PNGH_iSamplesPerPixel * 2;
    }
    else
    {   /* One byte per sample, so a pixel is its sample count. */
        iFilterBytes = hdrIn->PNGH_iSamplesPerPixel;
    }

    /* Two scanlines of workspace, zero-filled, which is what makes   */
    /* row 0's "row above" correct without a special case: a reused   */
    /* workspace holds the last image's or pass's rows until then.    */
    memset(pWork, 0, (size_t)(iPackedRowBytes * 2) * sizeof(pWork[0]));

    /* The stream cursor starts at this image or pass's first filter byte. */
    iRawPos = iRawOffset;

    for (j = 0; j < iHeight; j++)
    {   /* One scanline per iteration. The halves swap roles every   */
        /* row so the finished previous row is always readable.      */
        iCur   = (j & 1) * iPackedRowBytes;
        iPrior = (int)((~(uint32_t)j) & UINT32_C(1)) * iPackedRowBytes;
        iDest  = j * iSamplesPerRow;

        /* The row's filter byte, ahead of its data. */
        iFilter = (int)arrRaw[iRawPos];
        iRawPos = iRawPos + 1;

        if (iFilter > PNG_FILTER_PAETH)
        {   /* Only five filter types are defined, and a sixth value   */
            /* means the stream is not what IHDR said it was. Refuse   */
            /* rather than guessing which filter was meant.            */
            Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: scanline %d declares filter type %d, which is not 0 to 4", j, iFilter);
            return(FALSE);
        }

        if (iFilter == PNG_FILTER_NONE)
        {   /* No prediction at all: the bytes are already the          */
            /* samples, so this is a straight copy into the             */
            /* workspace, which the next row may need as its "above".   */
            memcpy(pWork + (iCur), arrRaw + (iRawPos),
                   (size_t)(iPackedRowBytes) * sizeof(pWork[0]));
        }
        else if (iFilter == PNG_FILTER_SUB)
        {   /* Predict from the pixel to the left. The first pixel of   */
            /* the row has nothing to its left, so its bytes stand as   */
            /* they are -- that is the first-pixel copy, and it is      */
            /* why the second loop starts at iFilterBytes.              */
            memcpy(pWork + (iCur), arrRaw + (iRawPos),
                   (size_t)(iFilterBytes) * sizeof(pWork[0]));

            for (k = iFilterBytes; k < iPackedRowBytes; k++)
            {   /* Add back the already-reconstructed byte one whole   */
                /* pixel to the left, within this same row.            */
                pWork[iCur + k] = (uint8_t)((arrRaw[iRawPos + k] +
                    pWork[iCur + k - iFilterBytes]) & 0xFF);
            }
        }
        else if (iFilter == PNG_FILTER_UP)
        {   /* Predict from the byte directly above. No first-pixel     */
            /* special case: every byte in the row has one above it,    */
            /* and on row 0 that is the zeroed half of the workspace.   */
            for (k = 0; k < iPackedRowBytes; k++)
            {   /* Add back the finished byte from the previous row. */
                pWork[iCur + k] = (uint8_t)((arrRaw[iRawPos + k] +
                    pWork[iPrior + k]) & 0xFF);
            }
        }
        else if (iFilter == PNG_FILTER_AVERAGE)
        {   /* Predict from the mean of left and above, rounded DOWN.   */
            /* The floor matters: the encoder used the same floor, so   */
            /* rounding differently here would drift by a unit per      */
            /* byte and produce an image that looks almost right.       */
            for (k = 0; k < iFilterBytes; k++)
            {   /* First pixel: nothing to the left, so the mean is   */
                /* of the above byte and zero.                        */
                pWork[iCur + k] = (uint8_t)((arrRaw[iRawPos + k] +
                    (pWork[iPrior + k] >> 1)) & 0xFF);
            }

            for (k = iFilterBytes; k < iPackedRowBytes; k++)
            {   /* Both neighbours present. The sum is taken in int     */
                /* before the shift: two bytes can sum past 255 and a   */
                /* byte-width add would wrap before the halving.        */
                pWork[iCur + k] = (uint8_t)((arrRaw[iRawPos + k] +
                    (((int)pWork[iPrior + k] +
                      (int)pWork[iCur + k - iFilterBytes]) >> 1)) & 0xFF);
            }
        }
        else
        {   /* Paeth: predict with whichever of left, above and      */
            /* above-left is closest to left + above - above-left.   */
            for (k = 0; k < iFilterBytes; k++)
            {   /* First pixel: left and above-left are both zero,   */
                /* and Paeth(0, b, 0) is b, so this reduces to Up.   */
                pWork[iCur + k] = (uint8_t)((arrRaw[iRawPos + k] +
                    pWork[iPrior + k]) & 0xFF);
            }

            for (k = iFilterBytes; k < iPackedRowBytes; k++)
            {   /* All three neighbours present. */
                pWork[iCur + k] = (uint8_t)((arrRaw[iRawPos + k] +
                    Png_PaethPredictor((int)pWork[iCur + k - iFilterBytes], (int)pWork[iPrior + k], (int)pWork[iPrior + k - iFilterBytes])) & 0xFF);
            }
        }

        /* Step past this scanline's filtered bytes. The filter byte   */
        /* was consumed separately above.                              */
        iRawPos = iRawPos + iPackedRowBytes;

        if (hdrIn->PNGH_iBitDepth == 8)
        {   /* One byte per sample already, so the reconstructed row   */
            /* IS the output row and nothing needs unpacking.          */
            memcpy(arrDest8Io + (iDest), pWork + (iCur),
                   (size_t)(iSamplesPerRow) * sizeof(arrDest8Io[0]));
        }
        else if (hdrIn->PNGH_iBitDepth == 16)
        {   /* Two bytes per sample, big-endian on the wire, joined   */
            /* into host-order uint16_t samples here.                 */
            Png_CombineWideRow(pWork, iCur, arrDest16Io, iDest, iSamplesPerRow);
        }
        else
        {   /* Samples narrower than a byte, packed several to a   */
            /* byte, most significant first.                       */
            Png_ExpandPackedRow(pWork, iCur, arrDest8Io, iDest, iSamplesPerRow, hdrIn->PNGH_iBitDepth, hdrIn->PNGH_iColorType);
        }
    }

    /* Every scanline reconstructed, and unpacked where it needed it; the   */
    /* workspace stays the caller's.                                        */
    return(TRUE);
}

/*------------------------------------------------------------------------------*/
/* Png_Adam7PassWidth:                                                          */
/*                                                                              */
/* How many pixels across one interlace pass is, for a given image              */
/* width.                                                                       */
/*                                                                              */
/* The arithmetic is a ceiling divide of the pixels the pass's grid             */
/* reaches. It can legitimately come out ZERO -- pass 1 starts at               */
/* column 4, so an image three pixels wide has no pass-1 columns at             */
/* all -- and a zero here means the pass is absent from the stream              */
/* entirely rather than present and empty.                                      */
/*                                                                              */
/* THE NUMERATOR CANNOT GO NEGATIVE, though its first subtraction can (a        */
/* width of 1 less an origin of 4 is -3), which is worth knowing because        */
/* C99 integer division truncates toward zero and would give the wrong          */
/* answer for a negative numerator. The largest origin is 4 and it pairs with a */
/* spacing of 8, so its numerator's least is 1 - 4 + 8 - 1, which is            */
/* 4; the other pairings with an origin, 2 by 4 and 1 by 2, reach 2             */
/* and 1, and none goes below zero.                                             */
/*                                                                              */
/* Arguments:                                                                   */
/*     iWidth : the full image width in pixels, at least 1.                     */
/*     iPass  : 0 to 6.                                                         */
/*                                                                              */
/* Returns:                                                                     */
/*     int : pixels across in this pass; 0 when the pass is absent.             */
/*------------------------------------------------------------------------------*/

static int Png_Adam7PassWidth(int iWidth, int iPass)
{
    /* Ceiling divide over the columns this pass's grid lands on. */
    return((iWidth - PNG_arrAdam7Xorig[iPass] + PNG_arrAdam7Xspacing[iPass] - 1) /
           PNG_arrAdam7Xspacing[iPass]);
}

/*----------------------------------------------------------------------------*/
/* Png_Adam7PassHeight:                                                       */
/*                                                                            */
/* How many rows one interlace pass has, for a given image height.            */
/* The same ceiling divide as Png_Adam7PassWidth, on the other axis,          */
/* and it can be zero for the same reason.                                    */
/*                                                                            */
/* Written as its own function rather than folded into a shared               */
/* helper taking four table references, because two three-line                */
/* functions read better at the call site than one that needs its             */
/* arguments decoded.                                                         */
/*                                                                            */
/* Arguments:                                                                 */
/*     iHeight : the full image height in pixels, at least 1.                 */
/*     iPass   : 0 to 6.                                                      */
/*                                                                            */
/* Returns:                                                                   */
/*     int : rows in this pass; 0 when the pass is absent.                    */
/*----------------------------------------------------------------------------*/

static int Png_Adam7PassHeight(int iHeight, int iPass)
{
    /* Ceiling divide over the rows this pass's grid lands on. */
    return((iHeight - PNG_arrAdam7Yorig[iPass] + PNG_arrAdam7Yspacing[iPass] - 1) /
           PNG_arrAdam7Yspacing[iPass]);
}

/*----------------------------------------------------------------------------*/
/* Png_Adam7RawLength:                                                        */
/*                                                                            */
/* How many bytes an interlaced image's inflated stream must hold:            */
/* the sum over the seven passes of each one's packed rows plus its           */
/* filter bytes.                                                              */
/*                                                                            */
/* EMPTY PASSES CONTRIBUTE NOTHING, not even the one filter byte a            */
/* zero-width row might seem to need. Counting them would make this           */
/* figure too large, and since the decoder passes it to                       */
/* the ZLIB module as the inflate CAP rather than as a hint, too              */
/* large means a real file is refused for being too short.                    */
/*                                                                            */
/* Returns int64_t for the reason Png_TryPlanDecode computes its figure       */
/* in int64_t: the products involved overflow an int well below the           */
/* dimension cap IHDR validation allows.                                      */
/*                                                                            */
/* Arguments:                                                                 */
/*     hdrIn : the parsed IHDR.                                               */
/*                                                                            */
/* Returns:                                                                   */
/*     int64_t : total bytes across all seven passes.                         */
/*----------------------------------------------------------------------------*/

static int64_t Png_Adam7RawLength(const PNGH_strctHeader *hdrIn)
{
    int64_t lTotal;
    int64_t lPassRowBytes;
    int iPassWidth;
    int iPassHeight;
    int p;

    /* The sum starts empty. */
    lTotal = 0L;

    for (p = 0; p < PNG_ADAM7_PASSES; p++)
    {   /* One pass per iteration. */
        iPassWidth  = Png_Adam7PassWidth(hdrIn->PNGH_iWidth, p);
        iPassHeight = Png_Adam7PassHeight(hdrIn->PNGH_iHeight, p);

        if (iPassWidth <= 0 || iPassHeight <= 0)
        {   /* Absent from the stream; contributes not one byte. */
            continue;
        }

        /* The pass's own packed row width, padded to a byte on its   */
        /* own account rather than on the image's.                    */
        lPassRowBytes = (((int64_t)iPassWidth * (int64_t)hdrIn->PNGH_iSamplesPerPixel *
                          (int64_t)hdrIn->PNGH_iBitDepth) + 7L) / 8L;

        /* Each row is that plus its filter byte. */
        lTotal = lTotal + ((lPassRowBytes + 1L) * (int64_t)iPassHeight);
    }

    /* What the whole seven-pass stream must inflate to, exactly. */
    return(lTotal);
}

/*----------------------------------------------------------------------------*/
/* Png_TryDeinterlace:                                                        */
/*                                                                            */
/* Decodes the seven Adam7 passes and scatters them into one dense            */
/* image.                                                                     */
/*                                                                            */
/* Transcoded from stb_image.h v2.30 (nothings/stb, commit 2c980bb5),         */
/* the de-interlacing half of stbi__create_png_image.                         */
/*                                                                            */
/* THE UNFILTERING IS NOT REIMPLEMENTED HERE. Each pass is a small            */
/* complete image in its own right -- its own width, its own padding,         */
/* its own filter byte per row -- so it goes through exactly the same         */
/* Png_TryUnfilterImage every non-interlaced file uses, told the              */
/* pass's geometry instead of the image's. That is why sub-byte               */
/* packing and 16-bit joining need no interlace-specific work at all:         */
/* both already happen inside that function and are therefore                 */
/* per-pass automatically.                                                    */
/*                                                                            */
/* THE SCATTER IS SEPARATE FROM THE UNFILTER, DELIBERATELY. It would          */
/* be possible to write each reconstructed row straight into its              */
/* scattered positions and skip the pass buffer. It would also mean           */
/* the filter loop knowing about interlacing, which is precisely the          */
/* coupling that makes interlaced decoders hard to read -- and the            */
/* filters must see the pass's rows CONTIGUOUSLY anyway, because each         */
/* row predicts from the reconstructed row above it IN THE PASS, not          */
/* in the finished image.                                                     */
/*                                                                            */
/* THE PASS BUFFER IS THE CALLER's, one for all seven: each pass's dense      */
/* samples are unfiltered into it and scattered out before the next pass      */
/* overwrites it, so it need only hold the largest pass                       */
/* (Png_DecodeWorkSizes says which, and how many samples).                    */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrRaw       : The whole inflated stream, all passes.                  */
/*     hdrIn        : The parsed IHDR.                                        */
/*     arrWorkIo    : The caller's two-row workspace, two of the image's      */
/*                    scanlines or more (a pass's rows are never wider).      */
/*     arrPass8Io   : The caller's pass buffer at depths 1 to 8, the largest  */
/*                    pass's samples or more; null at depth 16.               */
/*     arrPass16Io  : The same at depth 16; null otherwise.  The caller       */
/*                    checks each length.                                     */
/*     arrDest8Io   : Receives one byte per file sample at depths 1           */
/*                    to 8; null at depth 16.                                 */
/*     arrDest16Io  : Receives one uint16_t per file sample at depth          */
/*                    16; null otherwise. Exactly one is non-null.            */
/*     sReason      : Receives "" or what went wrong, naming the pass;        */
/*                    truncating the text never changes the answer.           */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when all seven passes decoded and landed; FALSE for a bad   */
/*           filter type, sReason naming the pass.  Nothing is allocated.     */
/*----------------------------------------------------------------------------*/

static int Png_TryDeinterlace(const uint8_t arrRaw[], const PNGH_strctHeader *hdrIn,
                              uint8_t arrWorkIo[], uint8_t arrPass8Io[], uint16_t arrPass16Io[],
                              uint8_t arrDest8Io[], uint16_t arrDest16Io[],
                              char sReason[])
{
    char sPrefix[PNG_REASON_PREFIX_SIZE];
    uint8_t *pPass8;
    uint16_t *pPass16;
    int iSamples;
    int iPassWidth;
    int iPassHeight;
    int iPassRowBytes;
    int iRawPos;
    int iOutX;
    int iOutY;
    int iSrcBase;
    int iDstBase;
    int p;
    int i;
    int j;
    int k;

    /* The caller's pass buffer, in whichever width the samples are:   */
    /* exactly one of the two is non-null, as for the destination.     */
    pPass8 = arrPass8Io;
    pPass16 = arrPass16Io;

    /* The stream starts at pass 0, whichever that turns out to be. */
    Png_SetReason(sReason, IMG_REASON_BYTES, "");
    iSamples = hdrIn->PNGH_iSamplesPerPixel;
    iRawPos  = 0;

    for (p = 0; p < PNG_ADAM7_PASSES; p++)
    {   /* One pass per iteration, in stream order. */
        iPassWidth  = Png_Adam7PassWidth(hdrIn->PNGH_iWidth, p);
        iPassHeight = Png_Adam7PassHeight(hdrIn->PNGH_iHeight, p);

        if (iPassWidth <= 0 || iPassHeight <= 0)
        {   /* Absent from the stream. Skipping WITHOUT advancing      */
            /* iRawPos is the whole of the correctness here: consume   */
            /* so much as a filter byte for a pass that was never      */
            /* written and every later pass reads shifted data.        */
            continue;
        }

        /* The pass's own packed row width. Padding is per pass, not   */
        /* per image, which is what makes sub-byte interlacing         */
        /* different from sub-byte anything else.                      */
        iPassRowBytes = ((iPassWidth * iSamples * hdrIn->PNGH_iBitDepth) + 7) / 8;

        /* The pass unfiltered into the front of the caller's pass buffer,   */
        /* whatever the earlier passes left there.                           */
        if (!Png_TryUnfilterImage(arrRaw, iRawPos, hdrIn, iPassWidth, iPassHeight, iPassRowBytes, arrWorkIo,
                                  pPass8, pPass16, sReason))
        {   /* Name the pass: "scanline 3" means something different   */
            /* in each of seven sub-images, and without the pass       */
            /* number the message sends the reader to the wrong row.   */
            Png_SetReason(sPrefix, (int)sizeof(sPrefix), "PNG: interlace pass %d: ", p);
            Png_PrefixReason(sReason, IMG_REASON_BYTES, sPrefix);
            return(FALSE);
        }

        /*--------------------------------------------------------------------*/
        /* Scatter this pass's dense pixels to the positions its grid         */
        /* names in the finished image.                                       */
        /*--------------------------------------------------------------------*/

        for (j = 0; j < iPassHeight; j++)
        {   /* One pass row per iteration: its row in the image. */
            iOutY = (j * PNG_arrAdam7Yspacing[p]) + PNG_arrAdam7Yorig[p];

            for (i = 0; i < iPassWidth; i++)
            {   /* One pass pixel per iteration: its column in the image. */
                iOutX = (i * PNG_arrAdam7Xspacing[p]) + PNG_arrAdam7Xorig[p];

                /* Where its samples are, and where they go. */
                iSrcBase = ((j * iPassWidth) + i) * iSamples;
                iDstBase = ((iOutY * hdrIn->PNGH_iWidth) + iOutX) * iSamples;

                for (k = 0; k < iSamples; k++)
                {   /* Whole pixels move, one sample at a time. */
                    if (pPass16 != 0)
                    {   /* Sixteen-bit. */
                        arrDest16Io[iDstBase + k] = pPass16[iSrcBase + k];
                    }
                    else
                    {   /* Eight bits or fewer, already widened. */
                        arrDest8Io[iDstBase + k] = pPass8[iSrcBase + k];
                    }
                }
            }
        }

        /* Step over exactly what this pass occupied: its rows and   */
        /* their filter bytes, and nothing else.                     */
        iRawPos = iRawPos + ((iPassRowBytes + 1) * iPassHeight);
    }

    /* Seven passes read in order and every pixel placed; the pass buffer   */
    /* and the workspace stay the caller's.                                 */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Png_DecodeWorkSizes:                                                       */
/*                                                                            */
/* The two working buffers a decode needs beyond its streams and staging:     */
/* the unfilter's two-row workspace and, for an Adam7 file, the pass buffer,  */
/* sized for the largest pass.  One place works both out, so the measure      */
/* that names them and the allocating cover that makes them agree.            */
/*                                                                            */
/* Arguments:                                                                 */
/*     hdrIn           : The parsed, validated IHDR.                          */
/*     iPackedRowBytes : The image's packed scanline bytes (no filter byte).  */
/*     piWorkBytes     : Receives the workspace's bytes, two scanlines.       */
/*     piPassSamples   : Receives the largest pass's samples (8- or 16-bit,   */
/*                       by the depth), or 0 for a file not interlaced.       */
/*     piLargestPass   : Receives that pass's number, or -1.                  */
/*                                                                            */
/* Returns:                                                                   */
/*     void            : The three figures; a validated header's every        */
/*                       product fits an int (the image's own samples do,     */
/*                       and a pass holds fewer).                             */
/*----------------------------------------------------------------------------*/
static void Png_DecodeWorkSizes(const PNGH_strctHeader *hdrIn, int iPackedRowBytes,
                                int *piWorkBytes, int *piPassSamples,
                                int *piLargestPass)
{
    int iPassWidth;
    int iPassHeight;
    int iSamples;
    int p;

    /* Two scanlines: a pass's rows are never wider than the image's. */
    *piWorkBytes = iPackedRowBytes * 2;
    *piPassSamples = 0;
    *piLargestPass = -1;

    if (hdrIn->PNGH_iInterlace != PNG_INTERLACE_ADAM7)
    {   /* Not interlaced: the unfilter writes straight to the staging. */
        return;
    }

    for (p = 0; p < PNG_ADAM7_PASSES; p++)
    {   /* One pass per iteration: its dense samples, kept if the most. */
        iPassWidth  = Png_Adam7PassWidth(hdrIn->PNGH_iWidth, p);
        iPassHeight = Png_Adam7PassHeight(hdrIn->PNGH_iHeight, p);

        if (iPassWidth <= 0 || iPassHeight <= 0)
        {   /* Absent from the stream: it needs no room. */
            continue;
        }

        /* A pass's samples, one for each of its pixels' samples. */
        iSamples = iPassWidth * iPassHeight * hdrIn->PNGH_iSamplesPerPixel;

        if (iSamples > *piPassSamples)
        {   /* The largest so far. */
            *piPassSamples = iSamples;
            *piLargestPass = p;
        }
    }
}

/*------------------------------------------------------------------------------*/
/* Png_CombineWideRow:                                                          */
/*                                                                              */
/* Joins one reconstructed scanline of 16-bit samples from pairs of             */
/* big-endian bytes into host-order uint16_t samples.                           */
/*                                                                              */
/* Transcoded from the depth-16 branch of stb_image.h's                         */
/* stbi__create_png_image_raw, which does the same shift-and-or.                */
/*                                                                              */
/* THE BYTE ORDER IS THE FILE'S, NOT THE MACHINE'S. PNG is big-endian           */
/* throughout, so the high byte comes first, and the join has to be             */
/* written out rather than done by reinterpreting memory. With valid alignment  */
/* and type access, reinterpreting the bytes as uint16_t samples gives the      */
/* right byte order on a big-endian machine and a byte-swapped image on         */
/* every machine this library actually runs on.  The swap changes every sample  */
/* whose two bytes differ and leaves alone one whose bytes are equal (0x8080),  */
/* so a test image widened from 8 bits by multiplying by 257, every level of    */
/* that equal-byte form, passes while a true 16-bit image comes out wrong --    */
/* the worst way round for noticing it.                                         */
/*                                                                              */
/* NO SCALING HAPPENS HERE. A 16-bit sample already fills the range             */
/* the uint16_t array carries, so unlike the sub-byte path there is             */
/* nothing to widen -- which is also why the depth-scale table has no           */
/* entry at index 16 and must not be consulted for this depth.                  */
/*                                                                              */
/* Arguments:                                                                   */
/*     arrWork       : The workspace holding the reconstructed row.             */
/*     iWorkOffset   : Index of that row's first byte in arrWork.               */
/*     arrDestIo     : Receives the joined samples.                             */
/*     iDestOffset   : Index of the row's first sample in arrDestIo.            */
/*     iSampleCount  : Samples in the row: width times samples per              */
/*                     pixel. The row occupies twice this many bytes.           */
/*                                                                              */
/* Returns:                                                                     */
/*     void : nothing; the row is written into arrDestIo.                       */
/*------------------------------------------------------------------------------*/

static void Png_CombineWideRow(const uint8_t arrWork[], int iWorkOffset,
                               uint16_t arrDestIo[], int iDestOffset, int iSampleCount)
{
    int iIn;
    int i;

    /* The input walks two bytes for each sample written. */
    iIn = iWorkOffset;

    for (i = 0; i < iSampleCount; i++)
    {   /* High byte first, low byte second, as PNG stores every   */
        /* multi-byte value.                                       */
        arrDestIo[iDestOffset + i] = (uint16_t)((((int)arrWork[iIn]) << 8) |
                                               ((int)arrWork[iIn + 1]));
        iIn = iIn + 2;
    }
}

/*----------------------------------------------------------------------------*/
/* Png_ExpandPackedRow:                                                       */
/*                                                                            */
/* Unpacks one reconstructed scanline of sub-byte samples into one            */
/* byte per sample, scaling grayscale levels to fill 0 to 255 and             */
/* leaving palette indices alone.                                             */
/*                                                                            */
/* Transcoded from stb_image.h's depth-4, depth-2 and depth-1                 */
/* branches inside stbi__create_png_image_raw, keeping its                    */
/* shift-and-consume shape: take a byte when the sample index says a          */
/* new one is due, use its top bits, then shift the byte left so the          */
/* next sample is on top again.                                               */
/*                                                                            */
/* SAMPLES ARE PACKED MOST SIGNIFICANT FIRST, which is why the value          */
/* is taken from the TOP of the byte and the byte is shifted LEFT.            */
/* The leftmost pixel of a row lives in the high bits of the first            */
/* byte, not the low ones, and a decoder that read from the bottom            */
/* would return every group of pixels in reverse order -- an image            */
/* that looks almost plausible, which is the worst kind of wrong.             */
/*                                                                            */
/* THE TRAILING BITS OF THE LAST BYTE ARE SIMPLY NOT VISITED. A row           */
/* of five 1-bit pixels occupies one byte with three bits of padding;         */
/* the loop runs to the sample count, not to the byte count, so the           */
/* padding is read in with the last byte and then shifted away unused.        */
/* It still had to be filtered, which is why the packed width and not the     */
/* sample count governs everything above this point.                          */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrWork      : The workspace holding the reconstructed row.            */
/*     iWorkOffset  : Index of that row's first byte in arrWork.              */
/*     arrDestIo    : Receives the unpacked samples.                          */
/*     iDestOffset  : Index of the row's first sample in arrDestIo.           */
/*     iSampleCount : Samples in the row: width times samples per             */
/*                    pixel.                                                  */
/*     iBitDepth    : 1, 2 or 4. Depth 8 never reaches here.                  */
/*     iColorType   : Decides whether the values are light levels to          */
/*                    be scaled or palette indices to be left alone.          */
/*                                                                            */
/* Returns:                                                                   */
/*     void : nothing; the row is written into arrDestIo.                     */
/*----------------------------------------------------------------------------*/

static void Png_ExpandPackedRow(const uint8_t arrWork[], int iWorkOffset,
                                uint8_t arrDestIo[], int iDestOffset, int iSampleCount,
                                int iBitDepth, int iColorType)
{
    int iScale;
    int iIn;
    int iByte;
    int i;

    if (iColorType == PNG_COLOR_PALETTE)
    {   /* An index names an entry; scaling it would look up an        */
        /* entirely different color, so it is carried through as-is.   */
        iScale = 1;
    }
    else
    {   /* A grayscale level, widened by bit replication so that the   */
        /* depth's maximum becomes 255 exactly.                        */
        iScale = (int)PNG_arrDepthScale[iBitDepth];
    }

    /* The first sample of each branch below takes the first byte. */
    iIn = iWorkOffset;
    iByte = 0;

    if (iBitDepth == 4)
    {   /* Two samples per byte. */
        for (i = 0; i < iSampleCount; i++)
        {   /* Take a fresh byte on every even sample. */
            if ((i & 1) == 0)
            {   /* Start of a new packed byte. */
                iByte = (int)arrWork[iIn];
                iIn   = iIn + 1;
            }

            /* The top nibble is this sample; the shift brings the next. */
            arrDestIo[iDestOffset + i] = (uint8_t)((iScale * (iByte >> 4)) & 0xFF);
            iByte = (iByte << 4) & 0xFF;
        }
    }
    else if (iBitDepth == 2)
    {   /* Four samples per byte. */
        for (i = 0; i < iSampleCount; i++)
        {   /* Take a fresh byte every fourth sample. */
            if ((i & 3) == 0)
            {   /* Start of a new packed byte. */
                iByte = (int)arrWork[iIn];
                iIn   = iIn + 1;
            }

            /* The top two bits are this sample; the shift brings the next. */
            arrDestIo[iDestOffset + i] = (uint8_t)((iScale * (iByte >> 6)) & 0xFF);
            iByte = (iByte << 2) & 0xFF;
        }
    }
    else
    {   /* Depth 1: eight samples per byte. The caller never sends   */
        /* any other depth here, depths 8 and 16 having branches     */
        /* of their own in Png_TryUnfilterImage.                     */
        for (i = 0; i < iSampleCount; i++)
        {   /* Take a fresh byte every eighth sample. */
            if ((i & 7) == 0)
            {   /* Start of a new packed byte. */
                iByte = (int)arrWork[iIn];
                iIn   = iIn + 1;
            }

            /* The top bit is this sample; the shift brings the next. */
            arrDestIo[iDestOffset + i] = (uint8_t)((iScale * (iByte >> 7)) & 0xFF);
            iByte = (iByte << 1) & 0xFF;
        }
    }
}

/*----------------------------------------------------------------------------*/
/* Png_PaethPredictor:                                                        */
/*                                                                            */
/* The Paeth prediction: of the three neighbouring bytes, returns             */
/* whichever is closest to the initial estimate a + b - c.                    */
/*                                                                            */
/* Transcoded from stb_image.h's stbi__paeth, and it deliberately             */
/* keeps stb's formulation rather than the specification's. THE TWO           */
/* LOOK NOTHING ALIKE AND ARE THE SAME FUNCTION. The specification            */
/* computes p = a + b - c, then the three absolute distances                  */
/* |p - a|, |p - b| and |p - c|, and picks the smallest with ties             */
/* going to a then b. stb rearranges that into two comparisons                */
/* against a threshold, which has better data dependencies and admits         */
/* branch-free code.                                                          */
/*                                                                            */
/* Keeping stb's version means a misbehaving function can be diffed           */
/* against its source.                                                        */
/*                                                                            */
/* Arguments:                                                                 */
/*     iA : the byte one pixel to the left, already reconstructed.            */
/*     iB : the byte directly above, already reconstructed.                   */
/*     iC : the byte above and one pixel to the left.                         */
/*                                                                            */
/* Returns:                                                                   */
/*     int : whichever of iA, iB or iC the rule selects, 0 to 255.            */
/*----------------------------------------------------------------------------*/

static int Png_PaethPredictor(int iA, int iB, int iC)
{
    int iThresh;
    int iLo;
    int iHi;
    int iT0;
    int iT1;

    /* stb's single threshold, in place of the three distances. */
    iThresh = (iC * 3) - (iA + iB);

    if (iA < iB)
    {   /* a is the smaller of the two outer neighbours. */
        iLo = iA;
        iHi = iB;
    }
    else
    {   /* b is the smaller, or they are equal. */
        iLo = iB;
        iHi = iA;
    }

    if (iHi <= iThresh)
    {   /* The diagonal sits toward the larger neighbour, so the   */
        /* estimate a + b - c lands nearest the smaller.           */
        iT0 = iLo;
    }
    else
    {   /* Otherwise the diagonal is the candidate at this stage. */
        iT0 = iC;
    }

    if (iThresh <= iLo)
    {   /* The diagonal sits toward the smaller neighbour, so the   */
        /* estimate lands nearest the larger.                       */
        iT1 = iHi;
    }
    else
    {   /* Neither extreme applies; keep what the first test chose. */
        iT1 = iT0;
    }

    /* The selected neighbour, which the caller adds to the stored   */
    /* residual to recover the true sample.                          */
    return(iT1);
}

/*----------------------------------------------------------------------------*/
/* Png_DecodedChannelCount:                                                   */
/*                                                                            */
/* How many channels the DECODED image has, which is not always the           */
/* same as how many samples the file stores per pixel.                        */
/*                                                                            */
/* The two diverge in exactly two ways and this is the one place that         */
/* knows about either. A palettised file stores one sample -- an              */
/* index -- and means three channels, or four when tRNS has given the         */
/* palette entries alpha. A grayscale or truecolor file with a tRNS           */
/* chunk stores what it always stored and means one channel more,             */
/* because naming a transparent color is the same as carrying an              */
/* alpha channel that is everywhere either 0 or the sample's maximum          */
/* -- 255 at depths up to 8, 65535 at depth 16.                               */
/*                                                                            */
/* Arguments:                                                                 */
/*     hdrIn    : the parsed IHDR.                                            */
/*     bHasTrns : whether a tRNS chunk was present.                           */
/*                                                                            */
/* Returns:                                                                   */
/*     int : channels in the decoded buffer: 1, 2, 3 or 4.                    */
/*----------------------------------------------------------------------------*/

static int Png_DecodedChannelCount(const PNGH_strctHeader *hdrIn, int bHasTrns)
{
    if (hdrIn->PNGH_bIsPalettised)
    {   /* Indices resolve to colors; whether alpha comes with them   */
        /* is the only question.                                      */
        if (bHasTrns)
        {   /* A tRNS chunk is present, whatever alphas it holds. */
            return(IMG_CHANNELS_RGBA);
        }

        /* No tRNS, so every entry is opaque and alpha would carry no   */
        /* information at all.                                          */
        return(IMG_CHANNELS_RGB);
    }

    if (bHasTrns)
    {   /* Color type 0 or 2 -- types 4 and 6 cannot reach here,      */
        /* the scope check having refused tRNS alongside them -- so   */
        /* the file gains exactly one alpha channel.                  */
        return(hdrIn->PNGH_iSamplesPerPixel + 1);
    }

    /* Everything else: what the file stores is what it means. */
    return(hdrIn->PNGH_iSamplesPerPixel);
}

/*----------------------------------------------------------------------------*/
/* Png_BuildPaletteRgba:                                                      */
/*                                                                            */
/* Turns a PLTE chunk, and a tRNS chunk when there is one, into one           */
/* four-byte-per-entry table the expansion can read without caring            */
/* whether the image has transparency.                                        */
/*                                                                            */
/* ENTRIES tRNS DOES NOT REACH ARE OPAQUE, and that is a rule rather          */
/* than a convenience. A tRNS chunk for a palette may be SHORTER than         */
/* the palette -- an image whose first three entries are transparent          */
/* and whose remaining two hundred are not carries three bytes, not           */
/* two hundred and three -- and every entry past the end is fully             */
/* opaque by definition. Filling alpha with 255 first and overwriting         */
/* only what the chunk covers is how that falls out with no special           */
/* case, and it is what the declared source does.                             */
/*                                                                            */
/* Every length rule this depends on was checked by                           */
/* Png_TryCheckDecodeScope before the decode began. Allocation can still      */
/* fail; a null return reports that, and no partial table is handed back.     */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufPlte        : the PLTE data, a positive multiple of three bytes    */
/*                       long; never a null pointer here, the scope check     */
/*                       requiring a PLTE for a palettised image.             */
/*     mbufTrns        : the tRNS data, no longer than the entry count, or a  */
/*                       null pointer when there is none.                     */
/*     piEntryCountOut : receives how many entries the table holds.           */
/*                                                                            */
/* Returns:                                                                   */
/*     uint8_t * : a new table, four RGBA bytes per entry, the caller         */
/*                 freeing it; null when there is no memory for it.           */
/*----------------------------------------------------------------------------*/

static uint8_t *Png_BuildPaletteRgba(IMG_strctBytes mbufPlte,
                                     IMG_strctBytes mbufTrns,
                                     int *piEntryCountOut)
{
    uint8_t *pPlte;
    int iPlteLength;
    uint8_t *pTrns;
    int iTrnsLength;
    uint8_t *pPalette;
    int iEntries;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pPlte = mbufPlte.IMGBY_pData;
    iPlteLength = mbufPlte.IMGBY_iCount;
    pTrns = mbufTrns.IMGBY_pData;
    iTrnsLength = mbufTrns.IMGBY_iCount;

    /* The entry count stays 0 until the table is complete. */
    *piEntryCountOut = 0;

    /* The scope check proved the length divides evenly. */
    iEntries = iPlteLength / PNG_PALETTE_ENTRY_BYTES;

    /* The table, cleared; this function's until it is returned. */
    pPalette = calloc((size_t)(iEntries * PNG_RGBA_ENTRY_BYTES), sizeof(uint8_t));
    if (pPalette == 0)
    {   /* No memory for the table: null, which the caller reports. */
        return(0);
    }

    for (i = 0; i < iEntries; i++)
    {   /* Three bytes in, four bytes out, alpha fully opaque until   */
        /* and unless tRNS says otherwise below.                      */
        pPalette[(i * PNG_RGBA_ENTRY_BYTES)]     = pPlte[(i * PNG_PALETTE_ENTRY_BYTES)];
        pPalette[(i * PNG_RGBA_ENTRY_BYTES) + 1] = pPlte[(i * PNG_PALETTE_ENTRY_BYTES) + 1];
        pPalette[(i * PNG_RGBA_ENTRY_BYTES) + 2] = pPlte[(i * PNG_PALETTE_ENTRY_BYTES) + 2];
        pPalette[(i * PNG_RGBA_ENTRY_BYTES) + 3] = 255;
    }

    if (pTrns != 0)
    {   /* One alpha per entry, for as many entries as the chunk       */
        /* covers. Its length was checked against the entry count by   */
        /* the scope check, so this cannot run off the end.            */
        for (i = 0; i < iTrnsLength; i++)
        {   /* Replace the opaque default for this entry. */
            pPalette[(i * PNG_RGBA_ENTRY_BYTES) + 3] = pTrns[i];
        }
    }

    /* The caller's range test for every index needs this count. */
    (*piEntryCountOut) = iEntries;

    /* A table the expansion can index without further checks, other   */
    /* than that the index is in range.                                */
    return(pPalette);
}

/*--------------------------------------------------------------------------------*/
/* Png_TryExpandPalette:                                                          */
/*                                                                                */
/* Replaces every palette index with the color it names.                          */
/*                                                                                */
/* Transcoded from stb_image.h's stbi__expand_png_palette, with one               */
/* deliberate difference: AN INDEX BEYOND THE PALETTE IS REFUSED.                 */
/*                                                                                */
/* stb does not refuse it. Its palette is a 1024-byte array on the                */
/* stack, always big enough for any 8-bit index, so an out-of-range               */
/* index reads whatever happened to be in that memory and produces a              */
/* plausible-looking image built partly from stack contents. The upstream         */
/* reason for omitting a range check is not established. Here the index is        */
/* out of range because the FILE is wrong, and this library's contract is to      */
/* say so rather than to invent pixels.  The specification is explicit that       */
/* indices must be less than the palette length, so no correct encoder can        */
/* produce a file this rejects.                                                   */
/*                                                                                */
/* Arguments:                                                                     */
/*     arrIndices     : one index per pixel, row major; may be a longer reused    */
/*                      array.                                                    */
/*     iPixels        : the image's pixel count, whatever the array's length.     */
/*     arrPaletteRgba : four bytes per entry, from Png_BuildPaletteRgba.          */
/*     iEntryCount    : how many entries the palette holds.                       */
/*     iChannels      : three or four, from Png_DecodedChannelCount.              */
/*     arrDestIo      : receives iChannels bytes per pixel.                       */
/*     sReason        : receives "" or the first index out of range.              */
/*                                                                                */
/* Returns:                                                                       */
/*     int : TRUE resolves every index; FALSE names the first invalid pixel.      */
/*--------------------------------------------------------------------------------*/

static int Png_TryExpandPalette(const uint8_t arrIndices[], int iPixels,
                                const uint8_t arrPaletteRgba[], int iEntryCount,
                                int iChannels, uint8_t arrDestIo[],
                                char sReason[])
{
    int iIndex;
    int iSrc;
    int iDst;
    int i;

    /* The output starts at the image's first byte. */
    Png_SetReason(sReason, IMG_REASON_BYTES, "");
    iDst = 0;

    for (i = 0; i < iPixels; i++)
    {   /* One pixel per iteration; a palettised file stores exactly   */
        /* one sample per pixel, so iPixels indices are read -- the    */
        /* array may be a longer reused one, never walked past them.   */
        iIndex = (int)arrIndices[i];

        if (iIndex >= iEntryCount)
        {   /* The file names an entry its own palette does not have. */
            Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: pixel %d uses palette index %d but PLTE holds only %d entries", i, iIndex, iEntryCount);
            return(FALSE);
        }

        /* Where the entry sits in the four-byte-per-entry table. */
        iSrc = iIndex * PNG_RGBA_ENTRY_BYTES;

        /* Its red, green and blue, which every output pixel takes. */
        arrDestIo[iDst]     = arrPaletteRgba[iSrc];
        arrDestIo[iDst + 1] = arrPaletteRgba[iSrc + 1];
        arrDestIo[iDst + 2] = arrPaletteRgba[iSrc + 2];

        if (iChannels == IMG_CHANNELS_RGBA)
        {   /* tRNS gave the palette alpha, so carry it through. */
            arrDestIo[iDst + 3] = arrPaletteRgba[iSrc + 3];
        }

        /* On to the next output pixel. */
        iDst = iDst + iChannels;
    }

    /* Every index resolved to a real entry. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Png_ReadTransparentColor:                                                  */
/*                                                                            */
/* Reads the single fully-transparent color a tRNS chunk names for            */
/* color type 0 or 2, scaled into the same range the image's samples          */
/* were scaled into.                                                          */
/*                                                                            */
/* EVERY VALUE IS STORED AS SIXTEEN BITS, WHATEVER THE IMAGE'S DEPTH,         */
/* which is the part of this chunk that catches people out. A 4-bit           */
/* grayscale image still writes its transparent level as a two-byte           */
/* big-endian field; the PNG third edition's tRNS section says the            */
/* least significant bits are the ones used.                                  */
/*                                                                            */
/* AT DEPTH 16 THE VALUE IS USED WHOLE AND UNSCALED, which is what            */
/* the second branch below is for. Below 16 the samples were widened          */
/* on unpacking, so the transparent level has to be widened by the            */
/* SAME replication before it can be compared -- a 4-bit level of 5           */
/* has to become 5 times 0x11 here exactly as it did there. At depth          */
/* 16 no widening happened, both sides are already sixteen bits, and          */
/* scaling would be wrong twice over: the multiplier table does not           */
/* even have an entry at index 16, and the low-byte mask that suits           */
/* the narrow depths would discard eight bits of precision.                   */
/*                                                                            */
/* Getting this wrong in either direction is SILENT: the transparent          */
/* color simply matches nothing, the image comes back fully opaque,           */
/* and no error is raised anywhere.                                           */
/*                                                                            */
/* Not a Try function because it cannot fail: the chunk's length was          */
/* checked against the color type before the decode began.                    */
/*                                                                            */
/* Arguments:                                                                 */
/*     hdrIn      : the parsed IHDR.                                          */
/*     arrTrns    : the tRNS data, two bytes per channel.                     */
/*     aiColorOut : receives one whole or widened value per file channel;     */
/*                  the caller's array holds at least three ints, the most    */
/*                  needed.                                                   */
/*                                                                            */
/* Returns:                                                                   */
/*     void : nothing; aiColorOut holds one value per file channel.           */
/*----------------------------------------------------------------------------*/

static void Png_ReadTransparentColor(const PNGH_strctHeader *hdrIn,
                                     const uint8_t arrTrns[], int aiColorOut[])
{
    int iSamples;
    int iScale;
    int iValue;
    int k;

    /* One compare value per channel the file stores. */
    iSamples = hdrIn->PNGH_iSamplesPerPixel;

    if (hdrIn->PNGH_iBitDepth == 16)
    {   /* Whole sixteen-bit values, compared against samples that   */
        /* were never widened. No mask and no scale.                 */
        for (k = 0; k < iSamples; k++)
        {   /* Big-endian on the wire, as everywhere in PNG. */
            aiColorOut[k] = ((int)arrTrns[k * 2] << 8) | (int)arrTrns[(k * 2) + 1];
        }

        /* The color to compare unpacked samples against. */
        return;
    }

    /* The widening the samples themselves went through. */
    iScale = (int)PNG_arrDepthScale[hdrIn->PNGH_iBitDepth];

    for (k = 0; k < iSamples; k++)
    {   /* Sixteen bits big-endian per channel, masked to the image's    */
        /* own depth -- the PNG third edition's tRNS section has a       */
        /* decoder clear every bit above it before the value is used     */
        /* -- then scaled as the samples were.  stb masks to eight       */
        /* bits at every depth, which at 1, 2 and 4 bits lets a stray    */
        /* high bit give a color no widened sample can equal; at 8 the   */
        /* two masks are one.                                            */
        iValue = ((int)arrTrns[k * 2] << 8) | (int)arrTrns[(k * 2) + 1];
        iValue = iValue & ((1 << hdrIn->PNGH_iBitDepth) - 1);

        /* Widened by the depth's multiplier, kept to a byte. */
        aiColorOut[k] = (iValue * iScale) & 0xFF;
    }

    /* The color to compare unpacked samples against. */
    return;
}

/*----------------------------------------------------------------------------*/
/* Png_ApplyTransparentColor:                                                 */
/*                                                                            */
/* Copies the file's samples into the output and appends an alpha             */
/* channel that is 0 where the pixel is exactly the transparent               */
/* color and 255 everywhere else.                                             */
/*                                                                            */
/* Transcoded from stb_image.h's stbi__compute_transparency, which            */
/* does the same test in place on an image already widened with an            */
/* opaque alpha; here the copy and the test happen in one pass                */
/* because the widening has not been done yet.                                */
/*                                                                            */
/* THE ALPHA IS BINARY -- 0 OR 255, NEVER ANYTHING BETWEEN. tRNS on a         */
/* non-palettised image names one color and says it is invisible; it          */
/* has no way to express partial transparency, and a decoder that             */
/* produced a soft edge here would be inventing information. The              */
/* match must be exact across EVERY channel, which is why one                 */
/* differing channel is enough to make the pixel opaque.                      */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrSamples       : the unpacked file samples, row major; may be        */
/*                        longer than the image (a reused buffer).            */
/*     iPixels          : the image's pixel count: how many pixels are        */
/*                        walked, whatever the array's length.                */
/*     iSamplesPerPixel : 1 for grayscale, 3 for truecolor.                   */
/*     aiColor          : the transparent color, one value per channel,       */
/*                        already scaled.                                     */
/*     arrDestIo        : receives iSamplesPerPixel + 1 bytes per pixel.      */
/*                                                                            */
/* Returns:                                                                   */
/*     void : nothing; the image is written into arrDestIo.                   */
/*----------------------------------------------------------------------------*/

static void Png_ApplyTransparentColor(const uint8_t arrSamples[], int iPixels,
                                      int iSamplesPerPixel, const int aiColor[],
                                      uint8_t arrDestIo[])
{
    int bMatches;
    int iSrc;
    int iDst;
    int i;
    int k;

    /* Both walks start at the first pixel; the count is the image's,   */
    /* passed in, since the staging array may be a longer reused one.   */
    iSrc = 0;
    iDst = 0;

    for (i = 0; i < iPixels; i++)
    {   /* One pixel per iteration, a match until a channel differs. */
        bMatches = TRUE;

        for (k = 0; k < iSamplesPerPixel; k++)
        {   /* Copy the channel out and test it in the same pass, so   */
            /* the samples are read once rather than twice.            */
            arrDestIo[iDst + k] = arrSamples[iSrc + k];

            if ((int)arrSamples[iSrc + k] != aiColor[k])
            {   /* One differing channel is enough to make the pixel   */
                /* opaque; the match has to be exact.                  */
                bMatches = FALSE;
            }
        }

        if (bMatches)
        {   /* Exactly the color tRNS named: fully transparent. */
            arrDestIo[iDst + iSamplesPerPixel] = 0;
        }
        else
        {   /* Any other color: fully opaque. */
            arrDestIo[iDst + iSamplesPerPixel] = 255;
        }

        /* The output holds one sample more per pixel than the input. */
        iSrc = iSrc + iSamplesPerPixel;
        iDst = iDst + iSamplesPerPixel + 1;
    }
}

/*----------------------------------------------------------------------------*/
/* Png_ApplyTransparentColor16:                                               */
/*                                                                            */
/* The 16-bit form of Png_ApplyTransparentColor: copies the file's            */
/* samples into the output and appends an alpha channel that is 0             */
/* where the pixel is exactly the transparent color and 0xFFFF                */
/* everywhere else.                                                           */
/*                                                                            */
/* Transcoded from stb_image.h's stbi__compute_transparency16.                */
/*                                                                            */
/* A SEPARATE FUNCTION RATHER THAN A WIDTH ARGUMENT, and deliberately         */
/* so. The two differ in the array they write, the type they compare          */
/* and the value that means opaque, which is essentially all of them;         */
/* a single function taking both arrays would be two function bodies          */
/* sharing a brace and a loop counter. Keeping them apart also keeps          */
/* each one's indexing readable, which is where this kind of code             */
/* goes wrong.                                                                */
/*                                                                            */
/* THE OPAQUE VALUE IS 0xFFFF, NOT 0xFF. Writing 255 into a 16-bit            */
/* alpha channel produces a pixel that is very nearly invisible               */
/* rather than opaque -- an error that looks like a decode failure            */
/* of the COLOR channels when it is nothing of the kind. That is              */
/* what IMG_OPAQUE_16 exists for.                                             */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrSamples       : the unpacked file samples, row major; may be        */
/*                        longer than the image (a reused buffer).            */
/*     iPixels          : the image's pixel count: how many pixels are        */
/*                        walked, whatever the array's length.                */
/*     iSamplesPerPixel : 1 for grayscale, 3 for truecolor.                   */
/*     aiColor          : the transparent color, one whole 16-bit value per   */
/*                        channel, unscaled.                                  */
/*     arrDestIo        : receives iSamplesPerPixel + 1 samples per pixel.    */
/*                                                                            */
/* Returns:                                                                   */
/*     void : nothing; the image is written into arrDestIo.                   */
/*----------------------------------------------------------------------------*/

static void Png_ApplyTransparentColor16(const uint16_t arrSamples[], int iPixels,
                                        int iSamplesPerPixel, const int aiColor[],
                                        uint16_t arrDestIo[])
{
    int bMatches;
    int iSrc;
    int iDst;
    int i;
    int k;

    /* Both walks start at the first pixel; the count is the image's,   */
    /* passed in, since the staging array may be a longer reused one.   */
    iSrc = 0;
    iDst = 0;

    for (i = 0; i < iPixels; i++)
    {   /* One pixel per iteration, a match until a channel differs. */
        bMatches = TRUE;

        for (k = 0; k < iSamplesPerPixel; k++)
        {   /* Copy the channel out and test it in the same pass, so   */
            /* the samples are read once rather than twice.            */
            arrDestIo[iDst + k] = arrSamples[iSrc + k];

            if ((int)arrSamples[iSrc + k] != aiColor[k])
            {   /* One differing channel is enough to make the pixel   */
                /* opaque; the match has to be exact.                  */
                bMatches = FALSE;
            }
        }

        if (bMatches)
        {   /* Exactly the color tRNS named: fully transparent. */
            arrDestIo[iDst + iSamplesPerPixel] = 0;
        }
        else
        {   /* Any other color: fully opaque, at SIXTEEN bits. */
            arrDestIo[iDst + iSamplesPerPixel] = (uint16_t)IMG_OPAQUE_16;
        }

        /* The output holds one sample more per pixel than the input. */
        iSrc = iSrc + iSamplesPerPixel;
        iDst = iDst + iSamplesPerPixel + 1;
    }
}

/*----------------------------------------------------------------------------*/
/*                                                                            */
/*  ENCODE                                                                    */
/*                                                                            */
/*  Everything above this line reads a PNG. The following codec operations    */
/*  write one; the two reason helpers follow them. The lineage                */
/*  changes here: the decoder is transcoded from                              */
/*  stb_image.h, the encoder from lodepng. The reason is in this              */
/*  file's header -- in short, stb_image_write cannot express a               */
/*  palette or a depth choice, so it could never have written every           */
/*  shape this decoder reads.                                                 */
/*                                                                            */
/*  WHAT IS DELIBERATELY NOT SHARED WITH THE DECODER: the five                */
/*  forward filters. They are near-mirrors of the reconstruction in           */
/*  Png_TryUnfilterImage and it is tempting to derive one from the            */
/*  other, but a codec whose encoder and decoder shared a filter              */
/*  would round-trip perfectly while agreeing on a wrong one.  They           */
/*  stay separate -- though both call the one Png_PaethPredictor, so          */
/*  that function is where a check against the specification counts.          */
/*                                                                            */
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* PNG_DefaultEncodeOptions:                                                  */
/*                                                                            */
/* The options a caller gets by passing null: deflate at the                  */
/* conventional default effort, no interlacing, and depth and color           */
/* type matched to whatever buffer is handed in.                              */
/*                                                                            */
/* Arguments:                                                                 */
/*     None.                                                                  */
/*                                                                            */
/* Returns:                                                                   */
/*     PNGOPT_strctEncodeOptions : a new value with the defaults set; a       */
/*                                 caller's change to it never reaches        */
/*                                 another call.                              */
/*----------------------------------------------------------------------------*/

PNGOPT_strctEncodeOptions PNG_DefaultEncodeOptions(void)
{
    PNGOPT_strctEncodeOptions optNew;

    /* A new value each time, so a caller's change stays its own: the     */
    /* conventional effort, no interlacing, and 0 -- the match sentinel   */
    /* -- for both the depth and the color type.                          */
    optNew.PNGOPT_iCompressionLevel = PNG_DEFAULT_DEFLATE_LEVEL;
    optNew.PNGOPT_bInterlace        = FALSE;
    optNew.PNGOPT_iBitDepth         = 0;
    optNew.PNGOPT_iColorType        = 0;

    /* Defaults that produce a plain, widely readable file. */
    return(optNew);
}

/*----------------------------------------------------------------------------*/
/* PNG_TryEncodeIntoWork:                                                     */
/*                                                                            */
/* Writes an IMG_strctBuffer as a PNG: any depth from 1 to 16, any of the     */
/* five color types, interlaced or not, with a filter chosen per              */
/* scanline.                                                                  */
/*                                                                            */
/* THIS WRITES EVERY SHAPE PNG_TryDecode CAN READ.  Each refusal is a         */
/* statement about the REQUEST -- a lossy narrowing, an illegal               */
/* depth-and-color-type pairing, or more colors than a palette can            */
/* name -- or no memory for a working buffer.                                 */
/*                                                                            */
/* THE OUTPUT'S COLOR TYPE AND CHANNEL COUNT FOLLOW THE INPUT SHAPE AND       */
/* THE OPTIONS, NEVER THE PIXEL VALUES, and that is a decision rather         */
/* than an accident.  (A palette's index DEPTH is the one exception:          */
/* it follows how many distinct colors the image has, as below.)  A           */
/* four-channel 8-bit buffer whose alpha happens to be 255 everywhere         */
/* could be written as color type 2, losing nothing and cutting the           */
/* pixel bytes by a quarter before compression -- what it saves in the        */
/* compressed file depends on the data.  This encoder does NOT, for           */
/* three reasons: a caller can predict the color type without knowing         */
/* what is in the pixels; encoding and decoding round-trip to the same        */
/* channel count; and the saving is available to anyone who wants it          */
/* by converting the buffer down first, which says so at the call             */
/* site. It is the same line the decoder draws when it hands back the         */
/* file's own channel count rather than a convenient one.                     */
/*                                                                            */
/* A LOSSY conversion is refused rather than performed -- asking for          */
/* fewer channels than the buffer has, or for a color type that               */
/* would drop its alpha, names IMG_TryConvertChannels instead.                */
/* Lossless WIDENING is done without asking, matching what the BMP module     */
/* does and what the buffer type's own converter is for.                      */
/*                                                                            */
/* PALETTISED OUTPUT IS BUILT IN A DIFFERENT ORDER FROM EVERYTHING            */
/* ELSE and the ordering is forced rather than chosen. For every              */
/* other color type the depth can be settled from the request and             */
/* the buffer alone; for a palette the depth depends on how many              */
/* DISTINCT COLORS the image turns out to have, which is not known            */
/* until the palette has been extracted. So the palette branch                */
/* extracts first, resolves the depth second, and hands the filter            */
/* stage a one-sample-per-pixel index image rather than the caller's          */
/* buffer.                                                                    */
/*                                                                            */
/* EVERY BUFFER SIZED BY THE IMAGE IS THE CALLER'S, sized by                  */
/* PNG_TryEncodeSizesWork: the filtered stream (the Adam7 stream too, when    */
/* interlaced) and its row scratch, the compressed stream, the file --        */
/* written straight into mbufFile's window -- and, only when the request      */
/* needs them, the widened copy of the source, a palette's indices and the    */
/* largest Adam7 pass.  The widened copy is a record laid over the caller's   */
/* wide buffer and filled by IMG_TryConvertChannelsInto; the index image a    */
/* record over the indices; the pass a record over the pass buffer -- so a    */
/* caller encoding image after image keeps every buffer, and nothing sized    */
/* by the image is allocated here.  What still allocates is fixed in size:    */
/* the palette table and its lookup, and the PLTE, tRNS and IHDR bodies;      */
/* their allocation failures return FALSE.  PNG_TryEncodeInto is the cover    */
/* that makes the image-sized ones.  A null image or a missing needed buffer  */
/* is refused.                                                                */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn        : the picture to write, read only.  A null pointer is     */
/*                    refused.                                                */
/*     optIn        : the options, or null for the defaults.                  */
/*     mbufFiltered : the caller's filtered-stream buffer, which holds the    */
/*                    Adam7 stream for an interlaced request.  A null         */
/*                    pointer is refused, as it is for each buffer down to    */
/*                    mbufZlib.                                               */
/*     mbufRow      : the caller's packed-row scratch.                        */
/*     mbufPrev     : the caller's previous-row scratch.                      */
/*     mbufAttempt  : the caller's scratch for PNG_FILTER_COUNT packed rows.  */
/*     mbufZlib     : the caller's compressed-stream buffer, apart from the   */
/*                    deflate's input.                                        */
/*     mbufWide8    : the widened copy's samples for an 8-bit picture when    */
/*                    the options widen it; may be empty otherwise.  A        */
/*                    needed one null or short is refused, as for the four    */
/*                    below.                                                  */
/*     mbufWide16   : the same for a 16-bit picture.                          */
/*     mbufIndices  : one byte a pixel for a palettised file.                 */
/*     mbufPass8    : the largest Adam7 pass's samples for an interlaced      */
/*                    8-bit (or palettised) file.                             */
/*     mbufPass16   : the same for an interlaced 16-bit file.                 */
/*     mbufFile     : the caller's output buffer, the window lying in it.     */
/*     iOutOffset   : where in mbufFile the file starts.                      */
/*     iOutCapacity : how many bytes from there the file may take.            */
/*     piFileLength : receives the file's length from iOutOffset, 0 on        */
/*                    failure.  A null pointer is refused.                    */
/*     sReason      : receives "" or why the picture was refused; it must not */
/*                    overlap any buffer.                                     */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE fills a complete file and sets its length.  FALSE hands     */
/*           nothing over; the buffers may then hold partial bytes.           */
/*----------------------------------------------------------------------------*/

int PNG_TryEncodeIntoWork(const IMG_strctBuffer *imgIn,
                          const PNGOPT_strctEncodeOptions *optIn,
                          IMG_strctBytes mbufFiltered,
                          IMG_strctBytes mbufRow,
                          IMG_strctBytes mbufPrev,
                          IMG_strctBytes mbufAttempt,
                          IMG_strctBytes mbufZlib,
                          IMG_strctBytes mbufWide8, IMG_strctUShorts mbufWide16,
                          IMG_strctBytes mbufIndices,
                          IMG_strctBytes mbufPass8, IMG_strctUShorts mbufPass16,
                          IMG_strctBytes mbufFile, int iOutOffset, int iOutCapacity,
                          int *piFileLength, char sReason[])
{
    uint8_t *pFiltered;
    int iFilteredCapacity;
    uint8_t *pRow;
    int iRowCapacity;
    uint8_t *pPrev;
    int iPrevCapacity;
    uint8_t *pAttempt;
    int iAttemptCapacity;
    uint8_t *pZlib;
    int iZlibCapacity;
    uint8_t *pFile;
    int iFileCapacity;
    PNGOPT_strctEncodeOptions optDefault;
    IMG_strctBuffer imgWideRecord;
    IMG_strctBuffer imgIndexRecord;
    int iWideSamples;
    int iIndicesLength;
    int iPlteLength;
    int iTrnsLength;
    int iFilteredLength;
    int iZlibLength;
    int64_t lRowBytes;
    int64_t lStreamBytes;
    int64_t lFileSize;
    int iPos;

    const PNGOPT_strctEncodeOptions *optUse;
    const IMG_strctBuffer *imgUse;
    const IMG_strctBuffer *imgData;
    int iPassSamples;
    uint8_t *pIhdr;
    uint8_t *pPaletteRgba;
    uint8_t *pPlte;
    uint8_t *pTrns;
    int iColorType;
    int iWantChannels;
    int iBitDepth;
    int iEntryCount;
    int iInterlace;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pFiltered = mbufFiltered.IMGBY_pData;
    iFilteredCapacity = mbufFiltered.IMGBY_iCount;
    pRow = mbufRow.IMGBY_pData;
    iRowCapacity = mbufRow.IMGBY_iCount;
    pPrev = mbufPrev.IMGBY_pData;
    iPrevCapacity = mbufPrev.IMGBY_iCount;
    pAttempt = mbufAttempt.IMGBY_pData;
    iAttemptCapacity = mbufAttempt.IMGBY_iCount;
    pZlib = mbufZlib.IMGBY_pData;
    iZlibCapacity = mbufZlib.IMGBY_iCount;
    pFile = mbufFile.IMGBY_pData;
    iFileCapacity = mbufFile.IMGBY_iCount;

    /* The caller's picture and options are only read.  The small fixed-   */
    /* size bodies made below are this function's and start null, so the   */
    /* shared exit frees whichever were made.                              */
    pIhdr = 0;
    pPaletteRgba = 0;
    pPlte = 0;
    pTrns = 0;
    iPlteLength = 0;
    iTrnsLength = 0;

    if (piFileLength == 0)
    {   /* No slot for the file's length: refused. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: output is null");
        goto PNG_TryEncodeIntoWork_error_cleanup;
    }

    /* The length stays 0 until the file is complete. */
    *piFileLength = 0;

    /* Fail closed: no file unless the encode below reaches its end. */
    Png_SetReason(sReason, IMG_REASON_BYTES, "");

    if (imgIn == 0)
    {   /* Missing argument, not bad data. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: image is null");
        goto PNG_TryEncodeIntoWork_error_cleanup;
    }

    if (pFiltered == 0 || pRow == 0 || pPrev == 0 ||
        pAttempt == 0 || pZlib == 0 || pFile == 0 ||
        iFilteredCapacity < 0 || iRowCapacity < 0 || iPrevCapacity < 0 ||
        iAttemptCapacity < 0 || iZlibCapacity < 0 || iFileCapacity < 0 ||
        mbufWide8.IMGBY_iCount < 0 || mbufWide16.IMGUS_iCount < 0 ||
        mbufIndices.IMGBY_iCount < 0 || mbufPass8.IMGBY_iCount < 0 ||
        mbufPass16.IMGUS_iCount < 0)
    {   /* A missing buffer or a negative length, not bad image data.  The   */
        /* five a request may not need are tested when it needs them.        */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: every buffer must be given");
        goto PNG_TryEncodeIntoWork_error_cleanup;
    }

    if (iOutOffset < 0 || iOutCapacity < 0 || iOutOffset > iFileCapacity ||
        iOutCapacity > iFileCapacity - iOutOffset)
    {   /* The output window is not inside the caller's buffer: refused in   */
        /* the other encoders' words, before any work.                       */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG: the output window does not lie inside its buffer");
        goto PNG_TryEncodeIntoWork_error_cleanup;
    }

    /* From here the window IS the file's room: the body writes from its   */
    /* first byte and measures against its capacity, as for a whole        */
    /* buffer.                                                             */
    pFile = pFile + iOutOffset;
    iFileCapacity = iOutCapacity;

    if (!IMG_TryValidate(imgIn, sReason))
    {   /* A malformed buffer; the validator says which field. */
        Png_PrefixReason(sReason, IMG_REASON_BYTES, "PNG encode: ");
        goto PNG_TryEncodeIntoWork_error_cleanup;
    }

    if (optIn == 0)
    {   /* Null options mean the defaults, everywhere in this library. */
        optDefault = PNG_DefaultEncodeOptions();
        optUse = &optDefault;
    }
    else
    {   /* The caller's own settings. */
        optUse = optIn;
    }

    if (!Png_TryResolveColorType(imgIn, optUse, &iColorType, &iWantChannels, sReason))
    {   /* An impossible or lossy request; the resolver says which. */
        goto PNG_TryEncodeIntoWork_error_cleanup;
    }

    if (iWantChannels == imgIn->IMG_iChannels)
    {   /* The buffer is already the shape being written. */
        imgUse = imgIn;
    }
    else
    {   /* A lossless widening, into the caller's wide buffer.  First every    */
        /* refusal the conversion makes, in the converter's own words -- the   */
        /* words IMG_TryConvertChannels gave here before -- and the copy's     */
        /* sample count.                                                       */
        if (!IMG_TryConvertChannelsSizes(imgIn, iWantChannels, &iWideSamples, sReason))
        {   /* A lossless widening the converter nonetheless declined. */
            Png_PrefixReason(sReason, IMG_REASON_BYTES, "PNG encode: ");
            goto PNG_TryEncodeIntoWork_error_cleanup;
        }

        /* A record of this call's own laid over the caller's buffer in the    */
        /* picture's own sample width, at the widened shape; it owns           */
        /* nothing.  A buffer missing or short is refused, naming the count.   */
        memset(&imgWideRecord, 0, sizeof(imgWideRecord));
        imgWideRecord.IMG_iWidth = imgIn->IMG_iWidth;
        imgWideRecord.IMG_iHeight = imgIn->IMG_iHeight;
        imgWideRecord.IMG_iChannels = iWantChannels;
        imgWideRecord.IMG_iBitsPerSample = imgIn->IMG_iBitsPerSample;

        if (imgIn->IMG_iBitsPerSample == IMG_BITS_16)
        {   /* Sixteen-bit samples: the 16-bit wide buffer. */
            if (mbufWide16.IMGUS_pData == 0 || mbufWide16.IMGUS_iCount < iWideSamples)
            {   /* Missing or shorter than the widened picture. */
                Png_SetReason(sReason, IMG_REASON_BYTES,
                              "PNG encode: the 16-bit widened-copy buffer must hold at least %d samples",
                              iWideSamples);
                goto PNG_TryEncodeIntoWork_error_cleanup;
            }

            /* The record's samples are the caller's. */
            imgWideRecord.IMG_pSamples16 = mbufWide16.IMGUS_pData;
            imgWideRecord.IMG_iSamples16Length = mbufWide16.IMGUS_iCount;
        }
        else
        {   /* Eight-bit samples: the 8-bit wide buffer. */
            if (mbufWide8.IMGBY_pData == 0 || mbufWide8.IMGBY_iCount < iWideSamples)
            {   /* Missing or shorter than the widened picture. */
                Png_SetReason(sReason, IMG_REASON_BYTES,
                              "PNG encode: the 8-bit widened-copy buffer must hold at least %d samples",
                              iWideSamples);
                goto PNG_TryEncodeIntoWork_error_cleanup;
            }

            /* The record's samples are the caller's. */
            imgWideRecord.IMG_pSamples8 = mbufWide8.IMGBY_pData;
            imgWideRecord.IMG_iSamples8Length = mbufWide8.IMGBY_iCount;
        }

        /* The conversion itself, which also refuses a wide buffer that    */
        /* overlaps the picture: widening writes ahead of reads to come.   */
        if (!IMG_TryConvertChannelsInto(imgIn, &imgWideRecord, sReason))
        {   /* Refused; the converter says why. */
            Png_PrefixReason(sReason, IMG_REASON_BYTES, "PNG encode: ");
            goto PNG_TryEncodeIntoWork_error_cleanup;
        }

        /* The widened copy, over the caller's buffer, is written from. */
        imgUse = &imgWideRecord;
    }

    /* Only the palette branch below fills these. */
    pPaletteRgba = 0;
    pPlte = 0;
    pTrns = 0;

    if (iColorType == PNG_COLOR_PALETTE)
    {   /* The palette order described in this function's header:            */
        /* extract the colors, size the index from how many there            */
        /* are, then filter an index image rather than the caller's          */
        /* pixels.  The indices, one byte a pixel, go into the caller's      */
        /* index buffer: one missing or short is refused, naming its size.   */
        iIndicesLength = imgUse->IMG_iWidth * imgUse->IMG_iHeight;

        if (mbufIndices.IMGBY_pData == 0 || mbufIndices.IMGBY_iCount < iIndicesLength)
        {   /* No index buffer, or one shorter than the image. */
            Png_SetReason(sReason, IMG_REASON_BYTES,
                          "PNG encode: the index buffer must hold at least %d bytes", iIndicesLength);
            goto PNG_TryEncodeIntoWork_error_cleanup;
        }

        if (!Png_TryBuildPalette(imgUse, &pPaletteRgba, &iEntryCount, mbufIndices, sReason))
        {   /* Palette construction failed; the reason tells too many colors   */
            /* from no memory.  This encoder does not reduce colors.           */
            goto PNG_TryEncodeIntoWork_error_cleanup;
        }

        if (!Png_TryResolvePaletteDepth(optUse, iEntryCount, &iBitDepth, sReason))
        {   /* A depth that is illegal for a palette, or too narrow   */
            /* to number the entries this image needs.                */
            goto PNG_TryEncodeIntoWork_error_cleanup;
        }

        /* The index image, a record over the caller's indices (no copy),   */
        /* is what gets filtered.                                           */
        Png_MakeIndexImage(imgUse->IMG_iWidth, imgUse->IMG_iHeight,
                           IMG_Bytes(mbufIndices.IMGBY_pData, iIndicesLength), &imgIndexRecord);
        imgData = &imgIndexRecord;

        /* The chunk's body: the colors without their alphas. */
        pPlte = Png_BuildPlteData(pPaletteRgba, iEntryCount);
        if (pPlte == 0)
        {   /* No memory for the PLTE body: refused. */
            Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: not enough memory for PLTE");
            goto PNG_TryEncodeIntoWork_error_cleanup;
        }

        /* The body's length: three bytes per entry. */
        iPlteLength = iEntryCount * PNG_PALETTE_ENTRY_BYTES;

        if (imgUse->IMG_iChannels == IMG_CHANNELS_RGBA)
        {   /* THE INPUT SHAPE DECIDES, NOT THE PIXEL VALUES, which     */
            /* is the same rule the color-type resolver follows. A      */
            /* buffer that carries alpha gets a tRNS chunk even when    */
            /* every entry turns out opaque, so that decoding the       */
            /* file returns the four channels that went in. Omitting    */
            /* it in the all-opaque case would make the output depend   */
            /* on the pixels and would silently change a round trip's   */
            /* channel count.                                           */
            pTrns = Png_BuildPaletteTrnsData(pPaletteRgba, iEntryCount, &iTrnsLength);
            if (pTrns == 0)
            {   /* No memory for the tRNS body: refused. */
                Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: not enough memory for tRNS");
                goto PNG_TryEncodeIntoWork_error_cleanup;
            }
        }
    }
    else
    {   /* Every other color type: the depth is settled from the      */
        /* request and the buffer, and the caller's pixels are what   */
        /* gets filtered.                                             */
        if (!Png_TryResolveBitDepth(imgIn, optUse, iColorType, &iBitDepth, sReason))
        {   /* A depth that is illegal for the color type or lossy   */
            /* for the buffer.                                       */
            goto PNG_TryEncodeIntoWork_error_cleanup;
        }

        /* The caller's pixels, converted if they had to be. */
        imgData = imgUse;
    }

    if (optUse->PNGOPT_bInterlace)
    {   /* Seven passes, each a complete little image of its own. */
        iInterlace = PNG_INTERLACE_ADAM7;

        /* The Adam7 stream's exact size and the largest pass's samples,   */
        /* over the seven passes at the depth being written.  The stream   */
        /* goes into the caller's filtered-stream buffer, which the        */
        /* builder tests against it; the passes are gathered one at a      */
        /* time into the caller's pass buffer.                             */
        Png_Adam7Sizes(imgData->IMG_iWidth, imgData->IMG_iHeight, imgData->IMG_iChannels,
                       iBitDepth, &lStreamBytes, &iPassSamples);

        if (lStreamBytes > (int64_t)INT_MAX)
        {   /* Too large for one array: refused, with the size it needs. */
            Png_SetReason(sReason, IMG_REASON_BYTES,
                          "PNG encode: the interlaced image data would be %lld bytes, past the largest array",
                          (long long)lStreamBytes);
            goto PNG_TryEncodeIntoWork_error_cleanup;
        }

        if (imgData->IMG_iBitsPerSample == IMG_BITS_16)
        {   /* Sixteen-bit samples: the 16-bit pass buffer, the 8-bit unused. */
            if (mbufPass16.IMGUS_pData == 0 || mbufPass16.IMGUS_iCount < iPassSamples)
            {   /* Missing or shorter than the largest pass. */
                Png_SetReason(sReason, IMG_REASON_BYTES,
                              "PNG encode: the 16-bit pass buffer must hold at least %d samples", iPassSamples);
                goto PNG_TryEncodeIntoWork_error_cleanup;
            }

            /* The seven passes, filtered end to end into the caller's stream. */
            if (!Png_TryBuildInterlacedStream(imgData, iBitDepth, iColorType,
                                             IMG_Bytes(pFiltered, iFilteredCapacity),
                                             IMG_Bytes(0, 0), mbufPass16,
                                             mbufRow, mbufPrev, mbufAttempt, &iFilteredLength, sReason))
            {   /* A pass could not be built, or the stream buffer is short. */
                goto PNG_TryEncodeIntoWork_error_cleanup;
            }
        }
        else
        {   /* Eight-bit samples or palette indices: the 8-bit pass buffer. */
            if (mbufPass8.IMGBY_pData == 0 || mbufPass8.IMGBY_iCount < iPassSamples)
            {   /* Missing or shorter than the largest pass. */
                Png_SetReason(sReason, IMG_REASON_BYTES,
                              "PNG encode: the 8-bit pass buffer must hold at least %d samples", iPassSamples);
                goto PNG_TryEncodeIntoWork_error_cleanup;
            }

            /* The seven passes, filtered end to end into the caller's stream. */
            if (!Png_TryBuildInterlacedStream(imgData, iBitDepth, iColorType,
                                             IMG_Bytes(pFiltered, iFilteredCapacity),
                                             mbufPass8, IMG_UShorts(0, 0),
                                             mbufRow, mbufPrev, mbufAttempt, &iFilteredLength, sReason))
            {   /* A pass could not be built, or the stream buffer is short. */
                goto PNG_TryEncodeIntoWork_error_cleanup;
            }
        }
    }
    else
    {   /* One filter byte plus one packed row per scanline, into the   */
        /* caller's buffers; a buffer too small is refused with the     */
        /* size it needs, nothing written.                              */
        iInterlace = PNG_INTERLACE_NONE;

        /* The stream's exact size, counted in an int64_t: each row's   */
        /* packed bytes and its filter byte. An image just inside       */
        /* the sample limit can need more than an array holds at 16     */
        /* bits, and is refused here rather than handed on.             */
        lRowBytes = (((int64_t)imgData->IMG_iWidth *
                      (int64_t)imgData->IMG_iChannels *
                      (int64_t)iBitDepth) + 7) / 8;
        lStreamBytes = (lRowBytes + 1) * (int64_t)imgData->IMG_iHeight;
        if (lStreamBytes > (int64_t)INT_MAX)
        {   /* Too large for one array: refused, with the size it needs. */
            Png_SetReason(sReason, IMG_REASON_BYTES,
                          "PNG encode: the filtered image data would be %lld bytes, past the largest array",
                          (long long)lStreamBytes);
            goto PNG_TryEncodeIntoWork_error_cleanup;
        }

        if (!Png_TryBuildFilteredStreamInto(imgData, iBitDepth, iColorType,
                                           IMG_Bytes(pFiltered, iFilteredCapacity), 0,
                                           IMG_Bytes(pRow, iRowCapacity),
                                           IMG_Bytes(pPrev, iPrevCapacity),
                                           IMG_Bytes(pAttempt, iAttemptCapacity),
                                           sReason))
        {   /* A buffer too small for this image: its reason names which. */
            Png_PrefixReason(sReason, IMG_REASON_BYTES, "PNG encode: ");
            goto PNG_TryEncodeIntoWork_error_cleanup;
        }

        /* The stream's exact length in the caller's buffer. */
        iFilteredLength = (int)lStreamBytes;
    }

    /* Either way the deflate's source is the caller's filtered-stream buffer. */
    if (!ZLIB_TryDeflateInto(IMG_Bytes(pFiltered, iFilteredCapacity), 0, iFilteredLength,
                             optUse->PNGOPT_iCompressionLevel,
                             IMG_Bytes(pZlib, iZlibCapacity), 0, iZlibCapacity,
                             &iZlibLength, sReason))
    {   /* The compressor failed, or its output outgrew the caller's   */
        /* buffer; report rather than raise.                           */
        Png_PrefixReason(sReason, IMG_REASON_BYTES, "PNG encode: ");
        goto PNG_TryEncodeIntoWork_error_cleanup;
    }

    /*-------------------------------------------------------------------------*/
    /* Assemble. The chunk order here is the minimum a valid PNG               */
    /* needs and the one every decoder expects: signature, IHDR,               */
    /* PLTE and tRNS when the image is palettised, IDAT, IEND.                 */
    /* Other ancillary metadata chunks are deliberately not written -- no      */
    /* gamma, no timestamp, no text -- because this library has no metadata to */
    /* put in them and inventing values would be worse than their              */
    /* absence.                                                                */
    /*                                                                         */
    /* PLTE BEFORE tRNS BEFORE IDAT IS NOT A STYLE CHOICE. The                 */
    /* specification fixes that order, and our own decoder enforces            */
    /* it -- Png_TryGatherChunksInto refuses a tRNS that arrives before        */
    /* its PLTE or after the first IDAT. This encoder writes the required      */
    /* order; the gather still tolerates a late PLTE when no tRNS conflicts.   */
    /*-------------------------------------------------------------------------*/

    /* The file's exact size, counted in an int64_t before a byte is   */
    /* written: the signature, IHDR, PLTE and tRNS when present, the   */
    /* one IDAT and IEND. A file past the caller's buffer is refused   */
    /* with the size it needs, nothing written.                        */
    pIhdr = Png_BuildIhdrData(imgUse->IMG_iWidth, imgUse->IMG_iHeight,
                             iBitDepth, iColorType, iInterlace);
    if (pIhdr == 0)
    {   /* No memory for the IHDR body: refused. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: not enough memory for IHDR");
        goto PNG_TryEncodeIntoWork_error_cleanup;
    }

    /* The fixed payload and all chunk framing count toward file capacity. */
    lFileSize = (int64_t)PNG_SIGNATURE_SIZE + PNG_IHDR_DATA_SIZE +
                (int64_t)PNG_CHUNK_OVERHEAD + (int64_t)iZlibLength +
                (int64_t)PNG_CHUNK_OVERHEAD + (int64_t)PNG_CHUNK_OVERHEAD;
    if (pPlte != 0)
    {   /* The palette, and when present its alphas. */
        lFileSize = lFileSize + (int64_t)iPlteLength + PNG_CHUNK_OVERHEAD;
        if (pTrns != 0)
        {   /* One byte per entry the chunk reaches. */
            lFileSize = lFileSize + (int64_t)iTrnsLength + PNG_CHUNK_OVERHEAD;
        }
    }

    if (lFileSize > (int64_t)iFileCapacity)
    {   /* The file would not fit the caller's buffer. */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "PNG encode: the file needs %lld bytes; the buffer given holds %d",
                      (long long)lFileSize, iFileCapacity);
        goto PNG_TryEncodeIntoWork_error_cleanup;
    }

    /* The signature, then each chunk straight after the last. */
    memmove(pFile, PNG_arrSignature, (size_t)PNG_SIGNATURE_SIZE);
    iPos = PNG_SIGNATURE_SIZE;
    if (!Png_WriteChunkInto(IMG_Bytes(pFile, iFileCapacity), &iPos, PNG_TYPE_IHDR,
                            IMG_Bytes(pIhdr, PNG_IHDR_DATA_SIZE), 0, PNG_IHDR_DATA_SIZE))
    {   /* The chunk writer refused: no file is handed back. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: chunk append failed");
        goto PNG_TryEncodeIntoWork_error_cleanup;
    }

    if (pPlte != 0)
    {   /* Palettised: the colors the indices name. */
        if (!Png_WriteChunkInto(IMG_Bytes(pFile, iFileCapacity), &iPos, PNG_TYPE_PLTE,
                                IMG_Bytes(pPlte, iPlteLength), 0, iPlteLength))
        {   /* The chunk writer refused: assembly stops here. */
            Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: chunk append failed");
            goto PNG_TryEncodeIntoWork_error_cleanup;
        }

        if (pTrns != 0)
        {   /* And their alphas, for as many entries as it reaches. */
            if (!Png_WriteChunkInto(IMG_Bytes(pFile, iFileCapacity), &iPos, PNG_TYPE_TRNS,
                                    IMG_Bytes(pTrns, iTrnsLength), 0, iTrnsLength))
            {   /* The chunk writer refused: assembly stops here. */
                Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: chunk append failed");
                goto PNG_TryEncodeIntoWork_error_cleanup;
            }
        }
    }

    /* One IDAT holding the whole stream, then IEND, whose length of   */
    /* zero makes the array passed for it irrelevant.                  */
    if (!Png_WriteChunkInto(IMG_Bytes(pFile, iFileCapacity), &iPos, PNG_TYPE_IDAT,
                            IMG_Bytes(pZlib, iZlibCapacity), 0, iZlibLength) ||
        !Png_WriteChunkInto(IMG_Bytes(pFile, iFileCapacity), &iPos, PNG_TYPE_IEND,
                            IMG_Bytes(PNG_arrSignature, PNG_SIGNATURE_SIZE), 0, 0))
    {   /* Either chunk refused: no file is handed back. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: chunk append failed");
        goto PNG_TryEncodeIntoWork_error_cleanup;
    }

    /* The file's length: everything written, which is lFileSize. */
    *piFileLength = iPos;

    /* The small bodies this call made -- the palette table, PLTE, tRNS   */
    /* and IHDR -- freed; every buffer of the caller's, and the records   */
    /* laid over them, are left as they are.                              */
    free(pIhdr);
    free(pPaletteRgba);
    free(pPlte);
    free(pTrns);

    /* A complete PNG file in the caller's buffer. */
    return(TRUE);

    /* A refusal: the small bodies made here freed; the caller's buffers   */
    /* stay the caller's.                                                  */
PNG_TryEncodeIntoWork_error_cleanup:
    free(pIhdr);
    free(pPaletteRgba);
    free(pPlte);
    free(pTrns);

    /* No file length is handed back after a failed stage. */
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* PNG_TryEncodeInto:                                                         */
/*                                                                            */
/* PNG_TryEncodeIntoWork under the existing signature, kept for every caller  */
/* that already uses it.  It makes the buffers sized by the image that the    */
/* Work form takes and this signature does not -- the widened copy, a         */
/* palette's indices, and for an interlaced request the Adam7 stream and the  */
/* largest pass -- each only for a request that needs it, lets the Work form  */
/* encode, and frees them.  The caller's filtered-stream buffer serves a      */
/* non-interlaced image as before and goes unused for an interlaced one,      */
/* whose stream is made here.                                                 */
/*                                                                            */
/* ITS ANSWERS AND REFUSAL TEXTS ARE KEPT WORD FOR WORD.  A request this      */
/* cannot size -- a missing argument, a window outside its buffer, a picture  */
/* or options the encoder refuses -- is handed to the Work form with no extra */
/* buffers, and the Work form, testing in the order this function always      */
/* did, refuses it in the same words.  A buffer made here and refused for no  */
/* memory is refused in the words its old maker used: the allocator's for     */
/* the widened copy, and this encoder's own for the indices and the Adam7     */
/* stream.                                                                    */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn        : the picture to write, read only.  A null pointer is     */
/*                    refused.                                                */
/*     optIn        : the options, or null for the defaults.                  */
/*     mbufFiltered : the caller's filtered-stream buffer; unused for Adam7,  */
/*                    though still required.  A null pointer is refused, as   */
/*                    it is for each buffer below.                            */
/*     mbufRow      : the caller's packed-row scratch.                        */
/*     mbufPrev     : the caller's previous-row scratch.                      */
/*     mbufAttempt  : the caller's scratch for PNG_FILTER_COUNT packed rows.  */
/*     mbufZlib     : the caller's compressed-stream buffer, apart from the   */
/*                    deflate's input.                                        */
/*     mbufFile     : the caller's output buffer, the window lying in it.     */
/*     iOutOffset   : where in mbufFile the file starts.                      */
/*     iOutCapacity : how many bytes from there the file may take.            */
/*     piFileLength : receives the file's length from iOutOffset, 0 on        */
/*                    failure.  A null pointer is refused.                    */
/*     sReason      : receives "" or why the picture was refused; it must not */
/*                    overlap any buffer.                                     */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE fills a complete file and sets its length.  FALSE hands     */
/*           nothing over; the buffers may then hold partial bytes.           */
/*----------------------------------------------------------------------------*/

int PNG_TryEncodeInto(const IMG_strctBuffer *imgIn,
                      const PNGOPT_strctEncodeOptions *optIn,
                      IMG_strctBytes mbufFiltered,
                      IMG_strctBytes mbufRow,
                      IMG_strctBytes mbufPrev,
                      IMG_strctBytes mbufAttempt,
                      IMG_strctBytes mbufZlib,
                      IMG_strctBytes mbufFile, int iOutOffset, int iOutCapacity,
                      int *piFileLength, char sReason[])
{
    PNGOPT_strctEncodeOptions optDefault;
    const PNGOPT_strctEncodeOptions *optUse;
    IMG_strctBuffer *imgWide;
    IMG_strctBytes mbufStream;
    IMG_strctBytes mbufWide8;
    IMG_strctUShorts mbufWide16;
    uint8_t *pIndices;
    uint8_t *pStream;
    uint8_t *pPass8;
    uint16_t *pPass16;
    int64_t lStreamBytes;
    int iWideSamples;
    int iIndicesLength;
    int iPassSamples;
    int iColorType;
    int iWantChannels;
    int iChannels;
    int iBitDepth;
    int bSized;
    int bOk;

    /* Nothing made yet: every buffer this cover makes starts null, so the   */
    /* shared exit frees whichever were made.                                */
    imgWide = 0;
    pIndices = 0;
    pStream = 0;
    pPass8 = 0;
    pPass16 = 0;
    iIndicesLength = 0;
    iPassSamples = 0;
    lStreamBytes = 0;
    iChannels = 0;
    iBitDepth = 0;
    optUse = 0;
    bOk = FALSE;

    /* The Work form's first tests, in its order, asked here with no reason   */
    /* buffer: while every one passes this goes on to size what it makes;     */
    /* the first that fails leaves bSized FALSE, and the Work form, handed    */
    /* no extra buffer, makes that refusal in its own words.                  */
    bSized = (piFileLength != 0 && imgIn != 0 &&
              mbufFiltered.IMGBY_pData != 0 && mbufRow.IMGBY_pData != 0 &&
              mbufPrev.IMGBY_pData != 0 && mbufAttempt.IMGBY_pData != 0 &&
              mbufZlib.IMGBY_pData != 0 && mbufFile.IMGBY_pData != 0 &&
              mbufFiltered.IMGBY_iCount >= 0 && mbufRow.IMGBY_iCount >= 0 &&
              mbufPrev.IMGBY_iCount >= 0 && mbufAttempt.IMGBY_iCount >= 0 &&
              mbufZlib.IMGBY_iCount >= 0 && mbufFile.IMGBY_iCount >= 0 &&
              iOutOffset >= 0 && iOutCapacity >= 0 && iOutOffset <= mbufFile.IMGBY_iCount &&
              iOutCapacity <= mbufFile.IMGBY_iCount - iOutOffset &&
              IMG_TryValidate(imgIn, 0));

    if (bSized)
    {   /* The options, as the Work form takes them, and the color type   */
        /* and channel count they ask for.                                */
        if (optIn == 0)
        {   /* Null options mean the defaults, everywhere in this library. */
            optDefault = PNG_DefaultEncodeOptions();
            optUse = &optDefault;
        }
        else
        {   /* The caller's own settings. */
            optUse = optIn;
        }

        bSized = Png_TryResolveColorType(imgIn, optUse, &iColorType, &iWantChannels, 0);
    }

    if (bSized && iWantChannels != imgIn->IMG_iChannels)
    {   /* A lossless widening: the converter's own sizing first, then the   */
        /* copy, made by the allocator the old conversion used, so running   */
        /* out of memory is refused in the same words.                       */
        bSized = IMG_TryConvertChannelsSizes(imgIn, iWantChannels, &iWideSamples, 0);

        if (bSized && !IMG_TryAllocate(imgIn->IMG_iWidth, imgIn->IMG_iHeight, iWantChannels,
                                       imgIn->IMG_iBitsPerSample, &imgWide, sReason))
        {   /* No memory for the copy: the allocator says so. */
            Png_PrefixReason(sReason, IMG_REASON_BYTES, "PNG encode: ");
            *piFileLength = 0;
            goto PNG_TryEncodeInto_cleanup;
        }
    }

    if (bSized)
    {   /* The channels and depth the file is written with. */
        if (iColorType == PNG_COLOR_PALETTE)
        {   /* One index a pixel, at most 8 bits, so the indices and the       */
            /* passes are sized at 8 -- an upper bound, as the palette's own   */
            /* depth is not known until its colors are counted.                */
            iChannels = 1;
            iBitDepth = 8;
            iIndicesLength = imgIn->IMG_iWidth * imgIn->IMG_iHeight;
            pIndices = calloc((size_t)iIndicesLength, sizeof(uint8_t));

            if (pIndices == 0)
            {   /* No memory for the indices: refused, saying how many. */
                Png_SetReason(sReason, IMG_REASON_BYTES,
                              "PNG encode: no memory for %d palette indices", iIndicesLength);
                *piFileLength = 0;
                goto PNG_TryEncodeInto_cleanup;
            }
        }
        else
        {   /* The widened shape at the depth the Work form will resolve. */
            iChannels = iWantChannels;
            bSized = Png_TryResolveBitDepth(imgIn, optUse, iColorType, &iBitDepth, 0);
        }
    }

    if (bSized && optUse->PNGOPT_bInterlace)
    {   /* The Adam7 stream and the largest pass, at that shape and depth.   */
        /* A stream past the largest array is left to the Work form, which   */
        /* refuses it with its size.                                         */
        Png_Adam7Sizes(imgIn->IMG_iWidth, imgIn->IMG_iHeight, iChannels, iBitDepth,
                       &lStreamBytes, &iPassSamples);

        if (lStreamBytes <= (int64_t)INT_MAX)
        {   /* The stream, and the pass in the written samples' width. */
            pStream = calloc((size_t)lStreamBytes, sizeof(uint8_t));

            if (iColorType != PNG_COLOR_PALETTE && imgIn->IMG_iBitsPerSample == IMG_BITS_16)
            {   /* Sixteen-bit samples. */
                pPass16 = calloc((size_t)iPassSamples, sizeof(uint16_t));
            }
            else
            {   /* Eight-bit samples, or palette indices. */
                pPass8 = calloc((size_t)iPassSamples, sizeof(uint8_t));
            }

            if (pStream == 0 || (pPass8 == 0 && pPass16 == 0))
            {   /* No memory for the stream or the pass: refused, the size named. */
                Png_SetReason(sReason, IMG_REASON_BYTES,
                              "PNG encode: no memory for %lld bytes of interlaced image data",
                              (long long)lStreamBytes);
                *piFileLength = 0;
                goto PNG_TryEncodeInto_cleanup;
            }
        }
    }

    /* The stream buffer the Work form writes: the one made here for an   */
    /* interlaced request, else the caller's.                             */
    if (pStream != 0)
    {   /* Interlaced: the Adam7 stream made above. */
        mbufStream = IMG_Bytes(pStream, (int)lStreamBytes);
    }
    else
    {   /* The caller's filtered-stream buffer. */
        mbufStream = mbufFiltered;
    }

    /* The widened copy's samples, when one was made. */
    if (imgWide != 0)
    {   /* The new picture's array in its own sample width; the other null. */
        mbufWide8 = IMG_Bytes(imgWide->IMG_pSamples8, imgWide->IMG_iSamples8Length);
        mbufWide16 = IMG_UShorts(imgWide->IMG_pSamples16, imgWide->IMG_iSamples16Length);
    }
    else
    {   /* No widening: neither is needed. */
        mbufWide8 = IMG_Bytes(0, 0);
        mbufWide16 = IMG_UShorts(0, 0);
    }

    /* The one implementation, with what was made and the caller's buffers. */
    bOk = PNG_TryEncodeIntoWork(imgIn, optIn, mbufStream, mbufRow, mbufPrev, mbufAttempt, mbufZlib,
                                mbufWide8, mbufWide16, IMG_Bytes(pIndices, iIndicesLength),
                                IMG_Bytes(pPass8, iPassSamples), IMG_UShorts(pPass16, iPassSamples),
                                mbufFile, iOutOffset, iOutCapacity, piFileLength, sReason);

    /* Everything made here freed, on success as on a refusal: the file is   */
    /* in the caller's buffer.                                               */
PNG_TryEncodeInto_cleanup:
    free(pStream);
    free(pPass8);
    free(pPass16);
    free(pIndices);
    IMG_Release(&imgWide);

    /* TRUE only when the Work form wrote the whole file. */
    return(bOk);
}

/*----------------------------------------------------------------------------*/
/* Png_WriteChunkInto:                                                        */
/*                                                                            */
/* Writes one chunk into the caller's file buffer at a position and           */
/* moves the position past it: the data's length (big-endian), the            */
/* four type bytes, the data, and the CRC -- taken over the type and          */
/* the data where they now lie in the buffer, so nothing is copied            */
/* to compute it.  The caller has checked the whole file fits.                */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufOut  : the caller's file buffer, written into.  A null pointer is  */
/*                refused.                                                    */
/*     piPos    : where the chunk starts; moved past its CRC only on          */
/*                success.  A null pointer is refused.                        */
/*     uType    : the packed four-byte chunk type.                            */
/*     mbufData : the buffer holding the chunk's data.  A null pointer is     */
/*                refused, even for IEND's empty data.                        */
/*     iOffset  : where the data starts in mbufData.                          */
/*     iLength  : the data's length; 0 for IEND.                              */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE writes the chunk and moves the position.  FALSE for an      */
/*           extent outside a buffer -- a guard, PNG_TryEncodeIntoWork having */
/*           checked the whole file fits -- the file bytes then possibly      */
/*           holding the start of this chunk, and not to be used.             */
/*----------------------------------------------------------------------------*/

static int Png_WriteChunkInto(IMG_strctBytes mbufOut,
                              int *piPos, uint32_t uType,
                              IMG_strctBytes mbufData,
                              int iOffset, int iLength)
{
    uint8_t *pOut;
    int iOutCapacity;
    uint8_t *pData;
    int iDataLength;
    uint32_t uCrc;
    uint32_t uLength;
    int iPos;
    int iTypeAt;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pOut = mbufOut.IMGBY_pData;
    iOutCapacity = mbufOut.IMGBY_iCount;
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    if (pOut == 0 || piPos == 0 || pData == 0 ||
        iOutCapacity < 0 || iDataLength < 0 || iOffset < 0 ||
        iOffset > iDataLength || iLength < 0 ||
        iLength > iDataLength - iOffset)
    {   /* A guard: the callers in this file pass whole extents, so an   */
        /* inconsistent one is refused before anything is indexed.       */
        return(FALSE);
    }

    /* Room for the whole chunk from this position.  PNG_TryEncodeIntoWork's   */
    /* file-size check has made it, so this too is a guard; it is written      */
    /* so that no position-plus-length sum can overflow.                       */
    iPos = *piPos;
    if (iPos < 0 || iPos > iOutCapacity ||
        iOutCapacity - iPos < PNG_CHUNK_OVERHEAD ||
        iLength > iOutCapacity - iPos - PNG_CHUNK_OVERHEAD)
    {   /* The buffer cannot hold the chunk from this position. */
        return(FALSE);
    }

    /* The length, most significant byte first. */
    uLength = (uint32_t)iLength;
    pOut[iPos] = (uint8_t)((uLength >> 24) & UINT32_C(0xFF));
    pOut[iPos + 1] = (uint8_t)((uLength >> 16) & UINT32_C(0xFF));
    pOut[iPos + 2] = (uint8_t)((uLength >> 8) & UINT32_C(0xFF));
    pOut[iPos + 3] = (uint8_t)(uLength & UINT32_C(0xFF));

    /* The type, the same way, then the data straight after it. */
    iTypeAt = iPos + 4;
    pOut[iTypeAt] = (uint8_t)((uType >> 24) & UINT32_C(0xFF));
    pOut[iTypeAt + 1] = (uint8_t)((uType >> 16) & UINT32_C(0xFF));
    pOut[iTypeAt + 2] = (uint8_t)((uType >> 8) & UINT32_C(0xFF));
    pOut[iTypeAt + 3] = (uint8_t)(uType & UINT32_C(0xFF));

    if (iLength > 0)
    {   /* Data to copy (IEND has none): memmove, so a source that   */
        /* overlaps the file buffer is still copied correctly.       */
        memmove(pOut + iTypeAt + 4, pData + iOffset, (size_t)iLength);
    }

    /* The CRC covers the type and the data, NOT the length, read   */
    /* from the buffer where both now are.                          */
    if (!CRC32_Compute(IMG_Bytes(pOut, iOutCapacity), iTypeAt, 4 + iLength, &uCrc))
    {   /* CRC32_Compute refuses a span outside the buffer; the room   */
        /* test above makes this a guard.                              */
        return(FALSE);
    }

    /* The CRC after the data, most significant byte first, and the   */
    /* position past it.                                              */
    iPos = iTypeAt + 4 + iLength;
    pOut[iPos] = (uint8_t)((uCrc >> 24) & UINT32_C(0xFF));
    pOut[iPos + 1] = (uint8_t)((uCrc >> 16) & UINT32_C(0xFF));
    pOut[iPos + 2] = (uint8_t)((uCrc >> 8) & UINT32_C(0xFF));
    pOut[iPos + 3] = (uint8_t)(uCrc & UINT32_C(0xFF));
    *piPos = iPos + 4;

    /* The complete chunk now precedes the next caller position. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* PNG_TryEncode:                                                             */
/*                                                                            */
/* Encodes an image as a PNG file in a new array of exactly its size.         */
/* The allocating form, kept for every existing caller: it sizes the          */
/* buffers (PNG_TryEncodeSizes), makes them, lets PNG_TryEncodeInto -- the    */
/* cover that makes the rest and calls the one implementation,                */
/* PNG_TryEncodeIntoWork -- fill them, and copies the file out at its exact   */
/* size.                                                                      */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn       : the picture to write, read only.  A null pointer is      */
/*                   refused.                                                 */
/*     optIn       : the options, or null for the defaults.                   */
/*     ppDataOut   : receives the new array, exactly the file's size; null    */
/*                   on failure.  A null pointer is refused.                  */
/*     piLengthOut : receives the file's length, 0 on failure.  A null        */
/*                   pointer is refused.                                      */
/*     sReason     : receives "" or why the picture was refused.              */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE hands over the file's array, the caller freeing it.         */
/*           FALSE frees every buffer made here and hands over nothing.       */
/*----------------------------------------------------------------------------*/

int PNG_TryEncode(const IMG_strctBuffer *imgIn,
                   const PNGOPT_strctEncodeOptions *optIn,
                   uint8_t **ppDataOut, int *piLengthOut,
                   char sReason[])
{
    uint8_t *pFiltered;
    uint8_t *pRow;
    uint8_t *pPrev;
    uint8_t *pAttempt;
    uint8_t *pZlib;
    uint8_t *pFile;
    uint8_t *pCopy;
    int iFilteredBytes;
    int iRowBytes;
    int iAttemptBytes;
    int iZlibBytes;
    int iFileBytes;
    int iLength;

    /* The six working buffers and the exact-size copy are this        */
    /* function's and start null, so the shared exit frees any made.   */
    pFiltered = 0;
    pRow = 0;
    pPrev = 0;
    pAttempt = 0;
    pZlib = 0;
    pFile = 0;
    pCopy = 0;
    Png_SetReason(sReason, IMG_REASON_BYTES, "");

    if (ppDataOut == 0 || piLengthOut == 0)
    {   /* Both outputs are needed: the bytes and their length. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: output is null");
        return(FALSE);
    }

    /* Fail closed: both outputs are defined before any test runs. */
    *ppDataOut = 0;
    *piLengthOut = 0;

    /* The buffers' sizes, refusing an image or options that cannot   */
    /* be encoded before anything is allocated.                       */
    if (!PNG_TryEncodeSizes(imgIn, optIn, &iFilteredBytes, &iRowBytes,
                            &iZlibBytes, &iFileBytes, sReason))
    {   /* Refused; its reason stands. */
        goto PNG_TryEncode_error_cleanup;
    }

    /* The image dimension ceiling bounds a packed row and all five attempts. */
    iAttemptBytes = iRowBytes * PNG_FILTER_COUNT;

    /* The buffers, each sized by the image, so no memory for any   */
    /* of them is answered false, as the Try promises.              */
    pFiltered = calloc((size_t)iFilteredBytes, sizeof(uint8_t));
    pRow = calloc((size_t)iRowBytes, sizeof(uint8_t));
    pPrev = calloc((size_t)iRowBytes, sizeof(uint8_t));
    pAttempt = calloc((size_t)iAttemptBytes, sizeof(uint8_t));
    pZlib = calloc((size_t)iZlibBytes, sizeof(uint8_t));
    pFile = calloc((size_t)iFileBytes, sizeof(uint8_t));
    if (pFiltered == 0 || pRow == 0 || pPrev == 0 || pAttempt == 0 ||
        pZlib == 0 || pFile == 0)
    {   /* No memory for the buffers: refused, the file's bound named. */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "PNG encode: no memory for the buffers of a file of up to %d bytes",
                      iFileBytes);
        goto PNG_TryEncode_error_cleanup;
    }

    /* The encode, into the buffers just made, through the cover that makes   */
    /* the rest.                                                              */
    if (!PNG_TryEncodeInto(imgIn, optIn, IMG_Bytes(pFiltered, iFilteredBytes),
                           IMG_Bytes(pRow, iRowBytes), IMG_Bytes(pPrev, iRowBytes),
                           IMG_Bytes(pAttempt, iAttemptBytes), IMG_Bytes(pZlib, iZlibBytes),
                           IMG_Bytes(pFile, iFileBytes), 0, iFileBytes, &iLength,
                           sReason))
    {   /* Refused; its reason stands. */
        goto PNG_TryEncode_error_cleanup;
    }

    /* The caller's own array, exactly the file's size: what this   */
    /* function hands back.                                         */
    pCopy = malloc((size_t)iLength);
    if (pCopy == 0)
    {   /* No memory for the copy: refused, saying how large. */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "PNG encode: no memory for a %d-byte copy", iLength);
        goto PNG_TryEncode_error_cleanup;
    }

    /* The file copied out and handed back, the caller freeing it. */
    memcpy(pCopy, pFile, (size_t)iLength);
    *ppDataOut = pCopy;
    *piLengthOut = iLength;

    /* The working buffers freed; only the copy leaves. */
    free(pFiltered);
    free(pRow);
    free(pPrev);
    free(pAttempt);
    free(pZlib);
    free(pFile);

    /* A complete PNG file. */
    return(TRUE);

    /* A refusal: every buffer made here freed, the copy included. */
PNG_TryEncode_error_cleanup:
    free(pFiltered);
    free(pRow);
    free(pPrev);
    free(pAttempt);
    free(pZlib);
    free(pFile);
    free(pCopy);

    /* FALSE: no file handed back; sReason says why. */
    return(FALSE);
}

/*-----------------------------------------------------------------------------*/
/* PNG_TryEncodeSizes:                                                         */
/*                                                                             */
/* The sizes PNG_TryEncodeInto's buffers must have for an image and            */
/* options -- UPPER BOUNDS, found without building a palette: the              */
/* filtered stream at the written channels (one for a palette) and             */
/* depth 16 when the image or the options say 16, else 8 (a palette's          */
/* depth is at most 8); the row scratch the same way (the attempt              */
/* buffer is PNG_FILTER_COUNT rows); the deflate's bound; and the              */
/* file's, the deflate bound with every chunk around it and room for           */
/* the largest palette and its alphas.  For Adam7 the stream bound             */
/* adds two bytes for each row of each of the seven passes, which              */
/* covers every pass's filter bytes and padding -- so the filtered-stream      */
/* buffer it sizes also holds the Adam7 stream PNG_TryEncodeIntoWork writes    */
/* there.  PNG_TryEncodeSizesWork gives these four and the three buffers       */
/* only the Work form takes.                                                   */
/*                                                                             */
/* Arguments (every size output is needed; a null one is refused):             */
/*     imgIn           : the picture to be written, read only.  A null         */
/*                       pointer is refused.                                   */
/*     optIn           : the options, or null for the defaults.                */
/*     piFilteredBytes : receives the filtered stream's bound.                 */
/*     piRowBytes      : receives one packed row's bound.                      */
/*     piZlibBytes     : receives the compressed stream's bound.               */
/*     piFileBytes     : receives the whole file's bound.                      */
/*     sReason         : receives "" or why the picture was refused.           */
/*                                                                             */
/* Returns:                                                                    */
/*     int : TRUE with every bound set; FALSE with every size it could reach   */
/*           left 0.  It builds no palette and allocates nothing.              */
/*-----------------------------------------------------------------------------*/

int PNG_TryEncodeSizes(const IMG_strctBuffer *imgIn,
                        const PNGOPT_strctEncodeOptions *optIn,
                        int *piFilteredBytes, int *piRowBytes,
                        int *piZlibBytes, int *piFileBytes,
                        char sReason[])
{
    PNGOPT_strctEncodeOptions optDefault;
    const PNGOPT_strctEncodeOptions *optUse;
    int64_t lRow;
    int64_t lStream;
    int64_t lZlib;
    int64_t lFile;
    int iColorType;
    int iWantChannels;
    int iChannels;
    int iDepth;

    /* Fail closed: every size slot given is set to 0 first, even when   */
    /* another is missing, so a refusal hands back no size a caller      */
    /* could allocate from.                                              */
    if (piFilteredBytes != 0)
    {   /* The filtered stream's bound: 0 until every check passes. */
        *piFilteredBytes = 0;
    }

    if (piRowBytes != 0)
    {   /* The row scratch's bound likewise. */
        *piRowBytes = 0;
    }

    if (piZlibBytes != 0)
    {   /* The compressed stream's bound likewise. */
        *piZlibBytes = 0;
    }

    if (piFileBytes != 0)
    {   /* The file's bound likewise. */
        *piFileBytes = 0;
    }

    /* No reason yet; the reason buffer is written whatever the slots. */
    Png_SetReason(sReason, IMG_REASON_BYTES, "");

    if (piFilteredBytes == 0 || piRowBytes == 0 ||
        piZlibBytes == 0 || piFileBytes == 0)
    {   /* Every size output is needed: a caller makes its buffers from   */
        /* all of them together.                                          */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: size output is null");
        return(FALSE);
    }

    if (!IMG_TryValidate(imgIn, sReason))
    {   /* A malformed buffer; the validator says which field. */
        Png_PrefixReason(sReason, IMG_REASON_BYTES, "PNG encode: ");
        return(FALSE);
    }

    if (optIn == 0)
    {   /* Null options mean the defaults, everywhere in this library. */
        optDefault = PNG_DefaultEncodeOptions();
        optUse = &optDefault;
    }
    else
    {   /* The caller's own settings. */
        optUse = optIn;
    }

    if (!Png_TryResolveColorType(imgIn, optUse, &iColorType,
                                 &iWantChannels, sReason))
    {   /* An impossible or lossy request; the resolver says which. */
        return(FALSE);
    }

    /* The channels written: one index for a palette, else the shape. */
    iChannels = iWantChannels;
    if (iColorType == PNG_COLOR_PALETTE)
    {   /* A palette writes one index per pixel. */
        iChannels = 1;
    }

    /* The widest depth the file can be written at. */
    iDepth = 8;
    if (imgIn->IMG_iBitsPerSample == IMG_BITS_16 ||
        optUse->PNGOPT_iBitDepth == 16)
    {   /* Sixteen-bit samples, or sixteen asked for. */
        iDepth = 16;
    }

    /* The row and the stream, then Adam7's extra filter bytes and   */
    /* padding, at most two a row in each of seven passes.           */
    lRow = (((int64_t)imgIn->IMG_iWidth * (int64_t)iChannels *
             (int64_t)iDepth) + 7) / 8;
    lStream = (lRow + 1) * (int64_t)imgIn->IMG_iHeight;
    if (optUse->PNGOPT_bInterlace)
    {   /* Seven passes, each row with its own filter byte and padding. */
        lStream = lStream + 14 * (int64_t)imgIn->IMG_iHeight;
    }

    if (lStream > (int64_t)INT_MAX)
    {   /* Too large for one array: refused, with the size it needs. */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "PNG encode: the filtered image data would be %lld bytes, past the largest array",
                      (long long)lStream);
        return(FALSE);
    }

    /* The deflate's bound, then the file's around it. */
    lZlib = ZLIB_DeflateBound((int)lStream);
    lFile = lZlib + (int64_t)PNG_ENCODE_OVERHEAD +
            (int64_t)(PNG_PALETTE_MAX_ENTRIES * PNG_PALETTE_ENTRY_BYTES) +
            (int64_t)PNG_CHUNK_OVERHEAD + (int64_t)PNG_PALETTE_MAX_ENTRIES +
            (int64_t)PNG_CHUNK_OVERHEAD;
    if (lFile > (int64_t)INT_MAX)
    {   /* The file would not fit one array: refused, with its size. */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "PNG encode: the file would need up to %lld bytes, past the largest array",
                      (long long)lFile);
        return(FALSE);
    }

    /* Every bound within an int. */
    *piFilteredBytes = (int)lStream;
    *piRowBytes = (int)lRow;
    *piZlibBytes = (int)lZlib;
    *piFileBytes = (int)lFile;

    /* Every size known, each a bound the encode stays within. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* PNG_TryEncodeSizesWork:                                                    */
/*                                                                            */
/* The sizes PNG_TryEncodeIntoWork's buffers must have for an image and       */
/* options: PNG_TryEncodeSizes' four bounds -- the filtered stream, which     */
/* holds the Adam7 stream too, one packed row, the compressed stream and the  */
/* file -- found by that function, and then the three a request may not       */
/* need, each 0 when it does not: the widened copy's samples, in the          */
/* picture's own sample width, when the options widen it; the index bytes,    */
/* one a pixel, for a palettised file; and the largest Adam7 pass's samples   */
/* at the written channels, in the written samples' width (8-bit for a        */
/* palette), for an interlaced one.  A widening the converter would refuse    */
/* (its copy past an int's samples) is refused here, in the converter's       */
/* words prefixed, where PNG_TryEncodeSizes, giving no copy's size, does not  */
/* look.                                                                      */
/*                                                                            */
/* Arguments (every size output is needed; a null one is refused):            */
/*     imgIn           : the picture to be written, read only.  A null        */
/*                       pointer is refused.                                  */
/*     optIn           : the options, or null for the defaults.               */
/*     piFilteredBytes : receives the filtered stream's bound.                */
/*     piRowBytes      : receives one packed row's bound.                     */
/*     piZlibBytes     : receives the compressed stream's bound.              */
/*     piFileBytes     : receives the whole file's bound.                     */
/*     piWideSamples   : receives the widened copy's samples, or 0.           */
/*     piIndexBytes    : receives the palette indices' bytes, or 0.           */
/*     piPassSamples   : receives the largest Adam7 pass's samples, or 0.     */
/*     sReason         : receives "" or why the picture was refused.          */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE with every size set; FALSE with every size it could reach   */
/*           left 0.  It builds no palette and allocates nothing.             */
/*----------------------------------------------------------------------------*/

int PNG_TryEncodeSizesWork(const IMG_strctBuffer *imgIn,
                           const PNGOPT_strctEncodeOptions *optIn,
                           int *piFilteredBytes, int *piRowBytes,
                           int *piZlibBytes, int *piFileBytes,
                           int *piWideSamples, int *piIndexBytes, int *piPassSamples,
                           char sReason[])
{
    PNGOPT_strctEncodeOptions optDefault;
    const PNGOPT_strctEncodeOptions *optUse;
    int64_t lAdam7Bytes;
    int iColorType;
    int iWantChannels;
    int iChannels;
    int iWideSamples;
    int iPassSamples;

    /* Fail closed: the three slots this adds are cleared first, even when   */
    /* another is missing; PNG_TryEncodeSizes clears its four.               */
    if (piWideSamples != 0)
    {   /* The widened copy's size: 0 until every check passes. */
        *piWideSamples = 0;
    }

    if (piIndexBytes != 0)
    {   /* The indices' size likewise. */
        *piIndexBytes = 0;
    }

    if (piPassSamples != 0)
    {   /* The largest pass's size likewise. */
        *piPassSamples = 0;
    }

    if (piWideSamples == 0 || piIndexBytes == 0 || piPassSamples == 0)
    {   /* Every size output is needed: refused in PNG_TryEncodeSizes'      */
        /* words, each of its four slots given cleared as it would clear.   */
        if (piFilteredBytes != 0)
        {   /* Cleared. */
            *piFilteredBytes = 0;
        }

        if (piRowBytes != 0)
        {   /* Cleared. */
            *piRowBytes = 0;
        }

        if (piZlibBytes != 0)
        {   /* Cleared. */
            *piZlibBytes = 0;
        }

        if (piFileBytes != 0)
        {   /* Cleared. */
            *piFileBytes = 0;
        }

        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: size output is null");
        return(FALSE);
    }

    /* The four bounds, and every refusal of the picture and the options,   */
    /* from the function that has always found them.                        */
    if (!PNG_TryEncodeSizes(imgIn, optIn, piFilteredBytes, piRowBytes, piZlibBytes, piFileBytes,
                            sReason))
    {   /* Refused; its reason stands, the three extra sizes left 0. */
        return(FALSE);
    }

    /* The options and the color type again, as PNG_TryEncodeSizes has       */
    /* just resolved them without fault, to know which buffers are needed.   */
    if (optIn == 0)
    {   /* Null options mean the defaults, everywhere in this library. */
        optDefault = PNG_DefaultEncodeOptions();
        optUse = &optDefault;
    }
    else
    {   /* The caller's own settings. */
        optUse = optIn;
    }

    if (!Png_TryResolveColorType(imgIn, optUse, &iColorType, &iWantChannels, sReason))
    {   /* A guard: the same call has just succeeded inside the Sizes.  The   */
        /* four bounds are cleared so nothing is half handed back.            */
        *piFilteredBytes = 0;
        *piRowBytes = 0;
        *piZlibBytes = 0;
        *piFileBytes = 0;
        return(FALSE);
    }

    /* The widened copy, only when the options widen the picture: the     */
    /* converter's own sizing, so a widening it would refuse is refused   */
    /* here in its words.                                                 */
    iWideSamples = 0;

    if (iWantChannels != imgIn->IMG_iChannels)
    {   /* A lossless widening: width x height x the written channels. */
        if (!IMG_TryConvertChannelsSizes(imgIn, iWantChannels, &iWideSamples, sReason))
        {   /* A widening the converter would decline: refused, the four   */
            /* bounds cleared so nothing is half handed back.              */
            Png_PrefixReason(sReason, IMG_REASON_BYTES, "PNG encode: ");
            *piFilteredBytes = 0;
            *piRowBytes = 0;
            *piZlibBytes = 0;
            *piFileBytes = 0;
            return(FALSE);
        }
    }

    /* The channels written: one index for a palette, else the shape. */
    iChannels = iWantChannels;

    if (iColorType == PNG_COLOR_PALETTE)
    {   /* A palette writes one index per pixel, a byte each. */
        iChannels = 1;
        *piIndexBytes = imgIn->IMG_iWidth * imgIn->IMG_iHeight;
    }

    /* The largest Adam7 pass, only when interlaced, at the written       */
    /* channels.  Its samples are fewer than the picture's, so they fit   */
    /* an int; the depth passed does not change the count.                */
    iPassSamples = 0;

    if (optUse->PNGOPT_bInterlace)
    {   /* The seven passes' largest. */
        Png_Adam7Sizes(imgIn->IMG_iWidth, imgIn->IMG_iHeight, iChannels, IMG_BITS_8,
                       &lAdam7Bytes, &iPassSamples);
    }

    /* The two figures known only here. */
    *piWideSamples = iWideSamples;
    *piPassSamples = iPassSamples;

    /* Every size known, each one the Work form's buffer needs. */
    return(TRUE);
}

/*-----------------------------------------------------------------------------*/
/* Png_Adam7Sizes:                                                             */
/*                                                                             */
/* The exact size of an Adam7 stream for a picture's shape at a depth -- each  */
/* of the seven passes' rows at its own packed width, with a filter byte a     */
/* row, an empty pass adding nothing -- and the largest pass's sample count,   */
/* which is what one pass buffer reused for every pass must hold.  The         */
/* encode's Sizes, its cover and its Work form share it, so the three count    */
/* alike; Png_TryBuildInterlacedStream counts the same stream as it writes.    */
/*                                                                             */
/* Arguments:                                                                  */
/*     iWidth           : the picture's width in pixels.                       */
/*     iHeight          : its height in pixels.                                */
/*     iChannels        : the samples a pixel written (one for a palette).     */
/*     iBitDepth        : the depth written.                                   */
/*     plStreamBytesOut : receives the stream's bytes, in an int64_t, as a     */
/*                        large picture's can pass an int.                     */
/*     piPassSamplesOut : receives the largest pass's samples.                 */
/*                                                                             */
/* Returns:                                                                    */
/*     void : both figures are set.                                            */
/*-----------------------------------------------------------------------------*/

static void Png_Adam7Sizes(int iWidth, int iHeight, int iChannels, int iBitDepth,
                           int64_t *plStreamBytesOut, int *piPassSamplesOut)
{
    int64_t lRowBytes;
    int64_t lStreamBytes;
    int iPassSamples;
    int iPassWidth;
    int iPassHeight;
    int iPass;

    /* Nothing counted yet. */
    lStreamBytes = 0;
    iPassSamples = 0;

    for (iPass = 0; iPass < PNG_ADAM7_PASSES; iPass++)
    {   /* One pass's share per iteration; an empty pass adds nothing. */
        iPassWidth = Png_Adam7PassWidth(iWidth, iPass);
        iPassHeight = Png_Adam7PassHeight(iHeight, iPass);

        if (iPassWidth > 0 && iPassHeight > 0)
        {   /* Its packed rows with their filter bytes, and its samples,   */
            /* which are fewer than the picture's and so fit an int.       */
            lRowBytes = (((int64_t)iPassWidth * (int64_t)iChannels * (int64_t)iBitDepth) + 7) / 8;
            lStreamBytes = lStreamBytes + ((lRowBytes + 1) * (int64_t)iPassHeight);

            if (iPassWidth * iPassHeight * iChannels > iPassSamples)
            {   /* The largest pass so far. */
                iPassSamples = iPassWidth * iPassHeight * iChannels;
            }
        }
    }

    /* Both figures handed back. */
    *plStreamBytesOut = lStreamBytes;
    *piPassSamplesOut = iPassSamples;
}

/*-----------------------------------------------------------------------------*/
/* Png_TryResolveColorType:                                                    */
/*                                                                             */
/* Works out which color type to write and how many channels the               */
/* buffer must be converted to, honouring an explicit request when it          */
/* is lossless and refusing it when it is not.                                 */
/*                                                                             */
/* THE LOSSLESS/LOSSY LINE IS THE WHOLE OF THIS FUNCTION, and it is            */
/* the same line every other encoder in this library draws. Widening           */
/* is free and is done silently -- grey to color, or an opaque alpha           */
/* appended -- because nothing is lost and the caller's pixels come            */
/* back unchanged. Narrowing is refused with a reason naming                   */
/* IMG_TryConvertChannels, because collapsing color to luminance or            */
/* discarding an alpha channel is a decision with a visible result             */
/* and belongs to the caller.                                                  */
/*                                                                             */
/* Arguments:                                                                  */
/*     imgIn             : the buffer being written.                           */
/*     optIn             : the resolved options, never null.                   */
/*     piColorTypeOut    : receives the PNG color type to write.               */
/*     piWantChannelsOut : receives the channel count the buffer must have;    */
/*                         the buffer's own when no conversion is needed.      */
/*     sReason           : receives "" or why the request was refused;         */
/*                         truncating the text never changes the answer.       */
/*                                                                             */
/* Returns:                                                                    */
/*     int : TRUE when a color type was resolved; FALSE for a refusal, the     */
/*           outputs then not to be used.                                      */
/*-----------------------------------------------------------------------------*/

static int Png_TryResolveColorType(const IMG_strctBuffer *imgIn,
                                   const PNGOPT_strctEncodeOptions *optIn,
                                   int *piColorTypeOut, int *piWantChannelsOut,
                                   char sReason[])
{
    int iNaturalType;
    int iRequested;
    int iRequestedChannels;
    int bSourceHasAlpha;
    int bRequestHasAlpha;

    /* Nothing resolved and no reason, until the tests below say so. */
    (*piColorTypeOut)    = 0;
    (*piWantChannelsOut) = 0;
    Png_SetReason(sReason, IMG_REASON_BYTES, "");

    /* What the buffer would be written as, and what was asked for. */
    iNaturalType = Png_ColorTypeForChannels(imgIn->IMG_iChannels);
    iRequested   = optIn->PNGOPT_iColorType;

    if (iRequested == 0)
    {   /* The sentinel: match the buffer. See PNGOPT_strctEncodeOptions   */
        /* for why zero can mean this without stealing color type 0.       */
        (*piColorTypeOut)    = iNaturalType;
        (*piWantChannelsOut) = imgIn->IMG_iChannels;
        return(TRUE);
    }

    if (iRequested == PNG_COLOR_PALETTE)
    {   /* PALETTE INVERTS THIS FUNCTION'S ARITHMETIC, which is why     */
        /* it is a branch rather than another row in the comparison     */
        /* below. Everywhere else iWantChannels is the file's samples   */
        /* per pixel, so the two numbers are the same thing seen from   */
        /* two sides. A palettised file stores ONE sample per pixel     */
        /* -- an index -- and means three or four channels, so the      */
        /* sample count carries no information about the conversion     */
        /* the buffer needs and the usual subtraction would compare     */
        /* 1 against 3 and call a widening a loss.                      */
        /*                                                              */
        /* What iWantChannels means here is the width of the PALETTE    */
        /* ENTRY, and the lossless/lossy line is unchanged: a grey      */
        /* buffer widens to RGB entries, a grey+alpha buffer to RGBA    */
        /* ones, and nothing is ever dropped.                           */
        if (imgIn->IMG_iBitsPerSample != IMG_BITS_8)
        {   /* A PLTE entry is three 8-bit bytes and the format has   */
            /* no wider form, so palettising 16-bit samples would     */
            /* discard eight bits of precision, so it is refused.     */
            Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: the buffer holds 16-bit samples and a PLTE entry is 8 bits per channel, so a palette would discard half of every sample");
            return(FALSE);
        }

        if (imgIn->IMG_iChannels == IMG_CHANNELS_GRAY_ALPHA ||
            imgIn->IMG_iChannels == IMG_CHANNELS_RGBA)
        {   /* The buffer carries alpha, so the entries must too and   */
            /* a tRNS chunk will be written alongside PLTE.            */
            (*piWantChannelsOut) = IMG_CHANNELS_RGBA;
        }
        else
        {   /* No alpha anywhere, so PLTE alone says everything. */
            (*piWantChannelsOut) = IMG_CHANNELS_RGB;
        }

        /* The request stands. */
        (*piColorTypeOut) = PNG_COLOR_PALETTE;

        /* An exact palette will be extracted; whether the image has   */
        /* few enough colors to fit one is Png_TryBuildPalette's       */
        /* question, not this function's.                              */
        return(TRUE);
    }

    if (iRequested != PNG_COLOR_RGB && iRequested != PNG_COLOR_GRAY_ALPHA &&
        iRequested != PNG_COLOR_RGBA)
    {   /* Not a color type at all. Note that 0 was consumed above   */
        /* as the sentinel, so it cannot reach here.                 */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: color type %d is not 2, 4 or 6", iRequested);
        return(FALSE);
    }

    /* The two facts the lossy tests below compare. */
    iRequestedChannels = PNG_SamplesForColorType(iRequested);
    bSourceHasAlpha    = (imgIn->IMG_iChannels == IMG_CHANNELS_GRAY_ALPHA ||
                          imgIn->IMG_iChannels == IMG_CHANNELS_RGBA);
    bRequestHasAlpha   = (iRequested == PNG_COLOR_GRAY_ALPHA ||
                          iRequested == PNG_COLOR_RGBA);

    if (iRequestedChannels < imgIn->IMG_iChannels)
    {   /* Fewer channels out than in: color collapsing to grey, or   */
        /* an alpha channel being discarded. Either way the caller    */
        /* should say so explicitly.                                  */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: color type %d has %d channels but the buffer has %d; convert it first with IMG_TryConvertChannels if that loss is intended", iRequested, iRequestedChannels, imgIn->IMG_iChannels);
        return(FALSE);
    }

    if (bSourceHasAlpha && !bRequestHasAlpha)
    {   /* Wider overall but still dropping the alpha -- gray+alpha   */
        /* asked to become truecolor is the case that reaches here.   */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: color type %d carries no alpha but the buffer does; convert it first with IMG_TryConvertChannels if that loss is intended", iRequested);
        return(FALSE);
    }

    /* Neither test fired, so the request stands. */
    (*piColorTypeOut)    = iRequested;
    (*piWantChannelsOut) = iRequestedChannels;

    /* A request that widens losslessly, or asks for what is already   */
    /* there.                                                          */
    return(TRUE);
}

/*--------------------------------------------------------------------------------*/
/* Png_TryResolveBitDepth:                                                        */
/*                                                                                */
/* Works out which bit depth to write, honouring an explicit request              */
/* when it is lossless and refusing it when it is not.                            */
/*                                                                                */
/* THIS IS THE SAME LOSSLESS/LOSSY LINE Png_TryResolveColorType DRAWS             */
/* FOR CHANNELS, applied to sample width. Widening is free and is                 */
/* done silently; narrowing is refused and the caller is told why.                */
/*                                                                                */
/*   source  request      what happens                                            */
/*   ------  -----------  ---------------------------------------                 */
/*    8      0 or 8       write 8                                                 */
/*    8      16           WIDEN by 257 and write 16 -- lossless                   */
/*    8      1, 2 or 4    write sub-byte IF every sample is exactly               */
/*                        representable, else refuse                              */
/*   16      0 or 16      write 16                                                */
/*   16      8 or below   REFUSE: narrowing                                       */
/*                                                                                */
/* WHY 257 IS THE LOSSLESS WIDENING and not 256. Multiplying by 257               */
/* copies the byte into both halves of the uint16_t -- 0xAB becomes               */
/* 0xABAB -- so 0 maps to 0, 255 maps to 65535, and taking the high               */
/* byte back recovers the original exactly. It is the same bit-                   */
/* replication rule PNG_arrDepthScale encodes for the narrow depths,              */
/* one octave up. Multiplying by 256 would map 255 to 0xFF00 and lose             */
/* the top of the range.                                                          */
/*                                                                                */
/* WHY SUB-BYTE OUTPUT DEMANDS EXACT REPRESENTABILITY rather than                 */
/* quantising. An 8-bit buffer holds 0 to 255 and a 4-bit file holds              */
/* sixteen levels, so writing one as the other is a lossy reduction               */
/* with more than one defensible answer -- round, truncate, dither.               */
/* This library refuses that class of decision on the caller's                    */
/* behalf wherever its format allows: the BMP module refuses an image with        */
/* more colors than its palette can name rather than quantising, and the          */
/* PNG palette encoder below does the same; only the GIF encoder, whose           */
/* format holds no more than 256 colors, reduces them. So the encoder writes      */
/* sub-byte only when it can do so EXACTLY, which is precisely                    */
/* the case that matters in practice -- an image that came from                   */
/* decoding a sub-byte PNG has samples that are multiples of the                  */
/* depth's replication step and round-trips perfectly.                            */
/*                                                                                */
/* Arguments:                                                                     */
/*     imgIn         : the buffer being written.                                  */
/*     optIn         : the resolved options, never null.                          */
/*     iColorType    : the color type already resolved.                           */
/*     piBitDepthOut : receives the depth to write.                               */
/*     sReason       : receives "" or why the request was refused; truncating     */
/*                     the text never changes the answer.                         */
/*                                                                                */
/* Returns:                                                                       */
/*     int : TRUE when a depth was resolved; FALSE for a refusal, the output      */
/*           then not to be used.                                                 */
/*--------------------------------------------------------------------------------*/

static int Png_TryResolveBitDepth(const IMG_strctBuffer *imgIn,
                                  const PNGOPT_strctEncodeOptions *optIn,
                                  int iColorType, int *piBitDepthOut,
                                  char sReason[])
{
    int iSourceDepth;
    int iRequested;

    /* Nothing resolved and no reason, until the tests below say so. */
    (*piBitDepthOut) = 0;
    Png_SetReason(sReason, IMG_REASON_BYTES, "");

    /* What the buffer holds, and what was asked for. */
    iSourceDepth = imgIn->IMG_iBitsPerSample;
    iRequested   = optIn->PNGOPT_iBitDepth;

    if (iRequested == 0)
    {   /* The sentinel: match the buffer. Zero is not a legal PNG   */
        /* depth, so unlike the color-type sentinel it steals        */
        /* nothing at all.                                           */
        iRequested = iSourceDepth;
    }

    if (iRequested != 1 && iRequested != 2 && iRequested != 4 &&
        iRequested != 8 && iRequested != 16)
    {   /* Not a depth the format has. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: a bit depth of %d is not 1, 2, 4, 8 or 16", iRequested);
        return(FALSE);
    }

    if (!Png_IsDepthValidForColorType(iRequested, iColorType))
    {   /* A legal depth and a legal color type that cannot go     */
        /* together under PNG's depth/color-type rules. The        */
        /* same table the decoder validates IHDR against, reused   */
        /* rather than restated.                                   */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: bit depth %d is not allowed with color type %d", iRequested, iColorType);
        return(FALSE);
    }

    if (iRequested < iSourceDepth)
    {   /* Narrowing: 16-bit samples asked to become 8 or fewer, or    */
        /* 8-bit samples asked to become sub-byte. The sub-byte case   */
        /* has an exact path and is taken below; anything narrowing    */
        /* from 16 has none, because this library has no depth         */
        /* converter for a caller to have used deliberately.           */
        if (iSourceDepth == IMG_BITS_16)
        {   /* From 16 bits there is no exact narrowing worth having. */
            Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: the buffer holds 16-bit samples and depth %d would discard part of every one of them", iRequested);
            return(FALSE);
        }

        if (!Png_TrySubByteRepresentable(imgIn, iRequested, sReason))
        {   /* At least one sample cannot be written exactly. */
            return(FALSE);
        }
    }

    /* Every test passed, so the request stands. */
    (*piBitDepthOut) = iRequested;

    /* A depth that is legal for the color type and either matches   */
    /* the buffer, widens it losslessly, or narrows it exactly.      */
    return(TRUE);
}

/*-----------------------------------------------------------------------------*/
/* Png_TrySubByteRepresentable:                                                */
/*                                                                             */
/* Whether every sample in an 8-bit buffer can be written at a                 */
/* narrower depth without loss.                                                */
/*                                                                             */
/* A sample survives if it is an exact multiple of the depth's                 */
/* replication step -- 0x11 at depth 4, 0x55 at depth 2, 0xFF at               */
/* depth 1 -- because that is what decoding the narrow value back              */
/* produces. Anything else would have to be rounded, and rounding is           */
/* the caller's decision to make.                                              */
/*                                                                             */
/* THE REASON NAMES THE FIRST OFFENDING SAMPLE AND WHAT WOULD HAVE             */
/* BEEN ACCEPTABLE, because "not representable" on its own sends the           */
/* reader looking for a bug in their image rather than at a value              */
/* they can correct.                                                           */
/*                                                                             */
/* Arguments:                                                                  */
/*     imgIn     : an 8-bit buffer.                                            */
/*     iBitDepth : 1, 2 or 4.                                                  */
/*     sReason   : receives "" or which sample cannot be written; truncating   */
/*                 the text never changes the answer.                          */
/*                                                                             */
/* Returns:                                                                    */
/*     int : TRUE when every sample is exactly representable; FALSE names      */
/*           the first that is not.                                            */
/*-----------------------------------------------------------------------------*/

static int Png_TrySubByteRepresentable(const IMG_strctBuffer *imgIn, int iBitDepth,
                                       char sReason[])
{
    int iScale;
    int iSample;
    int iSampleCount;
    int i;

    /* The step every sample must be a multiple of. */
    Png_SetReason(sReason, IMG_REASON_BYTES, "");
    iScale = (int)PNG_arrDepthScale[iBitDepth];

    /* The picture's own samples, by its geometry -- never the array's   */
    /* length, which a caller reusing one larger buffer may exceed.      */
    iSampleCount = IMG_SampleCount(imgIn);

    for (i = 0; i < iSampleCount; i++)
    {   /* Every sample, stopping at the first that will not fit. */
        iSample = (int)imgIn->IMG_pSamples8[i];

        if ((iSample % iScale) != 0)
        {   /* Not a multiple of the replication step, so writing it   */
            /* at this depth would round it.                           */
            Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: sample %d is %d, which cannot be written at depth %d without rounding; values there must be multiples of %d. Quantise the image first if that loss is intended", i, iSample, iBitDepth, iScale);
            return(FALSE);
        }
    }

    /* Every sample lands exactly on one of the depth's levels. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Png_TryResolvePaletteDepth:                                                */
/*                                                                            */
/* Works out how many bits an index needs, for a palettised file.             */
/*                                                                            */
/* THE SIBLING OF Png_TryResolveBitDepth AND DELIBERATELY NOT PART OF         */
/* IT, because the question is a different one. That function asks            */
/* whether the SAMPLE VALUES survive a narrower depth; this one asks          */
/* only whether the depth can COUNT far enough, and the sample values         */
/* have nothing to do with it -- an index of 5 is the number five at          */
/* every depth that can hold it, where a grey level of 5 means a              */
/* different brightness at every depth. Folding the two together              */
/* would mean a function whose meaning changed halfway down.                  */
/*                                                                            */
/* AN UNREQUESTED DEPTH IS CHOSEN AUTOMATICALLY, as the smallest that         */
/* can name every entry: 2 colors fit depth 1, 4 fit 2, 16 fit 4 and          */
/* 256 fit 8. That is a decision rather than an accident. The                 */
/* alternative -- always write 8 -- is simpler to describe and is             */
/* what a caller gets who asks for it explicitly, but it spends eight         */
/* bits on each index of a two-color image where one would do -- a            */
/* row up to eight times longer before compression, though for a row          */
/* only a few pixels wide each depth rounds up to the same byte.              */
/* Since the palette is exact, the narrow depth is exactly as                 */
/* lossless as the wide one: the depths differ in the stream's size           */
/* and in the packing work, never in the pixels.                              */
/*                                                                            */
/* AN EXPLICIT REQUEST IS HONOURED WHEN IT FITS, including a request          */
/* WIDER than necessary -- writing a four-color image at depth 8 is           */
/* wasteful but not wrong, and refusing it would be this function             */
/* overruling a caller who may have a reader in mind that dislikes            */
/* sub-byte indices. Only a depth too narrow to number the entries is         */
/* refused, and the reason names both figures.                                */
/*                                                                            */
/* Arguments:                                                                 */
/*     optIn         : the resolved options, never null.                      */
/*     iEntryCount   : how many distinct colors the palette holds, from       */
/*                     Png_TryBuildPalette; at least 1.                       */
/*     piBitDepthOut : receives the depth to write.                           */
/*     sReason       : receives "" or why the request was refused;            */
/*                     truncating the text never changes the answer.          */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when a depth was resolved; FALSE for a refusal, the output  */
/*           then not to be used.                                             */
/*----------------------------------------------------------------------------*/

static int Png_TryResolvePaletteDepth(const PNGOPT_strctEncodeOptions *optIn,
                                      int iEntryCount, int *piBitDepthOut,
                                      char sReason[])
{
    int iNatural;
    int iRequested;

    /* Nothing resolved and no reason, until the tests below say so. */
    (*piBitDepthOut) = 0;
    Png_SetReason(sReason, IMG_REASON_BYTES, "");

    /* The smallest depth that can number every entry. Written as a    */
    /* ladder rather than as a logarithm because there are only four   */
    /* answers and the boundaries are the interesting part.            */
    if (iEntryCount <= 2)
    {   /* One bit names two colors. */
        iNatural = 1;
    }
    else if (iEntryCount <= 4)
    {   /* Two bits name four. */
        iNatural = 2;
    }
    else if (iEntryCount <= 16)
    {   /* Four bits name sixteen. */
        iNatural = 4;
    }
    else
    {   /* Eight bits name 256, and Png_TryBuildPalette has already   */
        /* refused anything that needs more.                          */
        iNatural = 8;
    }

    /* What the caller asked for, if anything. */
    iRequested = optIn->PNGOPT_iBitDepth;

    if (iRequested == 0)
    {   /* The sentinel: no depth was asked for, so choose one. */
        (*piBitDepthOut) = iNatural;
        return(TRUE);
    }

    if (iRequested != 1 && iRequested != 2 && iRequested != 4 &&
        iRequested != 8 && iRequested != 16)
    {   /* Not a depth the format has at all. Checked separately from   */
        /* the palette rule below so the reason says which of the two   */
        /* things is wrong.                                             */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: a bit depth of %d is not 1, 2, 4, 8 or 16", iRequested);
        return(FALSE);
    }

    if (!Png_IsDepthValidForColorType(iRequested, PNG_COLOR_PALETTE))
    {   /* Depth 16 is the only case that reaches here: the format's     */
        /* table permits palette indices only at depths 1, 2, 4 and 8.   */
        /* The same table the decoder validates IHDR against, reused     */
        /* rather than restated.                                         */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: bit depth %d is not allowed with color type %d", iRequested, PNG_COLOR_PALETTE);
        return(FALSE);
    }

    if ((1 << iRequested) < iEntryCount)
    {   /* Too narrow to number the colors this image actually has.    */
        /* The reason names the count and the depth that would work,   */
        /* because "too narrow" alone leaves the caller guessing at    */
        /* which of the two numbers to change.                         */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: depth %d can name %d palette entries but the image needs %d; depth %d is the narrowest that fits", iRequested, (1 << iRequested), iEntryCount, iNatural);
        return(FALSE);
    }

    /* Every test passed, so the request stands. */
    (*piBitDepthOut) = iRequested;

    /* A depth wide enough to number every entry. */
    return(TRUE);
}

/*-----------------------------------------------------------------------------*/
/* Png_TryBuildPalette:                                                        */
/*                                                                             */
/* Collects the distinct colors of an image into a palette and                 */
/* produces the per-pixel index array that names them.                         */
/*                                                                             */
/* The inverse of Png_BuildPaletteRgba, and it produces the same               */
/* four-bytes-per-entry table that function does, so the two ends of           */
/* the round trip speak one layout.                                            */
/*                                                                             */
/* THE PALETTE IS EXACT AND IS NEVER QUANTISED. An image with more             */
/* colors than 256 is REFUSED, exactly as the BMP module refuses one with      */
/* more colors than its depth can hold. Choosing which colors to               */
/* throw away, and whether to dither, is real work with real choices           */
/* in it; it belongs with GIF, which needs it and whose                        */
/* GIFOPT_iPaletteSize and GIFOPT_bDither exist to control it. A               */
/* silent undithered reduction here would be the worst available               */
/* answer.                                                                     */
/*                                                                             */
/* Colors are numbered in the order they are first ENCOUNTERED,                */
/* scanning top-left to bottom-right. That is arbitrary but it is              */
/* deterministic, which is what matters: the same image always                 */
/* produces the same palette and therefore the same file. It is also           */
/* what the BMP module does, so the two palettising encoders in this library   */
/* number their entries the same way.                                          */
/*                                                                             */
/* THE KEY PACKS ALL FOUR CHANNELS even when the image has three, and          */
/* that is what makes two colors differing only in alpha two entries           */
/* rather than one. Getting it wrong would merge them and silently             */
/* drop the transparency of whichever arrived second.                          */
/*                                                                             */
/* THE INDICES GO INTO THE CALLER's BUFFER, one byte a pixel, so nothing       */
/* sized by the image is allocated here; only the fixed-size table and its     */
/* lookup are made.                                                            */
/*                                                                             */
/* Arguments:                                                                  */
/*     imgIn           : the source image, 8-bit, exactly 3 or 4 channels;     */
/*                       Png_TryResolveColorType guarantees both.              */
/*     ppPaletteOut    : receives a new table, 4 bytes per entry as R, G, B,   */
/*                       A, the caller freeing it; null on failure.            */
/*     piEntryCountOut : receives the number of distinct colors.               */
/*     mbufIndices     : the caller's index buffer, one byte a pixel, the      */
/*                       pixel count or more; a null or shorter one is         */
/*                       refused.  Its bytes are not to be used after a        */
/*                       refusal.                                              */
/*     sReason         : receives "" or why the image was refused;             */
/*                       truncating the text never changes the answer.         */
/*                                                                             */
/* Returns:                                                                    */
/*     int : TRUE when the image fits a 256-entry palette; FALSE for too many  */
/*           colors, a short index buffer or no memory, no table handed over.  */
/*-----------------------------------------------------------------------------*/

static int Png_TryBuildPalette(const IMG_strctBuffer *imgIn, uint8_t **ppPaletteOut,
                                int *piEntryCountOut, IMG_strctBytes mbufIndices,
                                char sReason[])
{
    Png_strctPaletteSlot *mapSeen;
    int iMapSize;
    int iMapSlot;
    int iSlot;
    int bFound;

    uint8_t *pPalette;
    uint8_t *pIndices;
    int iChannels;
    int iPixels;
    int iCount;
    int iIndex;
    int iSrc;
    int iAlpha;
    uint32_t uKey;
    int i;

    /* The table and lookup remain local until the full walk passes. */
    pPalette = 0;
    mapSeen = 0;

    /* Fail closed: no table comes back unless every pixel fits. */
    (*ppPaletteOut) = 0;
    (*piEntryCountOut) = 0;
    Png_SetReason(sReason, IMG_REASON_BYTES, "");

    /* The caller's index buffer, one byte a pixel, tested before any    */
    /* work: the encoder's Work form has already tested it, so this is   */
    /* a guard for the one caller.                                       */
    iChannels = imgIn->IMG_iChannels;
    iPixels = imgIn->IMG_iWidth * imgIn->IMG_iHeight;
    pIndices = mbufIndices.IMGBY_pData;

    if (pIndices == 0 || mbufIndices.IMGBY_iCount < iPixels)
    {   /* No index buffer, or one shorter than the image: refused. */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "PNG encode: the index buffer must hold at least %d bytes", iPixels);
        goto Png_TryBuildPalette_error_cleanup;
    }

    /* A palette of the largest size, filled as colors are met. */
    pPalette = calloc((size_t)(PNG_PALETTE_MAX_ENTRIES * PNG_RGBA_ENTRY_BYTES), sizeof(uint8_t));
    if (pPalette == 0)
    {   /* No memory for the palette table: refused. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: not enough memory for palette");
        goto Png_TryBuildPalette_error_cleanup;
    }

    /* Twice the palette limit keeps the lookup at most half full. Every         */
    /* uint32_t key is possible, so a separate negative index marks emptiness.   */
    iMapSize = PNG_PALETTE_MAX_ENTRIES * 2;
    mapSeen = malloc((size_t)iMapSize * sizeof(*mapSeen));
    if (mapSeen == 0)
    {   /* No memory for the lookup table: refused. */
        Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: not enough memory for palette lookup");
        goto Png_TryBuildPalette_error_cleanup;
    }

    /* A key is read only after its slot has a nonnegative palette number. */
    for (iSlot = 0; iSlot < iMapSize; iSlot++)
    {   /* One initially empty lookup slot per iteration. */
        mapSeen[iSlot].Png_iIndex = -1;
    }

    /* The first previously unseen color receives palette number zero. */
    iCount = 0;

    for (i = 0; i < iPixels; i++)
    {   /* One pixel per iteration, in reading order. */
        iSrc = i * iChannels;

        if (iChannels == IMG_CHANNELS_RGBA)
        {   /* The buffer carries its own alpha. */
            iAlpha = (int)imgIn->IMG_pSamples8[iSrc + 3];
        }
        else
        {   /* Three channels, so every pixel is fully opaque. */
            iAlpha = IMG_OPAQUE_8;
        }

        /* Pack the four channels into one unsigned key. Unsigned          */
        /* rather than int because the red byte occupies the top           */
        /* eight bits. A signed interpretation is negative for red above   */
        /* 127; unsigned also makes these high-byte shifts defined in C.   */
        uKey = (((uint32_t)imgIn->IMG_pSamples8[iSrc]) << 24) |
               (((uint32_t)imgIn->IMG_pSamples8[iSrc + 1]) << 16) |
               (((uint32_t)imgIn->IMG_pSamples8[iSrc + 2]) << 8) |
                ((uint32_t)iAlpha);

        /* Hash every channel, but number colors only by first appearance. */
        iMapSlot = (int)((((uKey >> 24) & 255u) * 3u +
                         ((uKey >> 16) & 255u) * 5u +
                         ((uKey >> 8) & 255u) * 7u +
                         (uKey & 255u) * 11u) & (uint32_t)(iMapSize - 1));

        /* Not found yet: the probe walks on from the hashed slot until    */
        /* it meets this key or an empty slot, which the half-full table   */
        /* guarantees it will.                                             */
        iIndex = 0;
        bFound = FALSE;
        while (mapSeen[iMapSlot].Png_iIndex >= 0)
        {   /* One occupied slot per iteration; exact keys decide equality. */
            if (mapSeen[iMapSlot].Png_uKey == uKey)
            {   /* Reuse the palette number first assigned to this RGBA value. */
                iIndex = mapSeen[iMapSlot].Png_iIndex;
                bFound = TRUE;
                break;
            }

            /* At most half the power-of-two table is occupied. */
            iMapSlot = (iMapSlot + 1) & (iMapSize - 1);
        }

        if (!bFound)
        {   /* A color not seen before; give it the next slot. */
            if (iCount >= PNG_PALETTE_MAX_ENTRIES)
            {   /* Out of palette entries. Refuse rather than reduce.     */
                /* A quantiser does exist, in the GIF module, and it is   */
                /* deliberately not reached from here because a caller    */
                /* asking for color type 3 asked for a PALETTE, not for   */
                /* an approximation of their image, and PNG carries no    */
                /* option to request one.  A caller who wants a lossy     */
                /* reduction asks GIF for one; a caller who wants this    */
                /* image losslessly leaves PNGOPT_iColorType at 0 and     */
                /* gets the source's natural non-palettised color type.   */
                Png_SetReason(sReason, IMG_REASON_BYTES, "PNG encode: the image has more than %d distinct colors, which a palette cannot hold; this encoder takes an EXACT palette and never quantises", PNG_PALETTE_MAX_ENTRIES);
                goto Png_TryBuildPalette_error_cleanup;
            }

            /* The next slot, remembered for the color's later pixels. */
            iIndex = iCount;
            mapSeen[iMapSlot].Png_uKey = uKey;
            mapSeen[iMapSlot].Png_iIndex = iIndex;

            /* The new entry, alpha included. */
            pPalette[(iIndex * PNG_RGBA_ENTRY_BYTES)]     = imgIn->IMG_pSamples8[iSrc];
            pPalette[(iIndex * PNG_RGBA_ENTRY_BYTES) + 1] = imgIn->IMG_pSamples8[iSrc + 1];
            pPalette[(iIndex * PNG_RGBA_ENTRY_BYTES) + 2] = imgIn->IMG_pSamples8[iSrc + 2];
            pPalette[(iIndex * PNG_RGBA_ENTRY_BYTES) + 3] = (uint8_t)iAlpha;

            /* One more entry used. */
            iCount = iCount + 1;
        }

        /* Found or just added, and at most 255, as a byte holds. */
        pIndices[i] = (uint8_t)iIndex;
    }

    /* The lookup table freed; only the palette leaves, the indices being   */
    /* already in the caller's buffer.                                      */
    free(mapSeen);

    /* Handed back only now that every pixel fitted. */
    (*ppPaletteOut) = pPalette;
    (*piEntryCountOut) = iCount;

    /* Every pixel now has an index, and every index a color. A         */
    /* validated buffer has at least one pixel, so iCount is at least   */
    /* one and the depth ladder above always has something to size.     */
    return(TRUE);

    /* A refusal: everything made here freed, no table handed back; the   */
    /* caller's index buffer stays the caller's.                          */
Png_TryBuildPalette_error_cleanup:
    free(mapSeen);
    free(pPalette);

    /* FALSE: refused; sReason says why. */
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* Png_MakeIndexImage:                                                        */
/*                                                                            */
/* Wraps a per-pixel palette index array in a one-channel 8-bit               */
/* IMG_strctBuffer so the ordinary filter and packing stages can write        */
/* it without knowing it is a palette.                                        */
/*                                                                            */
/* WHY A BUFFER RATHER THAN A SPECIAL PATH. The packing and filtering         */
/* a palettised scanline needs is EXACTLY what a one-channel image            */
/* needs at the same depth -- one sample per pixel, packed most               */
/* significant first, filtered with a step of one byte below depth 8.         */
/* Handing the filter stage (Png_TryBuildFilteredStreamInto, for the image    */
/* or for each Adam7 pass) a buffer whose                                     */
/* samples happen to be indices reuses all of it, and keeps                   */
/* interlaced palettised output working for free: the Adam7 gather            */
/* sees an ordinary one-channel image.                                        */
/*                                                                            */
/* THE ONE THING THAT IS NOT ORDINARY is that these samples must NOT          */
/* be scaled when they are packed sub-byte, which is why the scale            */
/* travels as an argument and is chosen by Png_PackScaleFor from the          */
/* color type rather than from the depth alone.                               */
/*                                                                            */
/* THE RECORD IS LAID OVER THE INDICES THEMSELVES, never a copy: the          */
/* caller's record points at the index array, so nothing is allocated.        */
/*                                                                            */
/* Arguments:                                                                 */
/*     iWidth      : the image's width in pixels.                             */
/*     iHeight     : its height in pixels.                                    */
/*     mbufIndices : one index per pixel, row major, width times height of    */
/*                   them or more.                                            */
/*     imgIo       : the caller's record, set here to the index image's       */
/*                   shape over mbufIndices; it owns nothing.                 */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the record describes the index image.                           */
/*----------------------------------------------------------------------------*/

static void Png_MakeIndexImage(int iWidth, int iHeight, IMG_strctBytes mbufIndices, IMG_strctBuffer *imgIo)
{
    /* One gray 8-bit sample a pixel -- the index -- over the caller's   */
    /* array, owning nothing, so a release frees nothing.                */
    memset(imgIo, 0, sizeof(*imgIo));
    imgIo->IMG_iWidth = iWidth;
    imgIo->IMG_iHeight = iHeight;
    imgIo->IMG_iChannels = IMG_CHANNELS_GRAY;
    imgIo->IMG_iBitsPerSample = IMG_BITS_8;
    imgIo->IMG_pSamples8 = mbufIndices.IMGBY_pData;
    imgIo->IMG_iSamples8Length = mbufIndices.IMGBY_iCount;
}

/*----------------------------------------------------------------------------*/
/* Png_BuildPlteData:                                                         */
/*                                                                            */
/* The body of a PLTE chunk: three bytes per entry, red then green            */
/* then blue.                                                                 */
/*                                                                            */
/* Alpha is dropped here on purpose rather than lost -- PLTE has no           */
/* room for it and Png_BuildPaletteTrnsData writes it into the tRNS           */
/* chunk instead. That split is the format's, not this library's.             */
/*                                                                            */
/* The entry count came from Png_TryBuildPalette, which caps it at 256.       */
/* Allocation can still fail; a null pointer reports that to the caller.      */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrPaletteRgba : four bytes per entry, from Png_TryBuildPalette.       */
/*     iEntryCount    : how many entries to write.                            */
/*                                                                            */
/* Returns:                                                                   */
/*     uint8_t * : a new array, exactly three bytes per entry, the caller     */
/*                 freeing it; null when there is no memory for it.           */
/*----------------------------------------------------------------------------*/

static uint8_t *Png_BuildPlteData(const uint8_t arrPaletteRgba[], int iEntryCount)
{
    uint8_t *pPlte;
    int i;

    /* Sized to the entries in use, not the working table's 256; the   */
    /* caller frees it.                                                */
    pPlte = calloc((size_t)(iEntryCount * PNG_PALETTE_ENTRY_BYTES), sizeof(uint8_t));
    if (pPlte == 0)
    {   /* No memory for the body: null, which the caller refuses on. */
        return(0);
    }

    for (i = 0; i < iEntryCount; i++)
    {   /* Four bytes in, three bytes out. */
        pPlte[(i * PNG_PALETTE_ENTRY_BYTES)]     =
            arrPaletteRgba[(i * PNG_RGBA_ENTRY_BYTES)];
        pPlte[(i * PNG_PALETTE_ENTRY_BYTES) + 1] =
            arrPaletteRgba[(i * PNG_RGBA_ENTRY_BYTES) + 1];
        pPlte[(i * PNG_PALETTE_ENTRY_BYTES) + 2] =
            arrPaletteRgba[(i * PNG_RGBA_ENTRY_BYTES) + 2];
    }

    /* The chunk body, ready for Png_WriteChunkInto. */
    return(pPlte);
}

/*---------------------------------------------------------------------------------*/
/* Png_BuildPaletteTrnsData:                                                       */
/*                                                                                 */
/* The body of a tRNS chunk for a palettised image: one alpha byte                 */
/* per entry, with trailing opaque entries omitted.                                */
/*                                                                                 */
/* TRAILING OPAQUE ENTRIES ARE IMPLIED, so writing them is waste. The              */
/* format says every entry the chunk does not reach is fully opaque,               */
/* which is the rule Png_BuildPaletteRgba relies on when decoding, so              */
/* an image whose first three entries are transparent and whose                    */
/* remaining two hundred are not needs three bytes rather than two                 */
/* hundred and three.                                                              */
/*                                                                                 */
/* THE TRIM STOPS AT ONE ENTRY AND NEVER AT ZERO, which is the one                 */
/* thing here that is not obvious. A fully opaque palette would trim               */
/* away to nothing, and an empty tRNS is a chunk that says nothing                 */
/* while still announcing that the image has transparency -- legal by              */
/* the length rule, pointless, and the sort of thing a strict reader               */
/* elsewhere may well reject. One byte of 255 says the same thing                  */
/* unambiguously. That case is not hypothetical: it is exactly what                */
/* an RGBA buffer with no actual transparency produces, and the                    */
/* chunk is written for it because the OUTPUT SHAPE FOLLOWS THE INPUT              */
/* SHAPE -- see the tRNS decision in PNG_TryEncodeIntoWork.                        */
/*                                                                                 */
/* Arguments:                                                                      */
/*     arrPaletteRgba : four bytes per entry, from Png_TryBuildPalette.            */
/*     iEntryCount    : how many entries the palette holds, 1 to 256.              */
/*     piLengthOut    : receives the chunk body's length; 0 on failure.            */
/*                                                                                 */
/* Returns:                                                                        */
/*     uint8_t * : a new array of the alphas through the last entry that is not    */
/*                 opaque, at least one byte, the caller freeing it; null when     */
/*                 the entry count is outside 1 to 256 or there is no memory.      */
/*---------------------------------------------------------------------------------*/

static uint8_t *Png_BuildPaletteTrnsData(const uint8_t arrPaletteRgba[], int iEntryCount,
                                         int *piLengthOut)
{
    uint8_t *pTrns;
    int iKeep;
    int i;

    /* The length stays 0 until the alpha table is complete. */
    *piLengthOut = 0;

    if (iEntryCount < 1 || iEntryCount > PNG_PALETTE_MAX_ENTRIES)
    {   /* An entry count outside 1 to 256: null.  A guard -- the      */
        /* palette builder caps the count -- kept before the size is   */
        /* converted for the allocation.                               */
        return(0);
    }

    /* The trim below works down from every entry. */
    iKeep = iEntryCount;

    while (iKeep > 1 &&
           arrPaletteRgba[((iKeep - 1) * PNG_RGBA_ENTRY_BYTES) + 3] ==
               (uint8_t)IMG_OPAQUE_8)
    {   /* This entry is opaque and is the last one, so the decoder   */
        /* will assume opacity for it anyway.                         */
        iKeep = iKeep - 1;
    }

    /* Exactly as long as the trim left it; the caller frees it. */
    pTrns = calloc((size_t)(iKeep), sizeof(uint8_t));
    if (pTrns == 0)
    {   /* No memory for the body: null, which the caller refuses on. */
        return(0);
    }

    for (i = 0; i < iKeep; i++)
    {   /* One alpha per entry the chunk still reaches. */
        pTrns[i] = arrPaletteRgba[(i * PNG_RGBA_ENTRY_BYTES) + 3];
    }

    /* The body's length, handed back once every alpha is copied. */
    *piLengthOut = iKeep;

    /* The chunk body, ready for Png_WriteChunkInto. */
    return(pTrns);
}

/*----------------------------------------------------------------------------*/
/* Png_ColorTypeForChannels:                                                  */
/*                                                                            */
/* The color type that stores a given channel count without loss.             */
/* The inverse of PNG_SamplesForColorType for the four non-palettised         */
/* types, and written separately rather than by searching that one,           */
/* because a reader following the encoder should not have to run a            */
/* table backwards in their head.                                             */
/*                                                                            */
/* Arguments:                                                                 */
/*     iChannels  : 1, 2, 3 or 4.                                             */
/*                                                                            */
/* Returns:                                                                   */
/*     int        : PNG_COLOR_GRAY, _GRAY_ALPHA, _RGB or _RGBA.               */
/*----------------------------------------------------------------------------*/

static int Png_ColorTypeForChannels(int iChannels)
{
    if (iChannels == IMG_CHANNELS_GRAY_ALPHA)
    {   /* Grey and alpha. */
        return(PNG_COLOR_GRAY_ALPHA);
    }

    if (iChannels == IMG_CHANNELS_RGB)
    {   /* Red, green, blue. */
        return(PNG_COLOR_RGB);
    }

    if (iChannels == IMG_CHANNELS_RGBA)
    {   /* Red, green, blue, alpha. */
        return(PNG_COLOR_RGBA);
    }

    /* One channel: a grey level. IMG_TryValidate has already refused   */
    /* any count outside 1 to 4, so this is the only case left.         */
    return(PNG_COLOR_GRAY);
}

/*----------------------------------------------------------------------------*/
/* Png_BuildIhdrData:                                                         */
/*                                                                            */
/* The thirteen bytes of an IHDR chunk's payload.                             */
/*                                                                            */
/* Arguments:                                                                 */
/*     iWidth      : Image width in pixels.                                   */
/*     iHeight     : Image height in pixels.                                  */
/*     iBitDepth   : Bits per sample.                                         */
/*     iColorType  : PNG color type.                                          */
/*     iInterlace  : PNG_INTERLACE_NONE or PNG_INTERLACE_ADAM7.               */
/*                                                                            */
/* Returns:                                                                   */
/*     uint8_t * : a new thirteen-byte body, big-endian throughout, the       */
/*                 caller freeing it; null when the writer refuses (no        */
/*                 memory).                                                   */
/*----------------------------------------------------------------------------*/

static uint8_t *Png_BuildIhdrData(int iWidth, int iHeight, int iBitDepth,
                                  int iColorType, int iInterlace)
{
    uint8_t *pIhdr;
    int iIhdrLength;

    BYTEW_strctWriter bwIhdr;

    /* The copy and the writer start empty, so the shared exit releases   */
    /* whichever was made.                                                */
    pIhdr = 0;
    bwIhdr.BYTEW_pBuffer = 0;
    bwIhdr.BYTEW_iCapacity = 0;
    bwIhdr.BYTEW_iCount = 0;

    /* In the specification's order: the two sizes, the depth, the    */
    /* color type, compression method 0 and filter method 0, each     */
    /* the only one defined, then the interlace the caller decided.   */
    if (!BYTEW_Init(&bwIhdr, PNG_IHDR_DATA_SIZE))
    {   /* No memory for the writer: null. */
        goto Png_BuildIhdrData_error_cleanup;
    }

    if (!BYTEW_WriteU32BE(&bwIhdr, (uint32_t)iWidth))
    {   /* Stop at the first refused append; later bytes must not be written. */
        goto Png_BuildIhdrData_error_cleanup;
    }

    if (!BYTEW_WriteU32BE(&bwIhdr, (uint32_t)iHeight))
    {   /* Stop at the first refused append; later bytes must not be written. */
        goto Png_BuildIhdrData_error_cleanup;
    }

    if (!BYTEW_WriteU8(&bwIhdr, iBitDepth))
    {   /* Stop at the first refused append; later bytes must not be written. */
        goto Png_BuildIhdrData_error_cleanup;
    }

    if (!BYTEW_WriteU8(&bwIhdr, iColorType))
    {   /* Stop at the first refused append; later bytes must not be written. */
        goto Png_BuildIhdrData_error_cleanup;
    }

    if (!BYTEW_WriteU8(&bwIhdr, 0))
    {   /* Stop at the first refused append; later bytes must not be written. */
        goto Png_BuildIhdrData_error_cleanup;
    }

    if (!BYTEW_WriteU8(&bwIhdr, 0))
    {   /* Stop at the first refused append; later bytes must not be written. */
        goto Png_BuildIhdrData_error_cleanup;
    }

    if (!BYTEW_WriteU8(&bwIhdr, iInterlace))
    {   /* Stop at the first refused append; later bytes must not be written. */
        goto Png_BuildIhdrData_error_cleanup;
    }

    /* The thirteen bytes copied out of the writer, into an array the   */
    /* caller frees.                                                    */
    if (!BYTEW_ToArray(&bwIhdr, &pIhdr, &iIhdrLength))
    {   /* No memory for the copy: null. */
        goto Png_BuildIhdrData_error_cleanup;
    }

    /* The writer released; the copy is apart from it. */
    BYTEW_Release(&bwIhdr);

    /* IHDR's fixed-length payload. */
    return(pIhdr);

    /* A refusal: the writer and any copy released. */
Png_BuildIhdrData_error_cleanup:
    BYTEW_Release(&bwIhdr);
    free(pIhdr);

    /* Null: the writer refused (no memory), which the encoder reports. */
    return(0);
}

/*----------------------------------------------------------------------------*/
/* Png_FilteredStreamSizes:                                                   */
/*                                                                            */
/* The sizes Png_TryBuildFilteredStreamInto's buffers must have, for          */
/* an image written at a depth: one packed scanline's bytes, and the          */
/* whole filtered stream's, a filter byte and a packed row per                */
/* scanline. Worked in an int64_t, since a wide image at 16 bits per          */
/* sample multiplies past int; the caller decides what fits.                  */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn         : a validated image at the channels being written.       */
/*     iBitDepth     : the resolved depth to write, 1 to 16.                  */
/*     piRowBytes    : receives one packed row's bytes.                       */
/*     plStreamBytes : receives every row plus one filter byte per row.       */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the two sizes come back through the output arguments.           */
/*----------------------------------------------------------------------------*/

static void Png_FilteredStreamSizes(const IMG_strctBuffer *imgIn, int iBitDepth,
                                    int *piRowBytes, int64_t *plStreamBytes)
{
    int64_t lRow;

    /* A row's bits rounded up to whole bytes, as PNG packs them. */
    lRow = (((int64_t)imgIn->IMG_iWidth * (int64_t)imgIn->IMG_iChannels *
             (int64_t)iBitDepth) + 7) / 8;

    /* The row as an int (the stream's own check bounds it), and the   */
    /* stream: each scanline's filter byte and its row.                */
    *piRowBytes = (int)lRow;
    *plStreamBytes = (lRow + 1) * (int64_t)imgIn->IMG_iHeight;
}

/*----------------------------------------------------------------------------*/
/* Png_TryBuildFilteredStreamInto:                                            */
/*                                                                            */
/* Turns an image -- 8-bit or 16-bit samples, packed to whichever             */
/* depth from 1 to 16 is being written -- into the filter-byte-plus-          */
/* residuals stream a PNG's zlib payload carries, choosing a filter           */
/* per scanline.                                                              */
/*                                                                            */
/* Transcoded from lodepng.cpp (lvandeve/lodepng, version 20260119,           */
/* commit ed6fe582), the LFS_MINSUM branch of its filter function             */
/* together with filterScanline.                                              */
/*                                                                            */
/* THE FILTER CHOICE IS FREE AND THAT IS WHY IT NEEDS A HEURISTIC.            */
/* Any of the five produces a valid file and no decoder cares which;          */
/* the choice only affects how well the row then deflates. lodepng's          */
/* default strategy, and the conventional one, is to filter the row           */
/* five ways and keep whichever gives the smallest approximate total absolute */
/* deviation, on the reasoning that the flattest byte distribution            */
/* compresses best. It is a heuristic, not an optimum -- the only             */
/* way to know which filter actually deflates smallest is to deflate          */
/* five times -- and it is not worth improving here, because what             */
/* matters is that the file is CORRECT and small enough, not that it          */
/* is minimal. lodepng can override MINSUM for palette or sub-byte images     */
/* with filter_palette_zero; this function does not apply that override.      */
/*                                                                            */
/* THE COST FUNCTION TREATS FILTER 0 DIFFERENTLY, faithfully to the           */
/* source, and the asymmetry is deliberate there. For the four                */
/* differencing filters a residual byte is a SIGNED value, so 250             */
/* means -6 and is cheap; for filter None the byte is the sample              */
/* itself and 250 means 250. lodepng's own comment notes the effect:          */
/* filter None is almost never chosen, and that is justified.                 */
/*                                                                            */
/* THE PREDICTION COMES FROM THE SOURCE ROW ABOVE, not from a                 */
/* reconstruction, which is correct and is the mirror of the                  */
/* decoder's rule rather than a contradiction of it: on this side the         */
/* source IS what the decoder will reconstruct. Row 0 predicts from a         */
/* zero-filled row, which makes the five filters degenerate into              */
/* exactly the no-previous-row variants lodepng writes out by hand --         */
/* Up becomes None, Paeth becomes Sub, Average halves only the left           */
/* neighbour -- so those variants are not needed here for the same            */
/* reason the decoder does not need stb's first_row_filter table.             */
/*                                                                            */
/* A PACKING STAGE SITS IN FRONT OF THE FILTER LOOP, and it is why            */
/* the wider output shapes cost almost nothing. Reading the sample            */
/* array directly works only while one sample is one byte. Every              */
/* other depth needs the row turned into its ON-THE-WIRE bytes first          */
/* -- two per sample at 16, several samples per byte below 8 -- and           */
/* the filters then work on those bytes knowing nothing about the             */
/* depth, exactly as the decoder's unfilter does. Pack, then filter;          */
/* never the reverse.                                                         */
/*                                                                            */
/* IT ALLOCATES NOTHING: the stream goes into the caller's array, and         */
/* the scratch rows are the caller's too, their sizes given by                */
/* Png_FilteredStreamSizes.  A caller that encodes image after image          */
/* makes them once.  A buffer too small for the image is refused,             */
/* nothing written past it.                                                   */
/*                                                                            */
/* IT IS ALSO WHAT AN ADAM7 PASS GOES THROUGH, unchanged, which is            */
/* the whole of why interlaced output costs so little. A pass is a            */
/* complete little image on its own geometry, filtered and padded             */
/* entirely independently of its neighbours, so                               */
/* Png_TryBuildInterlacedStream gathers each one into the caller's pass       */
/* buffer and comes here, writing after the passes before it. The             */
/* mirror of the decoder, which sends every pass through the one              */
/* Png_TryUnfilterImage.                                                      */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn       : a validated image whose channel count already matches    */
/*                   the color type being written -- for a palettised file    */
/*                   the ONE-CHANNEL index image, not the caller's pixels.    */
/*     iBitDepth   : the depth to write, already resolved and already         */
/*                   checked to be reachable from the buffer without loss.    */
/*     iColorType  : the color type being written; needed only to decide      */
/*                   whether sub-byte samples are scaled (Png_PackScaleFor).  */
/*     mbufOut     : the caller's buffer for the filtered stream.  A null     */
/*                   pointer is refused, as it is for each scratch below.     */
/*     iOutOffset  : where the stream starts; the stream's whole size         */
/*                   (Png_FilteredStreamSizes) must fit from there.           */
/*     mbufRow     : the caller's scratch for one packed row.                 */
/*     mbufPrev    : the caller's previous-row scratch, the same size; what   */
/*                   it holds on entry is ignored.                            */
/*     mbufAttempt : the caller's scratch for PNG_FILTER_COUNT packed rows.   */
/*     sReason     : receives "" on success, or which buffer is too small.    */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE fills the whole stream, allocating nothing.  FALSE when a   */
/*           buffer is too small, refused before any caller byte is written.  */
/*----------------------------------------------------------------------------*/

static int Png_TryBuildFilteredStreamInto(const IMG_strctBuffer *imgIn,
                                          int iBitDepth, int iColorType,
                                          IMG_strctBytes mbufOut,
                                          int iOutOffset, IMG_strctBytes mbufRow, IMG_strctBytes mbufPrev, IMG_strctBytes mbufAttempt, char sReason[])
{
    uint8_t *pOut;
    int iOutCapacity;
    uint8_t *pRow;
    int iRowCapacity;
    uint8_t *pPrev;
    int iPrevCapacity;
    uint8_t *pAttempt;
    int iAttemptCapacity;
    int64_t lCost;
    int64_t lSmallest;
    int64_t lStreamBytes;
    int iSamplesPerRow;
    int iPackedRowBytes;
    int iByteWidth;
    int iSampleScale;
    int iBestType;
    int iType;
    int iPos;
    int j;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pOut = mbufOut.IMGBY_pData;
    iOutCapacity = mbufOut.IMGBY_iCount;
    pRow = mbufRow.IMGBY_pData;
    iRowCapacity = mbufRow.IMGBY_iCount;
    pPrev = mbufPrev.IMGBY_pData;
    iPrevCapacity = mbufPrev.IMGBY_iCount;
    pAttempt = mbufAttempt.IMGBY_pData;
    iAttemptCapacity = mbufAttempt.IMGBY_iCount;

    /* Clear until a buffer is found too small. */
    Png_SetReason(sReason, IMG_REASON_BYTES, "");

    /* The row's shape at this depth, and the two per-depth facts. */
    Png_FilteredStreamSizes(imgIn, iBitDepth, &iPackedRowBytes, &lStreamBytes);
    iSamplesPerRow = imgIn->IMG_iWidth * imgIn->IMG_iChannels;
    iByteWidth = Png_FilterStepFor(iBitDepth, imgIn->IMG_iChannels);
    iSampleScale = Png_PackScaleFor(iBitDepth, iColorType);

    /* Every buffer checked before a byte is written, so a refusal   */
    /* leaves the caller's arrays as they were.                      */
    if (pOut == 0 || iOutCapacity < 0 || iOutOffset < 0 ||
        (int64_t)iOutOffset + lStreamBytes > (int64_t)iOutCapacity)
    {   /* No output buffer, or the stream would run past its end.  A   */
        /* null pointer is reported in the same size wording.           */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "the filtered stream needs %lld bytes from offset %d of a %d-byte array",
                      (long long)lStreamBytes, iOutOffset, iOutCapacity);
        return(FALSE);
    }

    if (pRow == 0 || pPrev == 0 || iRowCapacity < iPackedRowBytes ||
        iPrevCapacity < iPackedRowBytes)
    {   /* A row scratch missing, or shorter than one packed row. */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "a row buffer is shorter than the %d-byte packed row",
                      iPackedRowBytes);
        return(FALSE);
    }

    if (pAttempt == 0 ||
        (int64_t)iAttemptCapacity < (int64_t)iPackedRowBytes * PNG_FILTER_COUNT)
    {   /* The attempts' scratch missing, or unable to hold the five   */
        /* filtered rows.                                              */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "the attempt buffer is shorter than %d packed rows of %d bytes",
                      PNG_FILTER_COUNT, iPackedRowBytes);
        return(FALSE);
    }

    /* The previous row starts zero-filled, which stands in for "no   */
    /* row above" and makes row 0 correct with no special case --     */
    /* the same trick the decoder uses, and the reason lodepng's      */
    /* no-previous-row filter variants are not needed here. It is     */
    /* cleared here because the caller's buffer may hold the last     */
    /* image's row.                                                   */
    memset(pPrev, 0, (size_t)iPackedRowBytes);

    /* The stream is written from the caller's offset onward. */
    iPos = iOutOffset;

    /* Definite for the compiler; each row's first attempt seeds them. */
    iBestType = PNG_FILTER_NONE;
    lSmallest = 0;

    for (j = 0; j < imgIn->IMG_iHeight; j++)
    {   /* One scanline per iteration: pack it, then filter it five   */
        /* ways and keep the cheapest.                                */
        Png_PackScanline(imgIn, j, iBitDepth, iSamplesPerRow,
                         iSampleScale, IMG_Bytes(pRow, iPackedRowBytes));

        for (iType = PNG_FILTER_NONE; iType <= PNG_FILTER_PAETH; iType++)
        {   /* Filter the packed row every way. */
            Png_FilterScanlineInto(pRow, 0, pPrev, iPackedRowBytes,
                                   iByteWidth, iType, pAttempt,
                                   iType * iPackedRowBytes);

            /* The cost belongs to this attempt's packed row only. */
            lCost = Png_ScanlineCost(pAttempt, iType * iPackedRowBytes,
                                    iPackedRowBytes, iType);

            if (iType == PNG_FILTER_NONE || lCost < lSmallest)
            {   /* The first attempt always seeds the comparison;       */
                /* after that only a strict improvement wins, so ties   */
                /* go to the earlier filter and the choice is stable.   */
                iBestType = iType;
                lSmallest = lCost;
            }
        }

        /* The winner's filter byte, then its residuals, and the   */
        /* place for the next scanline past them.                  */
        pOut[iPos] = (uint8_t)iBestType;
        memmove(pOut + iPos + 1, pAttempt + iBestType * iPackedRowBytes,
                (size_t)iPackedRowBytes);
        iPos = iPos + 1 + iPackedRowBytes;

        /* The next row predicts from THIS row's PACKED bytes, which   */
        /* is what the decoder will have reconstructed by then.        */
        memmove(pPrev, pRow, (size_t)iPackedRowBytes);
    }

    /* Filter bytes and residuals, ready for the compressor. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Png_TryBuildInterlacedStream:                                              */
/*                                                                            */
/* Builds the filtered stream of an Adam7 image: the seven passes in          */
/* order, each gathered into a dense little image and filtered on its         */
/* own geometry.                                                              */
/*                                                                            */
/* THE MIRROR OF Png_TryDeinterlace, AND IT REUSES THE SAME FOUR              */
/* TABLES. Pass p carries the pixels at                                       */
/*                                                                            */
/*     x = PNG_arrAdam7Xorig[p] + (i * PNG_arrAdam7Xspacing[p])               */
/*     y = PNG_arrAdam7Yorig[p] + (j * PNG_arrAdam7Yspacing[p])               */
/*                                                                            */
/* and is stored as though it were a complete image of its own -- its         */
/* own width, its own row padding, its own filter byte per row. That          */
/* is why the whole of the encoding work here is a gather and a loop:         */
/* Png_TryBuildFilteredStreamInto already does everything one pass needs.     */
/*                                                                            */
/* AN EMPTY PASS IS SKIPPED ENTIRELY -- no rows and NOT EVEN A FILTER         */
/* BYTE. This is the single rule the format punishes hardest, and it          */
/* is the same rule the decoder turns on: a one-pixel-wide image has          */
/* at least three empty passes, and emitting so much as one byte for          */
/* a pass that should not exist puts every later pass out of step for the     */
/* reader. Writing nothing here and consuming nothing there is what           */
/* makes the two agree.                                                       */
/*                                                                            */
/* THE STREAM CAN BE LARGER THAN THE FLAT ONE, which is worth expecting       */
/* rather than discovering: every pass pays its own row padding and           */
/* its own filter byte, so a 9x9 image writes 19 filter bytes, one per        */
/* pass row, where the flat form writes 9, plus any per-pass padding.         */
/* Interlacing buys progressive display, not size.                            */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn       : the image to write -- for a palettised file the          */
/*                   one-channel index image, exactly as the flat path        */
/*                   receives.                                                */
/*     iBitDepth   : the depth to write.                                      */
/*     iColorType  : the color type being written.                            */
/*     mbufOut     : the caller's stream buffer, the seven passes' filtered   */
/*                   bytes written end to end from its start; a shorter one   */
/*                   is refused.                                              */
/*     mbufPass8   : the caller's pass buffer at 8 bits (the largest pass's   */
/*                   samples or more); null at 16.                            */
/*     mbufPass16  : the same at 16 bits; null at 8.                          */
/*     mbufRow     : the caller's packed-row scratch, as the flat path's.     */
/*     mbufPrev    : the caller's previous-row scratch.                       */
/*     mbufAttempt : the caller's PNG_FILTER_COUNT-row scratch.               */
/*     piLengthOut : receives the stream's length, 0 on failure.              */
/*     sReason     : receives "" or which pass could not be built;            */
/*                   truncating the text never changes the answer.            */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the caller's buffer holds the whole stream; FALSE for  */
/*           a refusal (too large, or a buffer short).  Nothing is allocated. */
/*----------------------------------------------------------------------------*/

static int Png_TryBuildInterlacedStream(const IMG_strctBuffer *imgIn, int iBitDepth,
                                        int iColorType, IMG_strctBytes mbufOut,
                                        IMG_strctBytes mbufPass8, IMG_strctUShorts mbufPass16,
                                        IMG_strctBytes mbufRow, IMG_strctBytes mbufPrev,
                                        IMG_strctBytes mbufAttempt,
                                        int *piLengthOut, char sReason[])
{
    int64_t lTotal;
    int64_t lPassRowBytes;
    char sPrefix[PNG_REASON_PREFIX_SIZE];
    IMG_strctBuffer imgPass;
    int iPos;
    int iPassWidth;
    int iPassHeight;
    int p;

    /* Fail closed: no length unless every pass below is written. */
    *piLengthOut = 0;
    Png_SetReason(sReason, IMG_REASON_BYTES, "");

    /* The stream's exact size, counted in an int64_t over the passes as   */
    /* the filter stage writes them: each pass's rows at its               */
    /* own packed width, and a filter byte per row. So the caller's        */
    /* buffer is tested once, and an image whose passes would pass the     */
    /* largest array is refused here rather than by a pass partway.        */
    lTotal = 0;

    for (p = 0; p < PNG_ADAM7_PASSES; p++)
    {   /* One pass's share per iteration; an empty pass adds nothing. */
        iPassWidth = Png_Adam7PassWidth(imgIn->IMG_iWidth, p);
        iPassHeight = Png_Adam7PassHeight(imgIn->IMG_iHeight, p);

        if (iPassWidth > 0 && iPassHeight > 0)
        {   /* Its packed rows and their filter bytes. */
            lPassRowBytes = (((int64_t)iPassWidth *
                              (int64_t)imgIn->IMG_iChannels *
                              (int64_t)iBitDepth) + 7) / 8;
            lTotal = lTotal + ((lPassRowBytes + 1) * (int64_t)iPassHeight);
        }
    }

    if (lTotal > (int64_t)INT_MAX)
    {   /* Too large for one array: refused, with the size it needs. */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "PNG encode: the interlaced image data would be %lld bytes, past the largest array",
                      (long long)lTotal);
        return(FALSE);
    }

    if ((int64_t)mbufOut.IMGBY_iCount < lTotal)
    {   /* The caller's stream buffer shorter than the seven passes. */
        Png_SetReason(sReason, IMG_REASON_BYTES,
                      "PNG encode: the interlaced image data needs a %lld-byte buffer", (long long)lTotal);
        return(FALSE);
    }

    /* The passes are written end to end from the buffer's start. */
    iPos = 0;

    for (p = 0; p < PNG_ADAM7_PASSES; p++)
    {   /* One pass per iteration, in stream order. */
        iPassWidth  = Png_Adam7PassWidth(imgIn->IMG_iWidth, p);
        iPassHeight = Png_Adam7PassHeight(imgIn->IMG_iHeight, p);

        if (iPassWidth <= 0 || iPassHeight <= 0)
        {   /* This pass's grid lands on no pixel of this image, so   */
            /* it is absent from the stream and contributes not one   */
            /* byte.                                                  */
            continue;
        }

        /* A record of this call's own laid over the caller's pass     */
        /* buffer, at the pass's shape, so nothing is allocated; the   */
        /* caller sized the buffer for the largest pass.               */
        memset(&imgPass, 0, sizeof(imgPass));
        imgPass.IMG_iWidth = iPassWidth;
        imgPass.IMG_iHeight = iPassHeight;
        imgPass.IMG_iChannels = imgIn->IMG_iChannels;
        imgPass.IMG_iBitsPerSample = imgIn->IMG_iBitsPerSample;
        imgPass.IMG_pSamples8 = mbufPass8.IMGBY_pData;
        imgPass.IMG_iSamples8Length = mbufPass8.IMGBY_iCount;
        imgPass.IMG_pSamples16 = mbufPass16.IMGUS_pData;
        imgPass.IMG_iSamples16Length = mbufPass16.IMGUS_iCount;
        Png_GatherAdam7Pass(imgIn, p, iPassWidth, iPassHeight, &imgPass);

        /* Filtered as a whole image of its own, straight into the caller's   */
        /* stream after the passes before it, with the caller's row           */
        /* scratch.                                                           */
        if (!Png_TryBuildFilteredStreamInto(&imgPass, iBitDepth, iColorType, mbufOut, iPos,
                                            mbufRow, mbufPrev, mbufAttempt, sReason))
        {   /* The pass's stream could not be built: its reason kept, the   */
            /* pass named in front of it.                                   */
            Png_SetReason(sPrefix, (int)sizeof(sPrefix),
                          "PNG encode: interlace pass %d: ", p);
            Png_PrefixReason(sReason, IMG_REASON_BYTES, sPrefix);
            return(FALSE);
        }

        /* Past this pass's rows and their filter bytes. */
        lPassRowBytes = (((int64_t)iPassWidth * (int64_t)imgIn->IMG_iChannels *
                          (int64_t)iBitDepth) + 7) / 8;
        iPos = iPos + (int)((lPassRowBytes + 1) * (int64_t)iPassHeight);
    }

    /* Seven passes written in order, empty ones genuinely absent, in   */
    /* the caller's buffer.                                             */
    *piLengthOut = iPos;
    return(TRUE);
}

/*-----------------------------------------------------------------------------*/
/* Png_TryGatherAdam7Pass:                                                     */
/*                                                                             */
/* Copies the pixels one interlace pass covers out of the full image           */
/* and into a dense buffer of the pass's own dimensions.                       */
/*                                                                             */
/* THE EXACT INVERSE OF THE SCATTER IN Png_TryDeinterlace, reading             */
/* where that one writes, and written as its own function for the              */
/* same reason the scatter is kept out of the unfilter loop: the               */
/* filter stage must see a pass's rows contiguously, because each row          */
/* predicts from the row above it IN THE PASS rather than in the               */
/* finished image. Gathering first is what makes that true.                    */
/*                                                                             */
/* THE PASS's STORAGE IS THE CALLER's: imgPassIo is a record laid over the     */
/* caller's pass buffer, which this fills, so nothing is allocated.            */
/*                                                                             */
/* Arguments:                                                                  */
/*     imgIn        : the full image.                                          */
/*     iPass        : 0 to 6.                                                  */
/*     iPassWidth   : the pass's width, already computed and known to be       */
/*                    positive.                                                */
/*     iPassHeight  : likewise its height.                                     */
/*     imgPassIo    : the caller's record over its pass buffer, set to the     */
/*                    pass's shape, its samples the pass's count or more.      */
/*                                                                             */
/* Returns:                                                                    */
/*     void : the pass's samples are in the record's buffer.                   */
/*-----------------------------------------------------------------------------*/

static void Png_GatherAdam7Pass(const IMG_strctBuffer *imgIn, int iPass,
                                int iPassWidth, int iPassHeight,
                                IMG_strctBuffer *imgPassIo)
{
    IMG_strctBuffer *imgPass;
    int iChannels;
    int iSrcX;
    int iSrcY;
    int iSrcBase;
    int iDstBase;
    int i;
    int j;
    int k;

    /* The caller's record, filled in place. */
    imgPass = imgPassIo;

    /* The pass has the image's own channel count. */
    iChannels = imgIn->IMG_iChannels;

    for (j = 0; j < iPassHeight; j++)
    {   /* One pass row per iteration: its row in the image. */
        iSrcY = (j * PNG_arrAdam7Yspacing[iPass]) + PNG_arrAdam7Yorig[iPass];

        for (i = 0; i < iPassWidth; i++)
        {   /* One pass pixel per iteration: its column in the image. */
            iSrcX = (i * PNG_arrAdam7Xspacing[iPass]) + PNG_arrAdam7Xorig[iPass];

            /* Where its samples are, and where they go. */
            iSrcBase = ((iSrcY * imgIn->IMG_iWidth) + iSrcX) * iChannels;
            iDstBase = ((j * iPassWidth) + i) * iChannels;

            for (k = 0; k < iChannels; k++)
            {   /* Whole pixels move, one sample at a time, out of   */
                /* whichever of the two sample arrays is live.       */
                if (imgIn->IMG_iBitsPerSample == IMG_BITS_16)
                {   /* Sixteen-bit samples. */
                    imgPass->IMG_pSamples16[iDstBase + k] =
                        imgIn->IMG_pSamples16[iSrcBase + k];
                }
                else
                {   /* Eight-bit samples, or palette indices. */
                    imgPass->IMG_pSamples8[iDstBase + k] =
                        imgIn->IMG_pSamples8[iSrcBase + k];
                }
            }
        }
    }
}

/*----------------------------------------------------------------------------*/
/* Png_PackScaleFor:                                                          */
/*                                                                            */
/* The divisor Png_PackScanline uses to turn a widened 8-bit sample           */
/* back into the narrow value the file carries.                               */
/*                                                                            */
/* PALETTE INDICES ARE NEVER SCALED, and that is the whole reason             */
/* this is a function taking the COLOR TYPE rather than a lookup on           */
/* the depth alone. A 4-bit grey level of 15 is stored in an                  */
/* IMG_strctBuffer as 255, because the decoder replicated its bits to         */
/* fill a byte, so writing it back means dividing by 0x11. A 4-bit            */
/* palette index of 15 is stored as 15, because an index is a NUMBER          */
/* NAMING AN ENTRY and not a light level -- dividing it would write           */
/* index 1 and produce an image in the wrong colors. The decoder's            */
/* PNG_arrDepthScale comment states the same rule from the other              */
/* side; this is where the encoder obeys it.                                  */
/*                                                                            */
/* Returning 1 at depth 8 and above keeps the function total rather           */
/* than partial: those depths do not go through the sub-byte path at          */
/* all, so the value is unused, and a caller that has to know which           */
/* depths may safely ask is a caller waiting to get it wrong.                 */
/*                                                                            */
/* Arguments:                                                                 */
/*     iBitDepth  : 1, 2, 4, 8 or 16.                                         */
/*     iColorType : the color type being written.                             */
/*                                                                            */
/* Returns:                                                                   */
/*     int : the divisor; always at least 1.                                  */
/*----------------------------------------------------------------------------*/

static int Png_PackScaleFor(int iBitDepth, int iColorType)
{
    if (iColorType == PNG_COLOR_PALETTE)
    {   /* An index means itself at every depth. */
        return(1);
    }

    if (iBitDepth >= 8)
    {   /* Nothing was widened, so nothing is narrowed. */
        return(1);
    }

    /* A grey level narrower than a byte: undo the bit replication. */
    return((int)PNG_arrDepthScale[iBitDepth]);
}

/*----------------------------------------------------------------------------*/
/* Png_FilterStepFor:                                                         */
/*                                                                            */
/* The byte distance to the neighbouring pixel, which is what all             */
/* five filters predict from.                                                 */
/*                                                                            */
/* Three cases and no judgement: one byte below depth 8, because the          */
/* specification's left neighbour is then the byte immediately                */
/* before; the sample count at depth 8; twice the sample count at             */
/* depth 16.                                                                  */
/*                                                                            */
/* A FUNCTION RATHER THAN A COMPUTED ARGUMENT, deliberately, because          */
/* the rule looks obvious until a pixel stops being one byte. One             */
/* place, one answer.                                                         */
/*                                                                            */
/* Arguments:                                                                 */
/*     iBitDepth : 1, 2, 4, 8 or 16.                                          */
/*     iChannels : samples per pixel.                                         */
/*                                                                            */
/* Returns:                                                                   */
/*     int : the filter step in bytes, always at least 1.                     */
/*----------------------------------------------------------------------------*/

static int Png_FilterStepFor(int iBitDepth, int iChannels)
{
    if (iBitDepth < 8)
    {   /* Samples share a byte, so a pixel is a fraction of one and   */
        /* the step rounds up.                                         */
        return(1);
    }

    if (iBitDepth == 16)
    {   /* Two bytes per sample. */
        return(iChannels * 2);
    }

    /* One byte per sample. */
    return(iChannels);
}

/*--------------------------------------------------------------------------------*/
/* Png_PackScanline:                                                              */
/*                                                                                */
/* Turns one row of an IMG_strctBuffer into the bytes a PNG scanline              */
/* carries at the depth being written.                                            */
/*                                                                                */
/* The inverse of the decoder's unpacking: Png_CombineWideRow at                  */
/* depth 16, a straight copy at 8, Png_ExpandPackedRow below that.                */
/*                                                                                */
/* SUB-BYTE SAMPLES ARE PACKED MOST SIGNIFICANT FIRST, so the                     */
/* leftmost pixel of a row occupies the HIGH bits of the first byte               */
/* and the shift counts down. Getting that backwards produces an                  */
/* image whose pixels are reversed within each group, plausible                   */
/* enough at a glance.                                                            */
/*                                                                                */
/* THE SUB-BYTE ROW IS CLEARED FIRST, which matters only for the last byte        */
/* of a row whose width does not fill it (depths 8 and 16 write every byte        */
/* of the row, so need no clear). Those trailing bits are real:                   */
/* they are written to the file and covered by the filters, and                   */
/* leaving whatever the previous row put there would make the output              */
/* depend on rows above it for no reason.                                         */
/*                                                                                */
/* Arguments:                                                                     */
/*     imgIn          : the image being written.                                  */
/*     iRow           : which row to pack.                                        */
/*     iBitDepth      : the depth being written.                                  */
/*     iSamplesPerRow : width times channels.                                     */
/*     iSampleScale   : the divisor that turns a widened 8-bit sample back        */
/*                      into its narrow form, or 1 when the samples are           */
/*                      already what the file wants; from Png_PackScaleFor,       */
/*                      passed in rather than worked out per row.                 */
/*     mbufRowIo      : receives the packed bytes, exactly one packed row         */
/*                      long; sub-byte packing clears it first.                   */
/*                                                                                */
/* Returns:                                                                       */
/*     void : nothing; the row is written into mbufRowIo.                         */
/*--------------------------------------------------------------------------------*/

static void Png_PackScanline(const IMG_strctBuffer *imgIn, int iRow, int iBitDepth,
                             int iSamplesPerRow, int iSampleScale,
                             IMG_strctBytes mbufRowIo)
{
    uint8_t *pRowIo;
    int iRowLength;

    int iSrcBase;
    int iPerByte;
    int iValue;
    int iShift;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pRowIo = mbufRowIo.IMGBY_pData;
    iRowLength = mbufRowIo.IMGBY_iCount;

    /* Where this row starts in the buffer's sample array. */
    iSrcBase = iRow * iSamplesPerRow;

    if (iBitDepth == 16)
    {   /* Two bytes per sample, high byte first. */
        for (i = 0; i < iSamplesPerRow; i++)
        {   /* The source may be 8-bit, in which case each sample is   */
            /* widened by bit replication on the way out.              */
            if (imgIn->IMG_iBitsPerSample == IMG_BITS_16)
            {   /* Already 16-bit; write it as it stands. */
                iValue = (int)imgIn->IMG_pSamples16[iSrcBase + i];
            }
            else
            {   /* Widen 8 bits to 16 by copying the byte into both    */
                /* halves, which is what multiplying by 257 does and   */
                /* is exactly reversible.                              */
                iValue = ((int)imgIn->IMG_pSamples8[iSrcBase + i]) * 257;
            }

            /* High byte first, as PNG stores every multi-byte value. */
            pRowIo[i * 2]       = (uint8_t)((iValue >> 8) & 0xFF);
            pRowIo[(i * 2) + 1] = (uint8_t)(iValue & 0xFF);
        }

        return;
    }

    if (iBitDepth == 8)
    {   /* One byte per sample: the samples ARE the scanline.              */
        /* Caller row storage can alias input, so the copy is a memmove.   */
        memmove(pRowIo + (0), imgIn->IMG_pSamples8 + (iSrcBase),
                (size_t)(iSamplesPerRow) * sizeof(pRowIo[0]));
        return;
    }

    /*------------------------------------------------------------------------*/
    /* Below eight bits. For a grey level the caller has already              */
    /* proved every sample is an exact multiple of the replication            */
    /* step, so dividing by it recovers the narrow value with nothing         */
    /* lost. For a palette index the scale is 1 and the division is a         */
    /* no-op, which is the whole reason it arrives as an argument --          */
    /* see Png_PackScaleFor.                                                  */
    /*------------------------------------------------------------------------*/

    /* How many samples share each byte at this depth. */
    iPerByte = 8 / iBitDepth;

    /* The clear covers the packed row's own bytes -- the samples           */
    /* rounded up to whole bytes -- not the array's length: a caller        */
    /* may hand in a longer reused row buffer, and clearing all of it       */
    /* on every row would be work for nothing. The filter caller supplies   */
    /* exactly that row's byte count as iRowLength.                         */
    for (i = 0; i < iRowLength; i++)
    {   /* Clear, so the trailing bits of a partial last byte are   */
        /* zero rather than left over from the previous row.        */
        pRowIo[i] = 0;
    }

    for (i = 0; i < iSamplesPerRow; i++)
    {   /* One sample per iteration, placed from the top of its byte   */
        /* downward.                                                   */
        iValue = ((int)imgIn->IMG_pSamples8[iSrcBase + i]) / iSampleScale;
        iShift = 8 - iBitDepth - ((i % iPerByte) * iBitDepth);

        /* ORed into its place in the byte, which the clear left zero. */
        pRowIo[i / iPerByte] = (uint8_t)(pRowIo[i / iPerByte] |
                                        ((iValue << iShift) & 0xFF));
    }
}

/*----------------------------------------------------------------------------*/
/* Png_FilterScanlineInto:                                                    */
/*                                                                            */
/* Applies one filter to one scanline, in the ENCODING direction.             */
/*                                                                            */
/* Transcoded from lodepng.cpp's filterScanline, taking its                   */
/* has-a-previous-row branches only, because this caller always               */
/* supplies one -- zero-filled for the first row, which produces the          */
/* same bytes as the source's no-previous-row branches.                       */
/*                                                                            */
/* IT WORKS ON PACKED BYTES, NOT SAMPLES. The row it is handed is             */
/* already in its on-the-wire form, so a byte is one sample only at           */
/* depth 8: below 8 it holds several, and at 16 a sample is two.              */
/*                                                                            */
/* Every residual is taken modulo 256. The subtraction is ALLOWED to          */
/* wrap and the decoder's addition wraps back, which is why a byte            */
/* of 2 predicted as 250 stores 8 rather than saturating.                     */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrSrc      : the buffer holding this scanline's packed bytes.         */
/*     iSrcOffset  : index of this scanline's first packed byte.              */
/*     arrPrev     : the previous scanline's packed bytes, zero-filled for    */
/*                   row 0.                                                   */
/*     iLineBytes  : bytes in a scanline.                                     */
/*     iByteWidth  : byte distance to the pixel on the left.                  */
/*     iFilter     : which filter to apply, 0 to 4.                           */
/*     arrDestIo   : receives the residuals.                                  */
/*     iDestOffset : where in arrDestIo to write them.                        */
/*                                                                            */
/* Returns:                                                                   */
/*     void : nothing; the residuals are written into arrDestIo.              */
/*----------------------------------------------------------------------------*/

static void Png_FilterScanlineInto(const uint8_t arrSrc[], int iSrcOffset,
                                   const uint8_t arrPrev[], int iLineBytes,
                                   int iByteWidth, int iFilter,
                                   uint8_t arrDestIo[], int iDestOffset)
{
    int i;

    if (iFilter == PNG_FILTER_NONE)
    {   /* No prediction: the packed bytes stand as they are.      */
        /* Caller scratch can overlap, so the copy is a memmove.   */
        memmove(arrDestIo + (iDestOffset), arrSrc + (iSrcOffset),
                (size_t)(iLineBytes) * sizeof(arrDestIo[0]));
    }
    else if (iFilter == PNG_FILTER_SUB)
    {   /* Predict from the pixel to the left; the row's first filter   */
        /* step -- its first pixel's bytes, or its first byte below     */
        /* depth 8 -- has nothing there, so those bytes stand as they   */
        /* are.  memmove, as caller scratch can overlap.                */
        memmove(arrDestIo + (iDestOffset), arrSrc + (iSrcOffset),
                (size_t)(iByteWidth) * sizeof(arrDestIo[0]));

        for (i = iByteWidth; i < iLineBytes; i++)
        {   /* Subtract the byte one filter step back: a whole pixel's   */
            /* bytes at depth 8 and up, one byte below it.               */
            arrDestIo[iDestOffset + i] = (uint8_t)((uint32_t)((arrSrc[iSrcOffset + i] -
                arrSrc[iSrcOffset + i - iByteWidth])) & UINT32_C(255));
        }
    }
    else if (iFilter == PNG_FILTER_UP)
    {   /* Predict from the byte directly above. */
        for (i = 0; i < iLineBytes; i++)
        {   /* Subtract the row above, which is zeroes on row 0. */
            arrDestIo[iDestOffset + i] = (uint8_t)((uint32_t)((arrSrc[iSrcOffset + i] -
                arrPrev[i])) & UINT32_C(255));
        }
    }
    else if (iFilter == PNG_FILTER_AVERAGE)
    {   /* Predict from the mean of left and above, rounded down. */
        for (i = 0; i < iByteWidth; i++)
        {   /* The first filter step: nothing to the left, so the   */
            /* mean is of the byte above and zero.                  */
            arrDestIo[iDestOffset + i] = (uint8_t)((uint32_t)((arrSrc[iSrcOffset + i] -
                (arrPrev[i] >> 1))) & UINT32_C(255));
        }

        for (i = iByteWidth; i < iLineBytes; i++)
        {   /* Both neighbours present. The sum is taken in int       */
            /* before the shift: two bytes can total past 255 and a   */
            /* byte-width add would wrap before the halving.          */
            arrDestIo[iDestOffset + i] = (uint8_t)((uint32_t)((arrSrc[iSrcOffset + i] -
                (((int)arrSrc[iSrcOffset + i - iByteWidth] + (int)arrPrev[i]) >> 1))) & UINT32_C(255));
        }
    }
    else
    {   /* Paeth: predict with whichever neighbour is closest to   */
        /* left + above - above-left.                              */
        for (i = 0; i < iByteWidth; i++)
        {   /* The first filter step: left and above-left are   */
            /* zero, and Paeth(0, b, 0) is b, so this reduces   */
            /* to Up.                                           */
            arrDestIo[iDestOffset + i] = (uint8_t)((uint32_t)((arrSrc[iSrcOffset + i] -
                arrPrev[i])) & UINT32_C(255));
        }

        for (i = iByteWidth; i < iLineBytes; i++)
        {   /* All three neighbours present. */
            arrDestIo[iDestOffset + i] = (uint8_t)((uint32_t)((arrSrc[iSrcOffset + i] -
                Png_PaethPredictor((int)arrSrc[iSrcOffset + i - iByteWidth], (int)arrPrev[i], (int)arrPrev[i - iByteWidth]))) & UINT32_C(255));
        }
    }
}

/*----------------------------------------------------------------------------*/
/* Png_ScanlineCost:                                                          */
/*                                                                            */
/* How expensive a filtered scanline looks, by lodepng's MINSUM               */
/* measure: an approximation to the total absolute deviation of its bytes.    */
/*                                                                            */
/* THE TWO CASES ARE NOT AN OVERSIGHT. For the four differencing              */
/* filters a residual byte is a signed value in disguise, so 250              */
/* means -6 and costs 5 rather than 250; for filter None the byte is          */
/* the sample itself and means what it says. Transcoded exactly,              */
/* including the source's 255-minus rather than 256-minus, which              */
/* undercounts a residual of 128 by one and which lodepng evidently           */
/* considers close enough for a heuristic. Changing it would make             */
/* this file harder to diff against its source for no gain in                 */
/* correctness, since any choice here still produces a valid file.            */
/*                                                                            */
/* Accumulated in int64_t: a wide row of large values overflows an int,       */
/* and an overflowed cost would look like the cheapest option and be          */
/* chosen every time.                                                         */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrData    : the buffer holding the filtered row.                      */
/*     iOffset    : index of the row's first byte.                            */
/*     iLineBytes : bytes in the row.                                         */
/*     iFilter    : which filter produced it, 0 to 4.                         */
/*                                                                            */
/* Returns:                                                                   */
/*     int64_t : the row's cost; smaller is preferred.                        */
/*----------------------------------------------------------------------------*/

static int64_t Png_ScanlineCost(const uint8_t arrData[], int iOffset,
                                int iLineBytes, int iFilter)
{
    int64_t lSum;
    int iByte;
    int i;

    /* The sum starts empty. */
    lSum = 0L;

    if (iFilter == PNG_FILTER_NONE)
    {   /* Unfiltered bytes are magnitudes already. */
        for (i = 0; i < iLineBytes; i++)
        {   /* Straight sum. */
            lSum = lSum + (int64_t)arrData[iOffset + i];
        }

        /* The cost of leaving the row alone. */
        return(lSum);
    }

    for (i = 0; i < iLineBytes; i++)
    {   /* Residuals are signed: 0 to 127 are themselves, 128 to 255   */
        /* are negative and cost their distance from 255.              */
        iByte = (int)arrData[iOffset + i];

        if (iByte < 128)
        {   /* A small positive difference. */
            lSum = lSum + (int64_t)iByte;
        }
        else
        {   /* A negative difference, measured as the source does. */
            lSum = lSum + (int64_t)(255 - iByte);
        }
    }

    /* The cost of this filter on this row. */
    return(lSum);
}

/*-----------------------------------------------------------------------------*/
/* Png_SetReason:                                                              */
/*                                                                             */
/* Writes a refusal's text into the caller's reason buffer, formatted as       */
/* printf would, allocating nothing.  Text past the buffer is cut off, and     */
/* the cut never changes an answer: the TRUE / FALSE a function returns is     */
/* the result, the text only says why.                                         */
/*                                                                             */
/* Arguments:                                                                  */
/*     sReason     : the caller's text buffer, or null for no text.            */
/*     iReasonSize : its size including the NUL; below 1, no text.             */
/*     sFormat     : a printf format from this file.                           */
/*     ...         : the values the format names.                              */
/*                                                                             */
/* Returns:                                                                    */
/*     void : nothing; a buffer of size 1 or more ends holding NUL-terminated  */
/*            text.                                                            */
/*-----------------------------------------------------------------------------*/

static void Png_SetReason(char sReason[], int iReasonSize, const char *sFormat, ...)
{
    va_list args;

    if (sReason == 0 || iReasonSize < 1)
    {   /* No buffer, or no room even for the NUL: no text is written,   */
        /* and the caller's TRUE / FALSE answer stands without it.       */
        return;
    }

    /* The buffer starts empty and its last byte is forced to NUL, so a   */
    /* cut or a failed format still leaves terminated text.               */
    sReason[0] = '\0';
    va_start(args, sFormat);
    vsnprintf(sReason, (size_t)iReasonSize, sFormat, args);
    va_end(args);
    sReason[iReasonSize - 1] = '\0';
}

/*-----------------------------------------------------------------------------*/
/* Png_PrefixReason:                                                           */
/*                                                                             */
/* Puts a stage's words ("PNG encode: ") in front of a reason a callee has     */
/* already written, in the same buffer.  The existing text is moved along      */
/* with memmove and the prefix copied in front, so no formatted print reads    */
/* the buffer it writes and nothing is allocated; what no longer fits is cut   */
/* off the end.                                                                */
/*                                                                             */
/* Arguments:                                                                  */
/*     sReason     : the caller's buffer holding NUL-terminated text, or null  */
/*                   for no text.                                              */
/*     iReasonSize : its size including the NUL; below 1, no text.             */
/*     sPrefix     : the NUL-terminated words to put in front, from this file; */
/*                   it must not lie inside sReason.                           */
/*                                                                             */
/* Returns:                                                                    */
/*     void : nothing; the buffer ends holding the prefix and as much of the   */
/*            old text as fits, NUL-terminated.                                */
/*-----------------------------------------------------------------------------*/

static void Png_PrefixReason(char sReason[], int iReasonSize, const char *sPrefix)
{
    size_t iPrefixLength;
    size_t iKeep;
    size_t iCapacity;

    if (sReason == 0 || iReasonSize < 1)
    {   /* No buffer, or no room even for the NUL: nothing to prefix,   */
        /* and the caller's answer stands without text.                 */
        return;
    }

    /* The room for text, the final NUL kept back; the prefix is cut to   */
    /* it if it alone would not fit.                                      */
    iCapacity = (size_t)iReasonSize - 1;
    iPrefixLength = strlen(sPrefix);
    if (iPrefixLength > iCapacity)
    {   /* The prefix alone fills the room: it is cut to fit. */
        iPrefixLength = iCapacity;
    }

    /* The old text's length: the function that wrote it terminated it   */
    /* within the buffer.  Only as much of it as fits after the prefix   */
    /* is kept.                                                          */
    iKeep = strlen(sReason);
    if (iKeep > iCapacity - iPrefixLength)
    {   /* Too long to keep whole behind the prefix: its end is cut. */
        iKeep = iCapacity - iPrefixLength;
    }

    /* The old text moves along first -- memmove, as its old and new   */
    /* places overlap -- then the prefix is copied in front, and the   */
    /* text is terminated.                                             */
    memmove(sReason + iPrefixLength, sReason, iKeep);
    memcpy(sReason, sPrefix, iPrefixLength);
    sReason[iPrefixLength + iKeep] = '\0';
}
