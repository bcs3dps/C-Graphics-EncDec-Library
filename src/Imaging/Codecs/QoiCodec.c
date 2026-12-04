/*----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                           */
/* Copyright (c) 2026 B. C. Services                                          */
/*                                                                            */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for  */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.        */
/*----------------------------------------------------------------------------*/
/* Transcoded from qoi.h (phoboslab/qoi, commit 97bacc86), its qoi_encode and */
/* qoi_decode functions and the format specification in its header comment.   */
/* Structure and variable roles are kept -- the 64-entry running index, the   */
/* previous-pixel state, the run counter, the order the encoder tries each    */
/* chunk type -- so this file can be diffed against its source when it        */
/* misbehaves.  qoi.h is MIT (Copyright (c) 2021 Dominic Szablewski), which   */
/* permits its use under this file's MIT OR GPL-2.0-or-later.                 */
/*----------------------------------------------------------------------------*/
/* QoiCodec.c -- the Quite OK Image format, both directions          (QOI_)   */
/*----------------------------------------------------------------------------*/
/* QOI is a lossless RGB and RGBA format designed to be trivial to implement: */
/* one pass, no entropy coding, no tables to build.                           */
/*                                                                            */
/* THE FORMAT, in full, because it is short enough to state:                  */
/*                                                                            */
/*   14-byte header:  "qoif", width (BE u32), height (BE u32),                */
/*                    channels (1 byte, 3 or 4), colorspace (1 byte, 0 or 1)  */
/*   then chunks:     one of the six operations below, byte-aligned           */
/*   8-byte trailer:  00 00 00 00 00 00 00 01                                 */
/*                                                                            */
/* Both encoder and decoder start from the previous pixel {0, 0, 0, 255} and  */
/* maintain a 64-entry array of recently seen pixels, indexed by              */
/*                                                                            */
/*     (r * 3 + g * 5 + b * 7 + a * 11) % 64                                  */
/*                                                                            */
/* The six chunk types, and the order the encoder tries them, which is also   */
/* the order of preference by size:                                           */
/*                                                                            */
/*   QOI_OP_RUN    11xxxxxx            repeat the previous pixel 1..62 times  */
/*   QOI_OP_INDEX  00xxxxxx            a pixel already in the running index   */
/*   QOI_OP_DIFF   01rrggbb            per-channel delta of -2..1, bias 2     */
/*   QOI_OP_LUMA   10gggggg rrrrbbbb   green delta -32..31, red and blue      */
/*                                     deltas relative to it, -8..7           */
/*   QOI_OP_RGB    11111110 r g b      literal color, alpha unchanged         */
/*   QOI_OP_RGBA   11111111 r g b a    literal color and alpha                */
/*                                                                            */
/* THE 8-BIT TAGS TAKE PRECEDENCE.  0xFE and 0xFF both begin 11, which is     */
/* also QOI_OP_RUN's tag, so a decoder MUST test the two full-byte tags       */
/* before masking down to two bits.  Testing in the other order silently      */
/* decodes every literal pixel as a 63- or 64-length run, which is why the    */
/* run length is specified as 1..62 rather than 1..64 and why the tests below */
/* are ordered as they are.                                                   */
/*                                                                            */
/* ALL CHANNEL ARITHMETIC WRAPS AT 8 BITS, and this is the single easiest     */
/* thing to get wrong when transcoding the reference.  The reference          */
/* stores channels in unsigned char, so "1 - 2" is 255 and "255 + 1" is 0;    */
/* and it computes the encoder's deltas in SIGNED char, so a red channel      */
/* going from 255 to 0 is a delta of +1, not -255. Out-of-range signed        */
/* narrowing in C is implementation-defined, so unsigned low-byte reductions  */
/* preserve that result explicitly below. Getting either wrong produces a     */
/* codec that works on most images and corrupts the ones that wrap.           */
/*                                                                            */
/* THREE DELIBERATE DEVIATIONS FROM THE REFERENCE.  The first two are in the  */
/* DECODER and both move toward strictness:                                   */
/*                                                                            */
/*   1. A TRUNCATED FILE IS REFUSED.  The reference decoder, on running out   */
/*      of chunk bytes early, quietly fills the remaining pixels with the     */
/*      last color it saw and returns success.  This library reports          */
/*      malformed data instead, per the failure contract every entry point    */
/*      here obeys -- a half image that claims to be whole is worse than an   */
/*      error, because nothing downstream can tell.                           */
/*   2. THE END MARKER IS VERIFIED.  The reference ignores the trailing eight */
/*      bytes entirely.  The specification mandates them, they cost eight     */
/*      byte comparisons, and they are the cheapest possible check that a     */
/*      file arrived complete.                                                */
/*                                                                            */
/* Neither of those can reject a whole file the reference encoder produced,   */
/* given a window that ends where the file ends.                              */
/*                                                                            */
/* The third is in the ENCODER and it changes THE BYTES THIS LIBRARY WRITES:  */
/*                                                                            */
/*   3. A RUN'S PIXEL ENTERS THE RUNNING INDEX.  qoi.h's encoder adds a       */
/*      pixel to the index only in its non-run branch, while its own DECODER  */
/*      indexes the pixel of every chunk INCLUDING runs.  The two halves of   */
/*      the reference therefore disagree about what the index holds after a   */
/*      run, and the encoder is the half that loses by it: it cannot emit an  */
/*      INDEX chunk for a color its own decoder would have remembered.        */
/*      This encoder indexes on the run path too, which makes the two halves  */
/*      symmetric and finds INDEX opportunities qoi.h leaves on the table.    */
/*                                                                            */
/* THE OUTPUT STAYS VALID QOI.  Nothing about the format changes: a           */
/* QOI_OP_INDEX naming a run-indexed color is exactly what any conformant     */
/* decoder expects -- qoi.h's included, since indexing runs is what its       */
/* decoder already does.  It saves bytes where a later pixel finds that color */
/* indexed, can cost some where it overwrote a slot, and is not               */
/* byte-identical to qoi.h's own encoder wherever either happens.             */
/*                                                                            */
/* PORTABILITY: pure array and integer work, no platform surface.             */
/*----------------------------------------------------------------------------*/

/* The codec's own declarations and the image record; the window check        */
/* (IMGDEC_TryValidateWindow); the fixed writer the encoder writes through;   */
/* TRUE, FALSE and IMG_REASON_BYTES; then the C library: PRIu32 for the       */
/* reasons' sizes, va_list and vsnprintf for Qoi_SetReason, malloc, realloc   */
/* and free for the allocating encode, memset for the running index.          */
#include "QoiCodec.h"
#include "../Core/ImageDecoderDispatch.h"
#include "../Core/ByteWriter.h"
#include "../ImagingDefs.h"
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*----------------------------------------------------------------------------*/
/* QOI module:                                                                */
/* Decodes and encodes the Quite OK Image format.                             */
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* Chunk tags.  The two-bit tags occupy the top two bits; the two             */
/* eight-bit tags are complete byte values that collide with the              */
/* QOI_OP_RUN two-bit tag and must therefore be tested first.                 */
/*----------------------------------------------------------------------------*/

#define QOI_OP_INDEX 0x00  // 00xxxxxx  index into the running array
#define QOI_OP_DIFF 0x40   // 01rrggbb  small per-channel deltas
#define QOI_OP_LUMA 0x80   // 10gggggg  green-relative deltas
#define QOI_OP_RUN 0xC0    // 11xxxxxx  repeat the previous pixel
#define QOI_OP_RGB 0xFE    // 11111110  literal r, g, b
#define QOI_OP_RGBA 0xFF   // 11111111  literal r, g, b, a
#define QOI_MASK_2 0xC0    // isolates the two-bit tag

/*----------------------------------------------------------------------------*/
/* Structural constants.                                                      */
/*----------------------------------------------------------------------------*/

#define QOI_HEADER_SIZE 14  // magic, width, height, channels, colorspace
#define QOI_PADDING_SIZE 8  // the mandatory end marker
#define QOI_INDEX_SIZE 64   // entries in the running pixel array
#define QOI_RUN_MAX 62      // longest run a single chunk can express

/*----------------------------------------------------------------------------*/
/* The reference's own pixel-count ceiling, kept rather than                  */
/* reinvented.  It is qoi.h's limit, not the format's: qoi.h sets it          */
/* as the most its implementation handles safely, a 2 GB file at five         */
/* bytes a pixel.  A file over it is one the reference refuses too;           */
/* the reverse does not hold, as IMG_TryAllocate has a per-side limit         */
/* of its own.  The figure is about 20000 by 20000, far beyond                */
/* anything real and comfortably short of arithmetic trouble -- the           */
/* codec's sample and worst-case output arithmetic stay in range.             */
/*----------------------------------------------------------------------------*/

#define QOI_PIXELS_MAX 400000000    // the header's width times height must stay below this

/*----------------------------------------------------------------------------*/
/* Hash multipliers, from the specification's index formula.  They            */
/* are the first four odd primes, so swapping two channel values              */
/* usually changes the index, which a sum of equal weights never              */
/* would.  Not always: the index moves by the two values' difference          */
/* times the gap between their weights, mod 64, so red and green that         */
/* differ by 32, for one, swap to the same slot.                              */
/*----------------------------------------------------------------------------*/

#define QOI_HASH_R 3                // red weight
#define QOI_HASH_G 5                // green weight
#define QOI_HASH_B 7                // blue weight
#define QOI_HASH_A 11               // alpha weight

/*----------------------------------------------------------------------------*/
/* The mandatory eight-byte end marker: seven zeroes and a one.               */
/*----------------------------------------------------------------------------*/

static const uint8_t QOI_arrPadding[QOI_PADDING_SIZE] =
    { 0, 0, 0, 0, 0, 0, 0, 1 };       // QOI_PADDING_SIZE bytes, written and tested in this order

/* Private functions -- documentation table. */
static int Qoi_ColorHash(int iRed, int iGreen, int iBlue, int iAlpha); // specification index hash shared by both directions
static uint32_t Qoi_Pack(int iRed, int iGreen, int iBlue, int iAlpha); // fixed RGBA packing shared by comparisons and the running index
static void Qoi_SetReason(char sReason[], int iReasonSize,
                           const char *sFormat, ...); // bounded caller diagnostics with no error-path allocation

/*----------------------------------------------------------------------------*/
/* QOI_DefaultEncodeOptions:                                                  */
/*                                                                            */
/* Returns the settings used when a caller passes null options.               */
/* A named factory returns a plain value record, without allocation.          */
/*                                                                            */
/* sRGB with linear alpha is the default because it is the                    */
/* value the reference tools write. This is a convention, not a check of      */
/* the input samples; callers with linear color data must select QOI_LINEAR.  */
/*                                                                            */
/* Arguments:                                                                 */
/*     None.                                                                  */
/*                                                                            */
/* Returns:                                                                   */
/*     QOIOPT_strctEncodeOptions : A value record with defaults set.          */
/*----------------------------------------------------------------------------*/

QOIOPT_strctEncodeOptions QOI_DefaultEncodeOptions(void)
{
    QOIOPT_strctEncodeOptions optNew;

    /* The record's one field, the format's one setting, at its default. */
    optNew.QOIOPT_iColorspace = QOI_SRGB_LINEAR_ALPHA;

    /* Defaults matching what the reference tools emit. */
    return(optNew);
}

/*----------------------------------------------------------------------------*/
/* QOI_TryDecode:                                                             */
/*                                                                            */
/* Decodes a QOI image into a new 8-bit buffer with the channel count         */
/* the file itself declares -- 3 for RGB, 4 for RGBA.  The allocating         */
/* form, kept for every existing caller: it measures the file                 */
/* (QOI_TryMeasureDecode), allocates the picture, and lets                    */
/* QOI_TryDecodeInto -- the one implementation -- fill it.  A caller that     */
/* decodes again and again should call QOI_TryDecodeInto with a picture of    */
/* its own.                                                                   */
/*                                                                            */
/* Returning the file's own channel count rather than always four is          */
/* deliberate: it preserves the channel layout declared by the file,          */
/* which a caller may care about, and                                         */
/* IMG_TryConvertChannels is right there for a caller that wants a            */
/* specific shape.  The reference offers a channels argument for the          */
/* same purpose; here that concern lives in one shared place instead          */
/* of in every codec.                                                         */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData : Buffer holding the QOI file; a null pointer is refused.     */
/*     iOffset  : Index of the first byte of the image.                       */
/*     iLength  : Byte count of the whole file, trailer included.             */
/*     ppImgOut : Receives the decoded image; null on failure.  A null        */
/*                pointer is refused.                                         */
/*     sReason  : Receives "" on success, or why the file was rejected.       */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when ppImgOut holds the decoded image; FALSE on             */
/*           invalid input or allocation failure. Release with IMG_Release.   */
/*----------------------------------------------------------------------------*/

int QOI_TryDecode(IMG_strctBytes mbufData, int iOffset,
                  int iLength, IMG_strctBuffer **ppImgOut,
                  char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    IMG_strctBuffer *imgNew;
    int iWidth;
    int iHeight;
    int iChannels;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    /* Fail closed: establish cleanup and reason state before input tests. */
    imgNew = 0;
    Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (ppImgOut == 0)
    {   /* No output slot can receive image ownership. */
        Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "QOI: image output is null");
        return(FALSE);
    }

    /* No refusal below hands back a partial image. */
    *ppImgOut = 0;

    /* The picture the file describes, from a read that allocates nothing. */
    if (!QOI_TryMeasureDecode(IMG_Bytes(pData, iDataLength), iOffset, iLength,
                              &iWidth, &iHeight, &iChannels, sReason))
    {   /* The file is refused; the measure's reason stands. */
        return(FALSE);
    }

    if (!IMG_TryAllocate(iWidth, iHeight, iChannels, IMG_BITS_8, &imgNew,
                         sReason))
    {   /* Geometry or allocation refused; its reason is the right one. */
        return(FALSE);
    }

    /* The one implementation, into the picture just made. */
    if (!QOI_TryDecodeInto(IMG_Bytes(pData, iDataLength), iOffset, iLength, imgNew,
                           sReason))
    {   /* A refusal of the chunk data; the picture is released and the   */
        /* reason stands.                                                 */
        IMG_Release(&imgNew);
        return(FALSE);
    }

    /* Handed over only once every pixel is written. */
    *ppImgOut = imgNew;

    /* Header valid, end marker present, every pixel accounted for. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* QOI_TryMeasureDecode:                                                      */
/*                                                                            */
/* Reads and checks a QOI file's header and end marker, and says the          */
/* picture QOI_TryDecodeInto will need: its width, height and channel         */
/* count, always 8-bit.  It allocates nothing and decodes no pixel, so a      */
/* caller can make (or reuse) the picture before decoding into it.  Every     */
/* refusal of the header, the size or the end marker is made here, in the     */
/* words the decoders give.                                                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData    : Buffer holding the QOI file; a null pointer is refused.  */
/*     iOffset     : Index of the first byte of the image.                    */
/*     iLength     : Byte count of the whole file, trailer included.          */
/*     piWidth     : Receives the width; 0 on failure.  A null pointer is     */
/*                   refused, as are the two below.                           */
/*     piHeight    : Receives the height; 0 on failure.                       */
/*     piChannels  : Receives 3 (RGB) or 4 (RGBA); 0 on failure.              */
/*     sReason     : Receives "" on success, or why the file was rejected.    */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the three sizes describe the file's picture; FALSE     */
/*           when the file is refused or an output slot is null.              */
/*----------------------------------------------------------------------------*/

int QOI_TryMeasureDecode(IMG_strctBytes mbufData, int iOffset,
                         int iLength, int *piWidth, int *piHeight,
                         int *piChannels, char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    uint32_t uWidth;
    uint32_t uHeight;
    int iChannels;
    int iColorspace;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    /* Fail closed: the reason is cleared before any test. */
    Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (piWidth == 0 || piHeight == 0 || piChannels == 0)
    {   /* The sizes have nowhere to go. */
        Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "QOI: size output is null");
        return(FALSE);
    }

    /* No size is reported by any refusal below. */
    *piWidth = 0;
    *piHeight = 0;
    *piChannels = 0;

    if (pData == 0)
    {   /* Missing argument, not malformed image data. */
        Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "QOI: input buffer is null");
        return(FALSE);
    }

    if (!IMGDEC_TryValidateWindow(IMG_Bytes(pData, iDataLength), iOffset, iLength,
                                    sReason))
    {   /* The window itself is unusable; pass its reason straight up. */
        return(FALSE);
    }

    if (iLength < (QOI_HEADER_SIZE + QOI_PADDING_SIZE))
    {   /* Too short to hold a header and an end marker, never mind pixels. */
        Qoi_SetReason(sReason, IMG_REASON_BYTES, "QOI: file is %d bytes, shorter than the 22-byte minimum", iLength);
        return(FALSE);
    }

    /* Header.  The magic is checked byte by byte rather than through   */
    /* the sniffer, so this function is complete on its own and can     */
    /* be called directly without IMGDEC_TryDecodeAny.                  */
    if (pData[iOffset] != (uint8_t)'q' || pData[iOffset + 1] != (uint8_t)'o' ||
        pData[iOffset + 2] != (uint8_t)'i' || pData[iOffset + 3] != (uint8_t)'f')
    {   /* Not a QOI file at all. */
        Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "QOI: missing 'qoif' magic");
        return(FALSE);
    }

    /* The size, big-endian, kept unsigned until the ceiling below has   */
    /* made the casts to int safe.  The two bytes after it follow.       */
    uWidth = ((uint32_t)pData[iOffset + 4] << 24) | ((uint32_t)pData[iOffset + 5] << 16) |
             ((uint32_t)pData[iOffset + 6] <<  8) |  (uint32_t)pData[iOffset + 7];

    uHeight = ((uint32_t)pData[iOffset +  8] << 24) | ((uint32_t)pData[iOffset +  9] << 16) |
              ((uint32_t)pData[iOffset + 10] <<  8) |  (uint32_t)pData[iOffset + 11];

    iChannels   = (int)pData[iOffset + 12];
    iColorspace = (int)pData[iOffset + 13];

    if (uWidth == 0u || uHeight == 0u)
    {   /* A zero dimension means there are no pixels to decode. */
        Qoi_SetReason(sReason, IMG_REASON_BYTES, "QOI: header declares %" PRIu32 "x%" PRIu32, uWidth, uHeight);
        return(FALSE);
    }

    if (iChannels < 3 || iChannels > 4)
    {   /* The format defines only 3 and 4. */
        Qoi_SetReason(sReason, IMG_REASON_BYTES, "QOI: channel count %d is not 3 or 4", iChannels);
        return(FALSE);
    }

    if (iColorspace > 1)
    {   /* Only 0 and 1 are defined; anything else means a corrupt header. */
        Qoi_SetReason(sReason, IMG_REASON_BYTES, "QOI: colorspace %d is not 0 or 1", iColorspace);
        return(FALSE);
    }

    /* The reference's pixel ceiling, expressed as the reference        */
    /* expresses it -- as a division rather than a multiplication, so   */
    /* the check itself cannot overflow.                                */
    if (uHeight >= ((uint32_t)QOI_PIXELS_MAX / uWidth))
    {   /* The geometry reaches the reference implementation's ceiling. */
        Qoi_SetReason(sReason, IMG_REASON_BYTES, "QOI: %" PRIu32 "x%" PRIu32 " exceeds the %d pixel limit", uWidth, uHeight, QOI_PIXELS_MAX);
        return(FALSE);
    }

    /* THE END MARKER.  Verified here, before any decoding, so a      */
    /* truncated file is rejected immediately rather than after the   */
    /* work.  The reference skips this check entirely.                */
    for (i = 0; i < QOI_PADDING_SIZE; i++)
    {   /* Seven zero bytes then a single one, per the specification.   */
        /* One end-marker byte is checked per iteration.                */
        if (pData[iOffset + iLength - QOI_PADDING_SIZE + i] != QOI_arrPadding[i])
        {   /* Marker wrong or absent: the file is truncated or damaged. */
            Qoi_SetReason(sReason, IMG_REASON_BYTES, "QOI: end marker is missing or damaged at byte %d", iLength - QOI_PADDING_SIZE + i);
            return(FALSE);
        }
    }

    /* The picture the file describes.  The ceiling above keeps both   */
    /* sides well inside an int, so the casts are exact.               */
    *piWidth = (int)uWidth;
    *piHeight = (int)uHeight;
    *piChannels = iChannels;

    /* Header valid and end marker present: the sizes stand. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* QOI_TryDecodeInto:                                                         */
/*                                                                            */
/* Decodes a QOI file into a picture the caller passes in.  It allocates      */
/* nothing: a caller decoding image after image makes its picture once.       */
/* The picture must be exactly the file's shape -- QOI_TryMeasureDecode's     */
/* width, height and channel count, 8-bit -- and its sample array that        */
/* picture's size or larger (the walk counts the picture, never the           */
/* array); any other picture is refused before a byte is written.             */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData    : Buffer holding the QOI file; a null pointer is refused.  */
/*     iOffset     : Index of the first byte of the image.                    */
/*     iLength     : Byte count of the whole file, trailer included.          */
/*     imgOut      : The caller's picture, written in place; it stays the     */
/*                   caller's, whatever the verdict.  A null pointer is       */
/*                   refused.                                                 */
/*     sReason     : Receives "" on success, or why the file was rejected.    */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when imgOut holds every pixel of the file; FALSE on         */
/*           invalid input or a picture of the wrong shape, its samples       */
/*           then undefined.                                                  */
/*----------------------------------------------------------------------------*/

int QOI_TryDecodeInto(IMG_strctBytes mbufData, int iOffset,
                      int iLength, IMG_strctBuffer *imgOut,
                      char sReason[])
{
    uint8_t      *pData;
    int           iDataLength;
    uint32_t      arrIndex[QOI_INDEX_SIZE];
    int           iWidth;
    int           iHeight;
    int           iChannels;
    int           iChunksEnd;
    int           iPos;
    int           iSampleCount;
    int           iSamplePos;
    int           iRun;
    int           iByte1;
    int           iByte2;
    int           iGreenDelta;
    int           iRed;
    int           iGreen;
    int           iBlue;
    int           iAlpha;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    /* The file first, every header refusal in the measure's words. */
    if (!QOI_TryMeasureDecode(IMG_Bytes(pData, iDataLength), iOffset, iLength,
                              &iWidth, &iHeight, &iChannels, sReason))
    {   /* The file is refused; nothing has been written. */
        return(FALSE);
    }

    if (imgOut == 0)
    {   /* No picture to decode into. */
        Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "QOI: output picture is null");
        return(FALSE);
    }

    if (!IMG_TryValidate(imgOut, sReason))
    {   /* A picture whose own fields cannot be trusted: its geometry,   */
        /* depth, live array or sample extent.                           */
        return(FALSE);
    }

    if (imgOut->IMG_iWidth != iWidth || imgOut->IMG_iHeight != iHeight ||
        imgOut->IMG_iChannels != iChannels || imgOut->IMG_iBitsPerSample != IMG_BITS_8)
    {   /* Not the file's shape: refused rather than decoded into a   */
        /* picture that would describe the pixels wrongly.            */
        Qoi_SetReason(sReason, IMG_REASON_BYTES,
                      "QOI: the output picture is %dx%d, %d channels, %d-bit; the file needs %dx%d, %d channels, 8-bit",
                      imgOut->IMG_iWidth, imgOut->IMG_iHeight, imgOut->IMG_iChannels,
                      imgOut->IMG_iBitsPerSample, iWidth, iHeight, iChannels);
        return(FALSE);
    }

    /* The zeroed running array, and the chunks: they stop short of   */
    /* the end marker, so a chunk cannot read into it.                */
    memset(arrIndex, 0, sizeof(arrIndex));
    iSampleCount = IMG_SampleCount(imgOut);
    iChunksEnd   = iOffset + iLength - QOI_PADDING_SIZE;
    iPos         = iOffset + QOI_HEADER_SIZE;
    iRun         = 0;

    /* Both sides start from opaque black, per the specification. */
    iRed   = 0;
    iGreen = 0;
    iBlue  = 0;
    iAlpha = 255;

    for (iSamplePos = 0; iSamplePos < iSampleCount; iSamplePos += iChannels)
    {   /* One pixel per iteration, emitting into the buffer at the end. */
        if (iRun > 0)
        {   /* Still inside a run: repeat the previous pixel, consuming no bytes. */
            iRun = iRun - 1;
        }
        else
        {   /* Need a new chunk.  Unlike the reference, running out     */
            /* of bytes here is an ERROR rather than a signal to fill   */
            /* the rest of the image with the last color seen.          */
            if (iPos >= iChunksEnd)
            {   /* Chunk data exhausted before the pixel count was met. */
                Qoi_SetReason(sReason, IMG_REASON_BYTES, "QOI: chunk data ran out after %d of %d pixels", iSamplePos / iChannels, iSampleCount / iChannels);
                return(FALSE);
            }

            /* The tag byte, tested below in the order the format needs. */
            iByte1 = (int)pData[iPos];
            iPos   = iPos + 1;

            if (iByte1 == QOI_OP_RGB)
            {   /* Literal color, alpha carried over from the previous pixel. */
                if ((iPos + 3) > iChunksEnd)
                {   /* Chunk claims three more bytes than the file holds. */
                    Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "QOI: truncated QOI_OP_RGB chunk");
                    return(FALSE);
                }

                /* The three channels, and past them. */
                iRed   = (int)pData[iPos];
                iGreen = (int)pData[iPos + 1];
                iBlue  = (int)pData[iPos + 2];
                iPos   = iPos + 3;
            }
            else if (iByte1 == QOI_OP_RGBA)
            {   /* Literal color and alpha. */
                if ((iPos + 4) > iChunksEnd)
                {   /* Chunk claims four more bytes than the file holds. */
                    Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "QOI: truncated QOI_OP_RGBA chunk");
                    return(FALSE);
                }

                /* The four channels, and past them. */
                iRed   = (int)pData[iPos];
                iGreen = (int)pData[iPos + 1];
                iBlue  = (int)pData[iPos + 2];
                iAlpha = (int)pData[iPos + 3];
                iPos   = iPos + 4;
            }
            else if ((iByte1 & QOI_MASK_2) == QOI_OP_INDEX)
            {   /* A pixel already in the running array; the whole   */
                /* color including alpha comes from there.           */
                iRed   = (int)((arrIndex[iByte1] >> 24) & 0xFFu);
                iGreen = (int)((arrIndex[iByte1] >> 16) & 0xFFu);
                iBlue  = (int)((arrIndex[iByte1] >>  8) & 0xFFu);
                iAlpha = (int)(arrIndex[iByte1] & 0xFFu);
            }
            else if ((iByte1 & QOI_MASK_2) == QOI_OP_DIFF)
            {   /* Three two-bit deltas, each biased by 2, alpha      */
                /* unchanged.  The mask after each add is the 8-bit   */
                /* wraparound the specification requires.             */
                iRed   = (int)((uint32_t)(iRed   + (((iByte1 >> 4) & 0x03) - 2)) & UINT32_C(0xFF));
                iGreen = (int)((uint32_t)(iGreen + (((iByte1 >> 2) & 0x03) - 2)) & UINT32_C(0xFF));
                iBlue  = (int)((uint32_t)(iBlue  + ((iByte1        & 0x03) - 2)) & UINT32_C(0xFF));
            }
            else if ((iByte1 & QOI_MASK_2) == QOI_OP_LUMA)
            {   /* Green carries the general direction of change in     */
                /* six bits; red and blue are stored relative to it     */
                /* in four bits each, which is why they add the green   */
                /* delta back in.                                       */
                if (iPos >= iChunksEnd)
                {   /* The second byte of the chunk is missing. */
                    Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "QOI: truncated QOI_OP_LUMA chunk");
                    return(FALSE);
                }

                /* The second byte holds the two four-bit deltas. */
                iByte2 = (int)pData[iPos];
                iPos   = iPos + 1;

                /* Green's six bits, biased by 32. */
                iGreenDelta = (iByte1 & 0x3F) - 32;

                /* Red and blue biased by 8, each relative to green;   */
                /* the masks are the 8-bit wraparound again.           */
                iRed   = (int)((uint32_t)(iRed   + iGreenDelta - 8 + ((iByte2 >> 4) & 0x0F)) & UINT32_C(0xFF));
                iGreen = (int)((uint32_t)(iGreen + iGreenDelta) & UINT32_C(0xFF));
                iBlue  = (int)((uint32_t)(iBlue  + iGreenDelta - 8 + (iByte2 & 0x0F)) & UINT32_C(0xFF));
            }
            else
            {   /* The only tag left is QOI_OP_RUN.  The stored value   */
                /* is biased by -1, and this pixel is the first of      */
                /* the run, so the counter holds the REMAINDER.         */
                iRun = iByte1 & 0x3F;
            }

            /* Every new chunk's pixel enters the running index, keeping     */
            /* the same state as the encoder -- including pixels that came   */
            /* FROM the index, which is harmless and keeps the two           */
            /* sides in step.                                                */
            arrIndex[Qoi_ColorHash(iRed, iGreen, iBlue, iAlpha)] =
                Qoi_Pack(iRed, iGreen, iBlue, iAlpha);
        }

        /* The pixel, whichever way it was arrived at. */
        imgOut->IMG_pSamples8[iSamplePos]     = (uint8_t)iRed;
        imgOut->IMG_pSamples8[iSamplePos + 1] = (uint8_t)iGreen;
        imgOut->IMG_pSamples8[iSamplePos + 2] = (uint8_t)iBlue;

        if (iChannels == 4)
        {   /* Four-channel image: the alpha goes out as well. */
            imgOut->IMG_pSamples8[iSamplePos + 3] = (uint8_t)iAlpha;
        }
    }

    /* Every pixel is written.  Chunk bytes left before the end marker     */
    /* are not looked at, and nor is a run still counting: a last run      */
    /* longer than the pixels it had left is cut at the declared size      */
    /* and the rest of it ignored.  Both are accepted as the reference     */
    /* decoder accepts them, its loop ending at the pixel count too, and   */
    /* neither changes a pixel the file describes.                         */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* QOI_TryEncode:                                                             */
/*                                                                            */
/* Encodes an 8-bit buffer into a complete QOI file, handed back as a new     */
/* allocation of the file's size.  The allocating form, kept for every        */
/* existing caller: it asks QOI_TryEncodeSizes for the worst case, makes a    */
/* buffer that size, lets QOI_TryEncodeInto -- the one implementation --      */
/* write the file there, and shrinks the buffer to it.  A caller encoding     */
/* again and again should call QOI_TryEncodeInto with a buffer of its own.    */
/*                                                                            */
/* REFUSES AN IMAGE AT THE REFERENCE'S PIXEL CEILING -- its height at or      */
/* past QOI_PIXELS_MAX divided by its width, the whole-number division        */
/* catching a few sizes just under the ceiling too -- as qoi.h's encoder      */
/* does and as this file's decoder refuses to read one, so it never writes    */
/* a file that neither decoder would take.                                    */
/*                                                                            */
/* ACCEPTS 1, 2, 3 OR 4 CHANNELS, converting the first two up to RGB          */
/* and RGBA respectively.  REFUSES 16-BIT.  The line between those            */
/* two answers is whether the conversion loses anything: widening             */
/* grayscale to RGB is exact and nobody would want it refused, while          */
/* narrowing 16-bit samples to 8 loses eight bits of precision and            */
/* is a decision the caller must make deliberately rather than have           */
/* made for them silently.                                                    */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn       : Source image, 8-bit, 1 to 4 channels.                    */
/*     optIn       : Encoder settings.  null means the defaults.              */
/*     ppDataOut   : Receives the complete QOI file; null on failure.         */
/*     piLengthOut : Receives its logical byte length; zero on failure.       */
/*     sReason     : Receives "" on success, or why encoding was refused.     */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when ppDataOut holds a complete QOI file; FALSE on          */
/*           invalid input or allocation failure. The caller frees the file.  */
/*----------------------------------------------------------------------------*/

int QOI_TryEncode(const IMG_strctBuffer *imgIn,
                  const QOIOPT_strctEncodeOptions *optIn, uint8_t **ppDataOut,
                  int *piLengthOut, char sReason[])
{
    uint8_t *pBuffer;
    uint8_t *pShrunk;
    int iBound;
    int iWritten;
    int bOverflow;

    /* Fail closed: the reason is cleared before any test. */
    Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (ppDataOut == 0 || piLengthOut == 0)
    {   /* Ownership and its logical extent need output destinations together. */
        Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "QOI: encode output is null");
        return(FALSE);
    }

    /* No incomplete file is transferred to the caller. */
    *ppDataOut = 0;
    *piLengthOut = 0;

    /* The largest the file can be, from a check that allocates nothing. */
    if (!QOI_TryEncodeSizes(imgIn, &iBound, sReason))
    {   /* The picture is refused; the check's reason stands. */
        return(FALSE);
    }

    /* A buffer of the bound's size, which always holds the file; this   */
    /* cover owns it until it is handed over or freed.                   */
    pBuffer = malloc((size_t)iBound);
    if (pBuffer == 0)
    {   /* No memory for the output. */
        Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "QOI: not enough memory for output");
        return(FALSE);
    }

    /* The one implementation, into that buffer. */
    if (!QOI_TryEncodeInto(imgIn, optIn, IMG_Bytes(pBuffer, iBound), 0, iBound, &iWritten,
                           &bOverflow, sReason))
    {   /* A refusal (never an overflow at the bound): released, its   */
        /* reason as it is.                                            */
        free(pBuffer);
        return(FALSE);
    }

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

    /* A complete QOI file: header, chunks, end marker. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* QOI_TryEncodeSizes:                                                        */
/*                                                                            */
/* Checks that a picture can be encoded and says the largest file it can      */
/* make: every pixel a literal -- one tag byte plus the file's channels --    */
/* plus the header and the end marker, the reference's worst case.  A         */
/* buffer that size always holds the file; a smaller one may, and             */
/* QOI_TryEncodeInto says when it does not.  The picture's refusals (a        */
/* malformed picture, 16-bit samples, the pixel ceiling) are made here, in    */
/* the encoder's words.  It allocates nothing.                                */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn         : The picture, 8-bit, 1 to 4 channels.                   */
/*     piOutputBytes : Receives the worst-case file size; 0 on failure.  A    */
/*                     null pointer is refused.                               */
/*     sReason       : Receives "" on success, or why it was refused.         */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the picture can be encoded and the size stands.        */
/*----------------------------------------------------------------------------*/

int QOI_TryEncodeSizes(const IMG_strctBuffer *imgIn, int *piOutputBytes,
                       char sReason[])
{
    int iFileChannels;

    /* Fail closed: the reason is cleared before any test. */
    Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (piOutputBytes == 0)
    {   /* The size has nowhere to go. */
        Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "QOI: size output is null");
        return(FALSE);
    }

    /* No size is reported by any refusal below. */
    *piOutputBytes = 0;

    if (!IMG_TryValidate(imgIn, sReason))
    {   /* Source is malformed; the validator's reason is the right one. */
        return(FALSE);
    }

    if (imgIn->IMG_iBitsPerSample != IMG_BITS_8)
    {   /* QOI has no 16-bit form, and narrowing is lossy, so the caller must choose. */
        Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "QOI: the format stores only 8-bit samples; convert the 16-bit source first");
        return(FALSE);
    }

    /* The reference's pixel ceiling, tested as the decoder tests it --   */
    /* a division, so the test cannot overflow (the width is at least     */
    /* 1, the validator having passed) -- and as qoi.h's qoi_encode       */
    /* refuses it.  Before any size is worked out, so the product below   */
    /* is known to stay inside an int.                                    */
    if ((uint32_t)imgIn->IMG_iHeight >= ((uint32_t)QOI_PIXELS_MAX / (uint32_t)imgIn->IMG_iWidth))
    {   /* The reference and this decoder refuse the same conservative ceiling. */
        Qoi_SetReason(sReason, IMG_REASON_BYTES, "QOI: %dx%d exceeds the %d pixel limit", imgIn->IMG_iWidth, imgIn->IMG_iHeight, QOI_PIXELS_MAX);
        return(FALSE);
    }

    /* The channels the FILE carries: grayscale is widened to RGB, and    */
    /* grayscale with alpha to RGBA, losslessly, as the encoder writes.   */
    if (imgIn->IMG_iChannels == IMG_CHANNELS_GRAY || imgIn->IMG_iChannels == IMG_CHANNELS_RGB)
    {   /* One or three channels: an RGB file. */
        iFileChannels = 3;
    }
    else
    {   /* Two or four: an RGBA file. */
        iFileChannels = 4;
    }

    /* The worst case.  The pixel ceiling keeps even five bytes a pixel   */
    /* plus framing below INT_MAX on both targets.                        */
    *piOutputBytes = (imgIn->IMG_iWidth * imgIn->IMG_iHeight * (iFileChannels + 1)) +
                     QOI_HEADER_SIZE + QOI_PADDING_SIZE;

    /* The picture can be encoded and the size stands. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* QOI_TryEncodeInto:                                                         */
/*                                                                            */
/* Encodes an 8-bit picture into a complete QOI file written into a buffer    */
/* the caller passes in.  It allocates nothing: a 1- or 2-channel picture is  */
/* widened pixel by pixel as it is read, not through a converted copy.  A     */
/* buffer of QOI_TryEncodeSizes' size always holds the file; a smaller one    */
/* may, and when it does not the call is refused with *pbOverflow set,        */
/* never cut short.                                                           */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn        : Source picture, 8-bit, 1 to 4 channels.                 */
/*     optIn        : Encoder settings.  null means the defaults.             */
/*     mbufOut      : The caller's buffer; it stays the caller's.  A null     */
/*                    pointer, or a window outside it, is refused.            */
/*     iOutOffset   : Where in it the file starts.                            */
/*     iOutCapacity : How many bytes from there it may use.                   */
/*     piWritten    : Receives the file's length; 0 until it is complete.     */
/*                    A null pointer is refused, as for pbOverflow.           */
/*     pbOverflow   : Receives TRUE only when the file did not fit -- a       */
/*                    larger buffer would succeed.                            */
/*     sReason      : Receives "" on success, or why it was refused.          */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the buffer holds a complete file of *piWritten bytes   */
/*           from iOutOffset; FALSE leaves its bytes undefined.               */
/*----------------------------------------------------------------------------*/

int QOI_TryEncodeInto(const IMG_strctBuffer *imgIn,
                      const QOIOPT_strctEncodeOptions *optIn, IMG_strctBytes mbufOut, int iOutOffset, int iOutCapacity,
                      int *piWritten, int *pbOverflow, char sReason[])
{
    uint8_t                         *pOut;
    int                              iOutLength;
    const QOIOPT_strctEncodeOptions *optUse;
    QOIOPT_strctEncodeOptions        optDefault;
    BYTEW_strctWriter                bwOut;
    uint32_t                         arrIndex[QOI_INDEX_SIZE];
    uint32_t                         uPixel;
    uint32_t                         uPrevPixel;
    int                              iChannelsIn;
    int                              iChannels;
    int                              iSampleCount;
    int                              iSamplePos;
    int                              iSampleEnd;
    int                              iRun;
    int                              iIndexPos;
    int                              iRed;
    int                              iGreen;
    int                              iBlue;
    int                              iAlpha;
    int                              iPrevRed;
    int                              iPrevGreen;
    int                              iPrevBlue;
    int                              iPrevAlpha;
    int                              iDeltaR;
    int                              iDeltaG;
    int                              iDeltaB;
    int                              iLumaR;
    int                              iLumaB;
    int                              iBound;
    int                              bWriterReady;
    int                              i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pOut = mbufOut.IMGBY_pData;
    iOutLength = mbufOut.IMGBY_iCount;

    /* Fail closed: the reason is cleared and no writer exists yet. */
    Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "");
    bWriterReady = FALSE;

    if (piWritten == 0 || pbOverflow == 0)
    {   /* The verdict's two outputs need destinations. */
        Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "QOI: encode output is null");
        return(FALSE);
    }

    /* Nothing written until the file is complete, and no overflow yet. */
    *piWritten = 0;
    *pbOverflow = FALSE;

    if (pOut == 0 || iOutLength < 0 || iOutOffset < 0 || iOutCapacity < 0 ||
        iOutOffset > iOutLength || iOutCapacity > iOutLength - iOutOffset)
    {   /* The output window is not inside the caller's buffer. */
        Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "QOI: the output window does not lie inside its buffer");
        return(FALSE);
    }

    /* The picture's own refusals, in the encoder's words; the size is   */
    /* not needed here, the writer below refusing past its capacity.     */
    if (!QOI_TryEncodeSizes(imgIn, &iBound, sReason))
    {   /* The picture cannot be encoded. */
        return(FALSE);
    }

    if (optIn == 0)
    {   /* No options supplied, which is legal and means the defaults. */
        optDefault = QOI_DefaultEncodeOptions();
        optUse = &optDefault;
    }
    else
    {   /* Caller supplied settings; use them as given. */
        optUse = optIn;
    }

    if (optUse->QOIOPT_iColorspace != QOI_SRGB_LINEAR_ALPHA &&
        optUse->QOIOPT_iColorspace != QOI_LINEAR)
    {   /* Only two values are defined, and writing a third makes an unreadable header. */
        Qoi_SetReason(sReason, IMG_REASON_BYTES, "QOI: colorspace %d is not 0 or 1", optUse->QOIOPT_iColorspace);
        goto QOI_TryEncodeInto_error_cleanup;
    }

    /* The picture's channels, and the file's: grayscale is widened to   */
    /* RGB and grayscale with alpha to RGBA, losslessly, as each pixel   */
    /* is read below -- no converted copy is made.                       */
    iChannelsIn = imgIn->IMG_iChannels;
    if (iChannelsIn == IMG_CHANNELS_GRAY || iChannelsIn == IMG_CHANNELS_RGB)
    {   /* One or three channels: an RGB file. */
        iChannels = 3;
    }
    else
    {   /* Two or four: an RGBA file. */
        iChannels = 4;
    }

    /* The walk's bounds; iSampleEnd is the last pixel, which a run     */
    /* has to flush at.  The count is the PICTURE's (width x height x   */
    /* channels), never the buffer's allocated extent: a caller's       */
    /* buffer may be larger than its picture, and walking to its end    */
    /* would encode bytes that are not pixels.                          */
    iSampleCount = IMG_SampleCount(imgIn);
    iSampleEnd   = iSampleCount - iChannelsIn;

    /* The output: a writer over the caller's window that never grows;   */
    /* a write past its capacity is refused and flagged as overflow.     */
    if (!BYTEW_OverBuffer(&bwOut, IMG_Bytes(pOut + iOutOffset, iOutCapacity)))
    {   /* The window could not be taken as a writer. */
        Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "QOI: the output window could not be written");
        return(FALSE);
    }

    /* From here a refused write may be an overflow, which the cleanup   */
    /* tells apart.                                                      */
    bWriterReady = TRUE;

    /* Header. */
    if (!BYTEW_WriteU8(&bwOut, (int)'q')
        || !BYTEW_WriteU8(&bwOut, (int)'o')
        || !BYTEW_WriteU8(&bwOut, (int)'i')
        || !BYTEW_WriteU8(&bwOut, (int)'f')
        || !BYTEW_WriteU32BE(&bwOut, (uint32_t)imgIn->IMG_iWidth)
        || !BYTEW_WriteU32BE(&bwOut, (uint32_t)imgIn->IMG_iHeight)
        || !BYTEW_WriteU8(&bwOut, iChannels)
        || !BYTEW_WriteU8(&bwOut, optUse->QOIOPT_iColorspace))
    {   /* A refused write: no partial file is handed back. */
        Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "QOI: output append failed");
        goto QOI_TryEncodeInto_error_cleanup;
    }

    /* The zeroed running array, and no run yet. */
    memset(arrIndex, 0, sizeof(arrIndex));
    iRun = 0;

    /* Both sides start from opaque black, per the specification. */
    iPrevRed   = 0;
    iPrevGreen = 0;
    iPrevBlue  = 0;
    iPrevAlpha = 255;

    for (iSamplePos = 0; iSamplePos < iSampleCount; iSamplePos += iChannelsIn)
    {   /* One source pixel per iteration. */

        /* Its color channels: a grayscale sample stands for all three,   */
        /* which is the lossless widening a converted copy would make.    */
        if (iChannelsIn <= IMG_CHANNELS_GRAY_ALPHA)
        {   /* One or two channels: the gray value is red, green and blue. */
            iRed   = (int)imgIn->IMG_pSamples8[iSamplePos];
            iGreen = iRed;
            iBlue  = iRed;
        }
        else
        {   /* Three or four channels: red, green and blue as stored. */
            iRed   = (int)imgIn->IMG_pSamples8[iSamplePos];
            iGreen = (int)imgIn->IMG_pSamples8[iSamplePos + 1];
            iBlue  = (int)imgIn->IMG_pSamples8[iSamplePos + 2];
        }

        if (iChannelsIn == IMG_CHANNELS_GRAY_ALPHA || iChannelsIn == IMG_CHANNELS_RGBA)
        {   /* The source carries its own alpha, last after the colors. */
            iAlpha = (int)imgIn->IMG_pSamples8[iSamplePos + iChannelsIn - 1];
        }
        else
        {   /* No alpha in the source: fully opaque throughout. */
            iAlpha = iPrevAlpha;
        }

        /* Both pixels packed, so one compare says whether they match. */
        uPixel     = Qoi_Pack(iRed, iGreen, iBlue, iAlpha);
        uPrevPixel = Qoi_Pack(iPrevRed, iPrevGreen, iPrevBlue, iPrevAlpha);

        if (uPixel == uPrevPixel)
        {   /* Identical to the previous pixel: extend the run rather   */
            /* than emitting anything yet.                              */
            iRun = iRun + 1;

            /* DEVIATION 3 FROM qoi.h (see the file header).  The          */
            /* reference encoder does NOT index a run's pixel; its         */
            /* decoder does.  Indexing here keeps the two halves in        */
            /* step, so a later occurrence of this color can be one        */
            /* INDEX byte instead of a DIFF, LUMA or RGB chunk.            */
            /*                                                             */
            /* Every pixel of a run is by definition the same color,       */
            /* so this writes the same value to the same slot for the      */
            /* whole run and adds no encoded bytes. The decoder writes     */
            /* the slot for a new RUN chunk once; repeated pixels leave    */
            /* that state unchanged. Both directions therefore keep the    */
            /* same index state even though the write frequency differs.   */
            arrIndex[Qoi_ColorHash(iRed, iGreen, iBlue, iAlpha)] = uPixel;

            if (iRun == QOI_RUN_MAX || iSamplePos == iSampleEnd)
            {   /* Run is as long as one chunk can express, or the   */
                /* image just ended -- flush it either way.          */
                if (!BYTEW_WriteU8(&bwOut, QOI_OP_RUN | (iRun - 1)))
                {   /* A refused write: no partial file is handed back. */
                    Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "QOI: output append failed");
                    goto QOI_TryEncodeInto_error_cleanup;
                }

                /* The run is encoded; start counting a fresh run. */
                iRun = 0;
            }
        }
        else
        {   /* The pixel changed, so any run in progress must be   */
            /* flushed before this pixel's own chunk is written.   */
            if (iRun > 0)
            {   /* Close the run first; order matters to the decoder. */
                if (!BYTEW_WriteU8(&bwOut, QOI_OP_RUN | (iRun - 1)))
                {   /* A refused write: no partial file is handed back. */
                    Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "QOI: output append failed");
                    goto QOI_TryEncodeInto_error_cleanup;
                }

                /* The run is encoded; start counting a fresh run. */
                iRun = 0;
            }

            /* The one slot this color could be in. */
            iIndexPos = Qoi_ColorHash(iRed, iGreen, iBlue, iAlpha);

            if (arrIndex[iIndexPos] == uPixel)
            {   /* This exact color is already in the running array,   */
                /* so one byte names it.                               */
                if (!BYTEW_WriteU8(&bwOut, QOI_OP_INDEX | iIndexPos))
                {   /* A refused write: no partial file is handed back. */
                    Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "QOI: output append failed");
                    goto QOI_TryEncodeInto_error_cleanup;
                }
            }
            else
            {   /* Not in the index: record it there, then choose the   */
                /* smallest chunk that can express the change.          */
                arrIndex[iIndexPos] = uPixel;

                if (iAlpha == iPrevAlpha)
                {   /* Alpha unchanged, so a delta form is available. */

                    /* The signed-byte reductions are the whole subtlety      */
                    /* of this encoder.  The reference computes these         */
                    /* in signed char, so a channel wrapping from 255         */
                    /* to 0 is a delta of +1, not -255 -- and the             */
                    /* decoder's own wraparound reverses it exactly.          */
                    /* Computed as plain ints, every wrapping pixel           */
                    /* would fall through to a literal chunk: still           */
                    /* correct output, but larger.                            */
                    /* Add 128, reduce through an unsigned low byte, then     */
                    /* subtract 128: the exact signed range without relying   */
                    /* on implementation-defined out-of-range int8_t casts.   */
                    iDeltaR = (int)((uint32_t)(iRed - iPrevRed + 128) & UINT32_C(0xFF)) - 128;
                    iDeltaG = (int)((uint32_t)(iGreen - iPrevGreen + 128) & UINT32_C(0xFF)) - 128;
                    iDeltaB = (int)((uint32_t)(iBlue - iPrevBlue + 128) & UINT32_C(0xFF)) - 128;

                    /* Red and blue relative to green, for the LUMA form. */
                    iLumaR = (int)((uint32_t)(iDeltaR - iDeltaG + 128) & UINT32_C(0xFF)) - 128;
                    iLumaB = (int)((uint32_t)(iDeltaB - iDeltaG + 128) & UINT32_C(0xFF)) - 128;

                    if (iDeltaR > -3 && iDeltaR < 2 &&
                        iDeltaG > -3 && iDeltaG < 2 &&
                        iDeltaB > -3 && iDeltaB < 2)
                    {   /* All three deltas fit in two bits with a bias of 2. */
                        if (!BYTEW_WriteU8(&bwOut, QOI_OP_DIFF |
                                            ((iDeltaR + 2) << 4) |
                                            ((iDeltaG + 2) << 2) |
                                             (iDeltaB + 2)))
                        {   /* A refused write: no partial file is handed back. */
                            Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "QOI: output append failed");
                            goto QOI_TryEncodeInto_error_cleanup;
                        }
                    }
                    else if (iLumaR >  -9 && iLumaR <  8 &&
                             iDeltaG > -33 && iDeltaG < 32 &&
                             iLumaB >  -9 && iLumaB <  8)
                    {   /* Green fits in six bits and the other two      */
                        /* fit in four each once expressed relative to   */
                        /* it.                                           */
                        if (!BYTEW_WriteU8(&bwOut, QOI_OP_LUMA | (iDeltaG + 32))
                            || !BYTEW_WriteU8(&bwOut, ((iLumaR + 8) << 4) | (iLumaB + 8)))
                        {   /* A refused write: no partial file is handed back. */
                            Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "QOI: output append failed");
                            goto QOI_TryEncodeInto_error_cleanup;
                        }
                    }
                    else
                    {   /* Too large a change for any delta form; emit the color literally. */
                        if (!BYTEW_WriteU8(&bwOut, QOI_OP_RGB)
                            || !BYTEW_WriteU8(&bwOut, iRed)
                            || !BYTEW_WriteU8(&bwOut, iGreen)
                            || !BYTEW_WriteU8(&bwOut, iBlue))
                        {   /* A refused write: no partial file is handed back. */
                            Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "QOI: output append failed");
                            goto QOI_TryEncodeInto_error_cleanup;
                        }
                    }
                }
                else
                {   /* Alpha changed, and no delta form carries alpha,   */
                    /* so the whole pixel goes out literally.            */
                    if (!BYTEW_WriteU8(&bwOut, QOI_OP_RGBA)
                        || !BYTEW_WriteU8(&bwOut, iRed)
                        || !BYTEW_WriteU8(&bwOut, iGreen)
                        || !BYTEW_WriteU8(&bwOut, iBlue)
                        || !BYTEW_WriteU8(&bwOut, iAlpha))
                    {   /* A refused write: no partial file is handed back. */
                        Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "QOI: output append failed");
                        goto QOI_TryEncodeInto_error_cleanup;
                    }
                }
            }
        }

        /* This pixel is the next one's previous, on every path above. */
        iPrevRed   = iRed;
        iPrevGreen = iGreen;
        iPrevBlue  = iBlue;
        iPrevAlpha = iAlpha;
    }

    for (i = 0; i < QOI_PADDING_SIZE; i++)
    {   /* One byte of the mandatory end marker per iteration. */
        if (!BYTEW_WriteU8(&bwOut, (int)QOI_arrPadding[i]))
        {   /* A refused write: no partial file is handed back. */
            Qoi_SetReason(sReason, IMG_REASON_BYTES, "%s", "QOI: output append failed");
            goto QOI_TryEncodeInto_error_cleanup;
        }
    }

    /* The file is complete in the caller's buffer: its length is the   */
    /* writer's count.  The fixed writer never grew or allocated, so    */
    /* there is nothing to release.                                     */
    *piWritten = BYTEW_Length(&bwOut);

    /* A complete QOI file: header, chunks, end marker. */
    return(TRUE);

    /* A refused write: when the fixed writer ran out of room, the only   */
    /* fault was the buffer's size, which the caller may retry larger.    */
QOI_TryEncodeInto_error_cleanup:
    if (bWriterReady && bwOut.BYTEW_bOverflow)
    {   /* The file would pass the caller's capacity. */
        *pbOverflow = TRUE;
        Qoi_SetReason(sReason, IMG_REASON_BYTES, "QOI: the file does not fit the %d-byte buffer", iOutCapacity);
    }

    /* Nothing written counts; the buffer's bytes are undefined. */
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* Qoi_ColorHash:                                                             */
/*                                                                            */
/* The specification's index hash: r*3 + g*5 + b*7 + a*11, modulo 64.         */
/*                                                                            */
/* Encoder and decoder MUST agree on this exactly, so it lives in one         */
/* function that both call rather than being written out twice.  Two          */
/* copies can drift apart and break our own round trip, or drift together     */
/* and break interoperability while still agreeing with each other.           */
/*                                                                            */
/* Arguments:                                                                 */
/*     iRed    : Red channel, 0..255.                                         */
/*     iGreen  : Green channel, 0..255.                                       */
/*     iBlue   : Blue channel, 0..255.                                        */
/*     iAlpha  : Alpha channel, 0..255.                                       */
/*                                                                            */
/* Returns:                                                                   */
/*     int     : Index into the 64-entry running array.                       */
/*----------------------------------------------------------------------------*/

static int Qoi_ColorHash(int iRed, int iGreen, int iBlue, int iAlpha)
{
    /* The modulo is a mask because the array size is a power of two,   */
    /* which is exactly how the reference writes it too.                */
    return(((iRed * QOI_HASH_R) + (iGreen * QOI_HASH_G) +
            (iBlue * QOI_HASH_B) + (iAlpha * QOI_HASH_A)) & (QOI_INDEX_SIZE - 1));
}

/*----------------------------------------------------------------------------*/
/* Qoi_Pack:                                                                  */
/*                                                                            */
/* Packs four channels into one uint32_t so two pixels can be compared in     */
/* a single operation, and so the running index can be a flat uint32_t        */
/* array.                                                                     */
/*                                                                            */
/* This mirrors the union in the reference, whose whole purpose is            */
/* the same single-comparison trick.  The packing order is arbitrary          */
/* as long as it is consistent, but note one property that is NOT             */
/* arbitrary: a freshly zeroed index array reads as the color                 */
/* {0, 0, 0, 0}, so a genuinely transparent-black pixel can match an          */
/* empty slot.  That is the reference's behaviour, and it is harmless         */
/* -- a decoder's own zeroed index answers with that very color.              */
/*                                                                            */
/* Arguments:                                                                 */
/*     iRed    : Red channel, 0..255.                                         */
/*     iGreen  : Green channel, 0..255.                                       */
/*     iBlue   : Blue channel, 0..255.                                        */
/*     iAlpha  : Alpha channel, 0..255.                                       */
/*                                                                            */
/* Returns:                                                                   */
/*     uint32_t    : The four channels packed as r, g, b, a from the top.     */
/*----------------------------------------------------------------------------*/

static uint32_t Qoi_Pack(int iRed, int iGreen, int iBlue, int iAlpha)
{
    /* Red in the top byte, alpha in the bottom, matching the   */
    /* unpacking in the QOI_OP_INDEX branch of the decoder.     */
    return(((uint32_t)iRed << 24) | ((uint32_t)iGreen << 16) |
           ((uint32_t)iBlue << 8) | (uint32_t)iAlpha);
}

/*----------------------------------------------------------------------------*/
/* Qoi_SetReason:                                                             */
/*                                                                            */
/* Writes a refusal's text into the caller's reason buffer, formatted as      */
/* printf formats it, without allocating: an error path never asks for        */
/* memory.  Text too long for the buffer is cut short and still               */
/* terminated.  The text only describes; the calling function's TRUE or       */
/* FALSE is the verdict, so a caller with no buffer loses nothing it needs.   */
/*                                                                            */
/* Arguments:                                                                 */
/*     sReason     : The caller's text buffer, or null to suppress the text.  */
/*     iReasonSize : Its capacity, the terminator included; below 1 also      */
/*                   suppresses the text.                                     */
/*     sFormat     : A printf format, always one of this file's own.          */
/*     ...         : The values the format names.                             */
/*                                                                            */
/* Returns:                                                                   */
/*     void : The text, terminated, when there is a buffer of capacity 1 or   */
/*            more; nothing otherwise.                                        */
/*----------------------------------------------------------------------------*/

static void Qoi_SetReason(char sReason[], int iReasonSize,
                           const char *sFormat, ...)
{
    va_list args;

    if (sReason == 0 || iReasonSize < 1)
    {   /* Status remains meaningful without a reason buffer. */
        return;
    }

    /* The buffer is emptied first and its last byte terminated after, so   */
    /* a vsnprintf that fails on an encoding error, or cuts the text        */
    /* short at the capacity, still leaves a terminated string behind.      */
    sReason[0] = '\0';
    va_start(args, sFormat);
    vsnprintf(sReason, (size_t)iReasonSize, sFormat, args);
    va_end(args);
    sReason[iReasonSize - 1] = '\0';
}
