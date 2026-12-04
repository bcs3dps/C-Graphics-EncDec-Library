/*-----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                            */
/* Copyright (c) 2026 B. C. Services                                           */
/*                                                                             */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for   */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.         */
/*-----------------------------------------------------------------------------*/
/* PngCodec.h -- PNG headers, options, chunk helpers and complete codec API.   */

/* The guard lets a translation unit include this header more than once   */
/* safely: a second inclusion declares nothing twice.                     */
#ifndef PNG_PNGCODEC_H
#define PNG_PNGCODEC_H

/* ImageBuffer.h: the picture record and the memory-buffer records the    */
/* codec's calls take, with the fixed-width types, TRUE / FALSE and       */
/* IMG_REASON_BYTES through its own includes.  ByteReader.h: the reader   */
/* the chunk-level calls advance.                                         */
#include "../Core/ImageBuffer.h"
#include "../Core/ByteReader.h"

/*----------------------------------------------------------------------------*/
/* PNGH_strctHeader:                                                          */
/* Everything IHDR says about an image, plus three things derived from it     */
/* that every later stage needs and that are easy to get wrong when           */
/* recomputed at each use.                                                    */
/*                                                                            */
/* This type exists as public API in its own right, not only as decoder       */
/* scaffolding: a consumer may need an image's dimensions WITHOUT             */
/* decoding it, which is what PNG_TryReadHeader gives: it reads the           */
/* signature and IHDR alone, with no pixel decode, into the caller's own      */
/* header record.                                                             */
/*----------------------------------------------------------------------------*/

typedef struct PNGH_strctHeader
{
    /*------------------------------------------------------------------------*/
    /* Straight from IHDR.                                                    */
    /*------------------------------------------------------------------------*/

    int PNGH_iWidth;                          // pixels across, at least 1
    int PNGH_iHeight;                         // pixel rows, at least 1
    int PNGH_iBitDepth;                       // 1, 2, 4, 8 or 16 -- bits per SAMPLE
    int PNGH_iColorType;                      // 0, 2, 3, 4 or 6; see PNG_COLOR_*
    int PNGH_iInterlace;                      // 0 none, 1 Adam7

    /*------------------------------------------------------------------------*/
    /* Derived, because every later stage needs them and the derivation       */
    /* is a small table that is easy to misremember.                          */
    /*------------------------------------------------------------------------*/

    int PNGH_iSamplesPerPixel;   // 1, 2, 3 or 4 -- see PNG_SamplesForColorType
    int PNGH_bIsPalettised;      // color type 3: samples are palette indices
    int PNGH_bHasAlpha;          // color type 4 or 6 carry an alpha SAMPLE
} PNGH_strctHeader;

/*----------------------------------------------------------------------------*/
/* PNGOPT_strctEncodeOptions:                                                 */
/* What a caller may ask of the encoder. This shape is part of the            */
/* library's public contract: fields are added, never repurposed, and a       */
/* null options argument means the defaults. Adding fields changes this C     */
/* record's size and layout, so callers must be rebuilt with the matching     */
/* header.                                                                    */
/*                                                                            */
/* THE ZERO SENTINEL ON PNGOPT_iColorType LOOKS LIKE A COLLISION AND IS       */
/* NOT ONE, which is worth writing down because the next reader will          */
/* notice it and wonder. Zero means "match the source buffer", and zero       */
/* is also PNG_COLOR_GRAY, so a caller cannot explicitly ask for              */
/* grayscale output. The request that collides is "grayscale from a           */
/* buffer that is not already grayscale" -- and that is a LOSSY               */
/* narrowing, three channels collapsing into one, which this encoder          */
/* refuses on principle exactly as BMP refuses to drop an alpha channel       */
/* and as BMP's palettised encoder refuses to reduce colors. A caller         */
/* who wants it says so by converting the buffer first with                   */
/* IMG_TryConvertChannels, which makes the loss explicit at                   */
/* the call site. So the only meaning the sentinel steals is one the          */
/* encoder would have refused anyway.                                         */
/*----------------------------------------------------------------------------*/

typedef struct PNGOPT_strctEncodeOptions
{
    int PNGOPT_iCompressionLevel;   // nonpositive stores, 1/2 fastest, 3+ normal effort; default 6
    int PNGOPT_bInterlace;          // TRUE writes Adam7
    int PNGOPT_iBitDepth;           // 1, 2, 4, 8 or 16; 0 matches source depth or selects the smallest fitting palette index
    int PNGOPT_iColorType;          // PNG_COLOR_*; 0 matches the source buffer
} PNGOPT_strctEncodeOptions;

/*----------------------------------------------------------------------------*/
/* Color types. The values are the specification's own and the gaps           */
/* are real -- 1 and 5 are not defined -- because the number is a sum         */
/* of bits: 1 means palette used, 2 means truecolor used, 4 means             */
/* alpha used. That is why 3 is "palette + truecolor" and 6 is                */
/* "truecolor + alpha"; 1 (palette alone) and 5 (palette with alpha)          */
/* are not among the five the specification lists.                            */
/*----------------------------------------------------------------------------*/

#define PNG_COLOR_GRAY 0        // one grayscale sample
#define PNG_COLOR_RGB 2         // three samples
#define PNG_COLOR_PALETTE 3     // one sample, an index into PLTE
#define PNG_COLOR_GRAY_ALPHA 4  // two samples
#define PNG_COLOR_RGBA 6        // four samples

/*----------------------------------------------------------------------------*/
/* Interlace methods. Only these two are defined.                             */
/*----------------------------------------------------------------------------*/

#define PNG_INTERLACE_NONE 0   // rows in order, top to bottom
#define PNG_INTERLACE_ADAM7 1  // seven interleaved passes

/*----------------------------------------------------------------------------*/
/* Scanline filter types. EVERY scanline carries one of these in a            */
/* byte of its own, ahead of its data, and the encoder picks it per           */
/* row to make that row compress better.                                      */
/*                                                                            */
/* THE FILTER IS NOT A PROPERTY OF THE IMAGE. Two encoders given the          */
/* same pixels routinely choose different filters, the same encoder           */
/* usually chooses differently for different rows of one image, and a         */
/* decoder must therefore handle all five on any row.                         */
/*                                                                            */
/* Each filter subtracts a PREDICTION from the true sample; decoding          */
/* adds the same prediction back. The predictions use the byte to the         */
/* left (a), the byte above (b) and the byte above-left (c), where            */
/* "to the left" means one whole PIXEL's bytes back -- and one byte back for  */
/* a pixel narrower than a byte, at depths below 8.                           */
/*----------------------------------------------------------------------------*/

#define PNG_FILTER_NONE 0     // prediction 0: the bytes stand as they are
#define PNG_FILTER_SUB 1      // prediction a: the byte one pixel to the left
#define PNG_FILTER_UP 2       // prediction b: the byte in the row above
#define PNG_FILTER_AVERAGE 3  // prediction (a + b) >> 1
#define PNG_FILTER_PAETH 4    // prediction: whichever of a, b, c is nearest a+b-c
#define PNG_FILTER_COUNT 5    // how many filter types there are: the encoder tries each on every row

/*----------------------------------------------------------------------------*/
/* Chunk types, packed into a uint32_t so a comparison is one integer         */
/* test rather than four byte tests or a string allocation per chunk.         */
/* The ASCII is spelled out beside each so the constants stay                 */
/* readable.                                                                  */
/*----------------------------------------------------------------------------*/

#define PNG_TYPE_IHDR 0x49484452u   // "IHDR" image header, always first
#define PNG_TYPE_PLTE 0x504C5445u   // "PLTE" palette
#define PNG_TYPE_IDAT 0x49444154u   // "IDAT" compressed pixel data
#define PNG_TYPE_IEND 0x49454E44u   // "IEND" end marker, always last
#define PNG_TYPE_TRNS 0x74524E53u   // "tRNS" transparency

/* Public operations -- documentation table.  A header record the caller       */
/* passes is filled, and to be used, only on TRUE.  PNG_TryDecode hands over   */
/* a new picture released with IMG_Release; PNG_TryEncode and                  */
/* PNG_TryReadChunkBody hand over malloc arrays the caller frees.  Options,    */
/* pictures and input bytes are only read.  Every answer is checked: the       */
/* reason text may be absent or cut short, and its buffer must not overlap     */
/* any input or output.  The length checks trust the stated lengths, as C      */
/* cannot see an allocation's real size.  The Into forms keep every buffer     */
/* the caller's, freeing none; each may be longer than needed, but a           */
/* picture's shape must be exactly the file's.  The compressed stream and      */
/* the scanline buffer of a decode, and the filtered stream and the            */
/* compressed buffer of an encode, must not overlap; after a refusal their     */
/* contents are undefined.  A null argument is refused.                        */
int PNG_TryReadHeader(IMG_strctBytes mbufData, int iOffset,
                      int iLength, PNGH_strctHeader *hdrOut,
                      char sReason[]); // inspect signature/IHDR without decoding pixels; fill the caller's header record
int PNG_TryReadChunkHeader(BYTER_strctReader *brIo, uint32_t *puLengthOut,
                           uint32_t *puTypeOut, char sReason[]); // read length/type with the format's 2^31-1 data cap and checked cursor movement
int PNG_TryReadChunkBody(BYTER_strctReader *brIo, IMG_strctBytes mbufData, int iOffset, uint32_t uLength,
                         uint32_t uType, uint8_t **ppBodyOut, int *piBodyLengthOut,
                         char sReason[]); // hand back a new malloc'd copy of the chunk data and its length, only after the type-plus-data CRC check
int PNG_TryReadChunkBodyInto(BYTER_strctReader *brIo, IMG_strctBytes mbufData, int iOffset, uint32_t uLength,
                             uint32_t uType, IMG_strctBytes mbufOut,
                             int iOutOffset, char sReason[]); // verify type-plus-data CRC while copying into caller storage or skipping; no allocation
int PNG_TrySkipChunkBody(BYTER_strctReader *brIo, uint32_t uLength,
                         uint32_t uType, char sReason[]);              // skip data/CRC without checksum verification, preserving ancillary-chunk policy
int PNG_IsAncillary(uint32_t uType);                                   // test the first-byte ancillary bit
int PNG_SamplesForColorType(int iColorType);                           // return the file-sample count for a supported color type
char *PNG_TypeToText(uint32_t uType, char sTextOut[], int iTextSize);  // render up to four printable type characters into the caller's buffer; return that same buffer, or null without room
int PNG_TryWalkChunks(IMG_strctBytes mbufData, int iOffset,
                      int iLength, PNGH_strctHeader *hdrOut,
                      int *piIdatCountOut, int64_t *plIdatBytesOut,
                      char sReason[]); // inspect supported chunk/order/CRC rules and report IDAT counts and bytes
int PNG_TryDecode(IMG_strctBytes mbufData, int iOffset,
                  int iLength, IMG_strctBuffer **ppImgOut,
                  char sReason[]);       // decode gathered chunks with an exact inflate cap, filters, unpacking and transparency
int PNG_TryMeasureDecode(IMG_strctBytes mbufData,
                         int iOffset, int iLength, int *piWidth, int *piHeight,
                         int *piChannels, int *piBitsPerSample,
                         int *piIdatBytes, int *piRawBytes, int *piStageSamples,
                         char sReason[]); // verify chunks and report decoded shape plus caller-buffer sizes without joining IDAT
int PNG_TryMeasureDecodeWork(IMG_strctBytes mbufData,
                             int iOffset, int iLength, int *piWidth, int *piHeight,
                             int *piChannels, int *piBitsPerSample,
                             int *piIdatBytes, int *piRawBytes, int *piStageSamples,
                             int *piWorkBytes, int *piPassSamples,
                             char sReason[]); // PNG_TryMeasureDecode's figures plus the row workspace's bytes and the interlace pass buffer's samples
int PNG_TryDecodeIntoWork(IMG_strctBytes mbufData,
                          int iOffset, int iLength, IMG_strctBytes mbufIdat, IMG_strctBytes mbufRaw,
                          IMG_strctBytes mbufStage8, IMG_strctUShorts mbufStage16,
                          IMG_strctBytes mbufWork, IMG_strctBytes mbufPass8,
                          IMG_strctUShorts mbufPass16,
                          IMG_strctBuffer *imgOut, char sReason[]);  // decode entirely into caller buffers, the workspace and pass buffer included; only the palette table and zlib's inflater are made
int PNG_TryDecodeInto(IMG_strctBytes mbufData,
                      int iOffset, int iLength, IMG_strctBytes mbufIdat, IMG_strctBytes mbufRaw,
                      IMG_strctBytes mbufStage8,
                      IMG_strctUShorts mbufStage16,
                      IMG_strctBuffer *imgOut, char sReason[]);  // the old signature, a cover: makes the workspace and pass buffer and calls PNG_TryDecodeIntoWork
PNGOPT_strctEncodeOptions PNG_DefaultEncodeOptions(void);        // return the four default fields as an allocation-free value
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
                          int *piFileLength, char sReason[]); // write complete PNG entirely into caller buffers, the widened copy, indices, Adam7 stream and pass included; only the small palette, PLTE, tRNS and IHDR bodies are made
int PNG_TryEncodeInto(const IMG_strctBuffer *imgIn,
                      const PNGOPT_strctEncodeOptions *optIn,
                      IMG_strctBytes mbufFiltered,
                      IMG_strctBytes mbufRow,
                      IMG_strctBytes mbufPrev,
                      IMG_strctBytes mbufAttempt,
                      IMG_strctBytes mbufZlib,
                      IMG_strctBytes mbufFile, int iOutOffset, int iOutCapacity,
                      int *piFileLength, char sReason[]); // the old signature, a cover: makes the widened copy, indices and Adam7 stream a request needs and calls PNG_TryEncodeIntoWork
int PNG_TryEncode(const IMG_strctBuffer *imgIn, const PNGOPT_strctEncodeOptions *optIn,
                  uint8_t **ppDataOut, int *piLengthOut, char sReason[]); // hand back a new malloc'd complete PNG and its length, at the requested shape, using per-row MINSUM filters
int PNG_TryEncodeSizes(const IMG_strctBuffer *imgIn,
                       const PNGOPT_strctEncodeOptions *optIn,
                       int *piFilteredBytes, int *piRowBytes,
                       int *piZlibBytes, int *piFileBytes,
                       char sReason[]); // compute filtered/row/zlib/file upper bounds without building a palette
int PNG_TryEncodeSizesWork(const IMG_strctBuffer *imgIn,
                           const PNGOPT_strctEncodeOptions *optIn,
                           int *piFilteredBytes, int *piRowBytes,
                           int *piZlibBytes, int *piFileBytes,
                           int *piWideSamples, int *piIndexBytes, int *piPassSamples,
                           char sReason[]); // PNG_TryEncodeSizes' bounds plus the widened copy's samples, the index bytes and the largest Adam7 pass's samples, each 0 when not needed

#endif
