/*------------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                             */
/* Copyright (c) 2026 B. C. Services                                            */
/*                                                                              */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for    */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.          */
/*------------------------------------------------------------------------------*/
/* ImageBuffer.c -- the decoded-image carrier every codec produces  (IMG_)      */
/*------------------------------------------------------------------------------*/
/* This is the single type the whole library is built around: every decoder     */
/* returns one, every encoder consumes one, and the resampler maps one to       */
/* another.  Its shape is part of the library's public contract and is not to   */
/* be changed casually: it appears in every codec's inner loop, so a change     */
/* here is a change everywhere.                                                 */
/*                                                                              */
/* SAMPLE LAYOUT -- interleaved, row-major, top row first, no row padding.      */
/* The stride is IMG_iWidth * IMG_iChannels SAMPLES (not bytes), and the        */
/* sample for pixel (x, y) channel c sits at:                                   */
/*                                                                              */
/*     ((y * IMG_iWidth) + x) * IMG_iChannels + c                               */
/*                                                                              */
/* That is stb_image's own layout, and matching it is deliberate: most of       */
/* this library's codecs are transcodings of stb (QOI's is of phoboslab's       */
/* qoi.h, the GIF encoder's quantiser of gif-h, and PNG names a source per      */
/* path), and a transcoded function that has to re-index as it goes cannot be   */
/* diffed against its source when it misbehaves.                                */
/*                                                                              */
/* TWO SAMPLE ARRAYS, EXACTLY ONE LIVE.  PNG's full specification carries       */
/* 16-bit samples; the other four codecs return 8-bit. Rather than widen every  */
/* image to uint16_t (which would double memory and halve cache density in the  */
/* exact inner loops that matter) or pack 16-bit into byte pairs (which taxes   */
/* every read with a shift-pair and gets unpacked at the point of use           */
/* anyway), the buffer carries one array of each type and IMG_iBitsPerSample    */
/* says which is live.  The other is null.  This was chosen deliberately over   */
/* a single widened array, for the reasons above.                               */
/*                                                                              */
/* The dead array is a null pointer, tested with == 0.                          */
/*                                                                              */
/* WHAT IS DELIBERATELY ABSENT: palette, gamma, ICC profile, EXIF, DPI.  A      */
/* decoder resolves a palette to real samples before returning, so a buffer     */
/* is always true color or true grayscale and a consumer never has to know      */
/* what the file happened to be. Metadata, if it is ever wanted, can be added   */
/* without changing the sample layout. Adding a C field still changes this      */
/* record's size/ABI and requires its users to be rebuilt; changing the sample  */
/* layout affects every sample consumer.                                        */
/*                                                                              */
/* PORTABILITY: nothing in this file is Windows-specific, and nothing in this   */
/* library may be.  No registry or platform string handling.                    */
/*------------------------------------------------------------------------------*/

/* ImageBuffer.h: the image record and the fixed-width types (and SIZE_MAX);   */
/* ImagingDefs.h: TRUE / FALSE and IMG_REASON_BYTES; inttypes.h: PRId64 for    */
/* the 64-bit counts a reason prints; limits.h: INT_MAX; stdarg.h and          */
/* stdio.h: the bounded reason text; stdlib.h: malloc, calloc and free.        */
#include "ImageBuffer.h"
#include "../ImagingDefs.h"
#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

/*----------------------------------------------------------------------------*/
/* Luminance weights, from stb_image.h v2.30 (nothings/stb, commit            */
/* 2c980bb5), its stbi__compute_y.  These are the integer form of the         */
/* ITU-R BT.601 luma coefficients, and they sum to exactly 256 so the         */
/* division is a shift of 8 and the result cannot exceed the input            */
/* range.  The SAME weights and the SAME shift serve both 8-bit and           */
/* 16-bit samples, which looks wrong at a glance and is correct: the          */
/* weights are a weighted MEAN, so the output range matches the input         */
/* range whatever that range is.                                              */
/*                                                                            */
/* Green dominates because human vision is most sensitive to it.  Do          */
/* not "improve" these to the BT.709 coefficients -- matching stb             */
/* exactly is what lets a converted image be compared against stb's           */
/* own output when a codec is suspected of being wrong.                       */
/*----------------------------------------------------------------------------*/
#define IMG_LUMA_WEIGHT_R 77  // 0.299 * 256, rounded
#define IMG_LUMA_WEIGHT_G 150 // 0.587 * 256, rounded
#define IMG_LUMA_WEIGHT_B 29  // 0.114 * 256, rounded
#define IMG_LUMA_SHIFT 8      // log2(77 + 150 + 29) == log2(256)

/* Working text space -- documentation table. */
#define IMG_FINDING_BYTES IMG_REASON_BYTES // one IMG_TryValidate finding, held while it is re-worded as the destination's in IMG_TryConvertChannelsInto; a reason buffer, so its size is the library's one

/* Private operations -- documentation table. */
static void Img_SetReason(char sReason[], int iReasonSize,
                           const char *sFormat, ...);                // write bounded diagnostic text without allocating
static int Img_ComputeLuma(int iRed, int iGreen, int iBlue);         // the same weighted mean for both supported depths
static int Img_GetSample(const IMG_strctBuffer *imgIn, int iIndex);  // unchecked read from the validated live sample array
static void Img_PutSample(IMG_strctBuffer *imgIo, int iIndex,
                           int iValue); // unchecked same-depth sample store

/*-----------------------------------------------------------------------------*/
/* IMG_Init:                                                                   */
/*                                                                             */
/* Sets a record up as an empty image that owns nothing, ready for a caller    */
/* to fill in or for IMG_Release.  It writes the fields only, so a record that */
/* still owns samples must be released first or they are lost.                 */
/*                                                                             */
/* Arguments:                                                                  */
/*     img : the caller's record, which needs no setup first; a null pointer   */
/*           does nothing.                                                     */
/*                                                                             */
/* Returns:                                                                    */
/*     void : the record has no samples, no geometry and owns nothing.         */
/*-----------------------------------------------------------------------------*/
void IMG_Init(IMG_strctBuffer *img)
{
    if (img == 0)
    {   /* No record exists to initialize. */
        return;
    }

    /* Explicit pointer writes do not assume an all-zero null representation. */
    img->IMG_iWidth = 0;
    img->IMG_iHeight = 0;
    img->IMG_iChannels = 0;
    img->IMG_iBitsPerSample = 0;
    img->IMG_pSamples8 = 0;
    img->IMG_pSamples16 = 0;
    img->IMG_iSamples8Length = 0;
    img->IMG_iSamples16Length = 0;
    img->IMG_bOwnsSamples8 = FALSE;
    img->IMG_bOwnsSamples16 = FALSE;
    img->IMG_bOwnsRecord = FALSE;
}

/*----------------------------------------------------------------------------*/
/* IMG_TryAllocate:                                                           */
/*                                                                            */
/* Creates a zero-filled buffer of the requested geometry, validating         */
/* every argument before allocating anything, so a decoder routed             */
/* through here cannot get the invariant wrong.  GifCodec.c is the            */
/* one that builds its own, from samples it already holds, and runs           */
/* IMG_TryValidate on the result.                                             */
/*                                                                            */
/* A geometry that fits an int but not the machine is refused too:            */
/* the allocation's out-of-memory failure answers FALSE with its              */
/* reason, so a corrupt header ends a decode with a reason, never a crash.    */
/*                                                                            */
/* The sample count is computed in int64_t arithmetic and checked before      */
/* it is narrowed to int.  A 30000 x 30000 RGBA image is 3.6 billion          */
/* samples, which cannot be represented in a signed int. An unchecked         */
/* product risks a wrongly sized array that subsequent writes run off         */
/* the end of.  A corrupt header can ask for exactly that, so the check is    */
/* the guard against malformed data corrupting memory, not a tidiness         */
/* measure.                                                                   */
/*                                                                            */
/* The successful image owns its record and live sample allocation.           */
/* Output slots must be empty; release the returned image with IMG_Release.   */
/*                                                                            */
/* Arguments:                                                                 */
/*     iWidth          : Requested width in pixels.  Must be at least         */
/*                       1 and at most IMG_MAX_DIMENSION.                     */
/*     iHeight         : Requested height in pixels.  Same bounds.            */
/*     iChannels       : One of the IMG_CHANNELS_* constants.                 */
/*     iBitsPerSample  : IMG_BITS_8 or IMG_BITS_16.                           */
/*     ppImgOut        : Receives the new buffer on success, or null          */
/*                       on any failure.  A null pointer is refused.          */
/*     sReason         : Receives "" on success, or a short human-            */
/*                       readable cause on failure.  For a log line           */
/*                       or a diagnostic report, never for the                */
/*                       caller to parse.                                     */
/*                                                                            */
/* Returns:                                                                   */
/*     int             : TRUE when ppImgOut holds a usable buffer;            */
/*                       FALSE when the geometry was rejected or the          */
/*                       record or its samples could not be allocated,        */
/*                       in which case nothing is kept.                       */
/*----------------------------------------------------------------------------*/
int IMG_TryAllocate(int iWidth, int iHeight, int iChannels, int iBitsPerSample,
                    IMG_strctBuffer **ppImgOut, char sReason[])
{
    IMG_strctBuffer *imgNew;
    int64_t lSampleCount;

    /* Fail closed: the out parameters are set before geometry tests run,   */
    /* so no path can leave a caller reading an uninitialised value.        */
    Img_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (ppImgOut == 0)
    {   /* No output slot can take ownership. */
        Img_SetReason(sReason, IMG_REASON_BYTES, "%s", "image output is null");
        return(FALSE);
    }

    /* Cleared first, so no refusal below leaves the caller a half-built image. */
    *ppImgOut = 0;

    if (iWidth < 1 || iWidth > IMG_MAX_DIMENSION)
    {   /* Width is zero, negative, or absurd -- almost always a corrupt header field. */
        Img_SetReason(sReason, IMG_REASON_BYTES, "image width %d is out of range 1..%d",
                       iWidth, IMG_MAX_DIMENSION);
        return(FALSE);
    }

    if (iHeight < 1 || iHeight > IMG_MAX_DIMENSION)
    {   /* Same test on the other axis, reported separately so the message names the culprit. */
        Img_SetReason(sReason, IMG_REASON_BYTES, "image height %d is out of range 1..%d",
                       iHeight, IMG_MAX_DIMENSION);
        return(FALSE);
    }

    if (iChannels < IMG_CHANNELS_GRAY || iChannels > IMG_CHANNELS_RGBA)
    {   /* Channel counts outside 1..4 have no meaning in this library's buffer layout. */
        Img_SetReason(sReason, IMG_REASON_BYTES, "channel count %d is not 1, 2, 3 or 4",
                       iChannels);
        return(FALSE);
    }

    if (iBitsPerSample != IMG_BITS_8 && iBitsPerSample != IMG_BITS_16)
    {   /* Sub-byte depths are expanded by the decoder and must never arrive here. */
        Img_SetReason(sReason, IMG_REASON_BYTES, "bits per sample %d is not 8 or 16",
                       iBitsPerSample);
        return(FALSE);
    }

    /* int64_t arithmetic deliberately: see the overflow note in the header. */
    lSampleCount = (int64_t)iWidth * (int64_t)iHeight * (int64_t)iChannels;

    if (lSampleCount > (int64_t)INT_MAX)
    {   /* The geometry is individually legal but the product does not fit an array index. */
        Img_SetReason(sReason, IMG_REASON_BYTES,
                       "image needs %" PRId64 " samples, which exceeds the maximum array length",
                       lSampleCount);
        return(FALSE);
    }

    /* Geometry accepted.  Build the carrier, then allocate exactly             */
    /* one of the two sample arrays and leave the other null.                   */
    /* imgNew is locally owned until the fully allocated result is published.   */
    imgNew = malloc(sizeof(*imgNew));
    if (imgNew == 0)
    {   /* Even the small carrier allocation must report OOM, not abort. */
        Img_SetReason(sReason, IMG_REASON_BYTES,
                       "image needs %" PRId64 " samples, more memory than is available",
                       lSampleCount);
        return(FALSE);
    }

    /* Make partial cleanup safe before taking any sample allocation. */
    IMG_Init(imgNew);
    imgNew->IMG_bOwnsRecord = TRUE;
    imgNew->IMG_iWidth = iWidth;
    imgNew->IMG_iHeight = iHeight;
    imgNew->IMG_iChannels = iChannels;
    imgNew->IMG_iBitsPerSample = iBitsPerSample;

    /* The allocation itself can fail on a geometry that fits an     */
    /* array index but not the machine -- a corrupt header asking    */
    /* for gigabytes -- and that is an answer of FALSE like any      */
    /* other refusal, never a crash in a decoder whose contract is   */
    /* to answer FALSE on bad data.                                  */
    if (iBitsPerSample == IMG_BITS_8)
    {   /* Eight-bit image: the byte array is live and the uint16_t array   */
        /* stays null.                                                      */
        /* calloc preserves the required zero-filled samples.               */
        imgNew->IMG_pSamples8 = calloc((size_t)lSampleCount, sizeof(uint8_t));
        if (imgNew->IMG_pSamples8 != 0)
        {   /* Record ownership only after an allocation was obtained. */
            imgNew->IMG_iSamples8Length = (int)lSampleCount;
            imgNew->IMG_bOwnsSamples8 = TRUE;
        }
    }
    else
    {   /* Sixteen-bit image: the uint16_t array is live and the byte array     */
        /* stays null.                                                          */
        /* Sixteen-bit length counts elements, not bytes. Check the byte-size   */
        /* conversion separately before handing the product to the allocator.   */
        if ((uint64_t)lSampleCount <= (uint64_t)(SIZE_MAX / sizeof(uint16_t)))
        {   /* The count and element width fit the native allocation size. */
            imgNew->IMG_pSamples16 = calloc((size_t)lSampleCount, sizeof(uint16_t));
            if (imgNew->IMG_pSamples16 != 0)
            {   /* The inactive eight-bit pointer remains null from Init. */
                imgNew->IMG_iSamples16Length = (int)lSampleCount;
                imgNew->IMG_bOwnsSamples16 = TRUE;
            }
        }
    }

    if (imgNew->IMG_pSamples8 == 0 && imgNew->IMG_pSamples16 == 0)
    {   /* Not enough memory for it: refused, nothing kept.                    */
        /* Release also frees the carrier because its ownership flag is set.   */
        IMG_Release(&imgNew);
        Img_SetReason(sReason, IMG_REASON_BYTES,
                       "image needs %" PRId64 " samples, more memory than is available",
                       lSampleCount);
        return(FALSE);
    }

    /* Handed over only now that nothing above can still refuse it. */
    *ppImgOut = imgNew;

    /* Success: *ppImgOut holds a zero-filled buffer of the exact      */
    /* geometry asked for, with the array invariant already correct.   */
    return(TRUE);
}

/*------------------------------------------------------------------------------*/
/* IMG_TryValidate:                                                             */
/*                                                                              */
/* Checks that a buffer handed in from OUTSIDE this library is                  */
/* internally consistent, before an encoder starts indexing into it.            */
/* IMG_TryAllocate cannot be the only guard, because a caller may               */
/* legitimately build a buffer by hand or mutate one it was given,              */
/* and an encoder reading a buffer whose array is shorter than its              */
/* own width and height need will walk off the end.  A longer array is          */
/* accepted, since every walk counts the geometry (IMG_SampleCount).            */
/*                                                                              */
/* It is cheap -- a handful of integer compares, no traversal of the            */
/* samples -- and BmpCodec.c, GifCodec.c and JpegCodec.c among                  */
/* others run it before they index a buffer they were handed.                   */
/*                                                                              */
/* Arguments:                                                                   */
/*     imgIn    : The buffer to check.  A null pointer is a caller              */
/*                bug, refused with a reason rather than dereferenced,          */
/*                because an encoder's job is to answer with a reason.          */
/*     sReason  : Receives "" when the buffer is sound, or a short              */
/*                description of the first inconsistency found.                 */
/*                                                                              */
/* Returns:                                                                     */
/*     int     : TRUE when every field agrees with every other and the live     */
/*               array's recorded length holds at least the samples the         */
/*               geometry needs; FALSE otherwise.  The recorded lengths are     */
/*               trusted, as C carries no array length of its own, and the      */
/*               ownership flags are not inspected.                             */
/*------------------------------------------------------------------------------*/
int IMG_TryValidate(const IMG_strctBuffer *imgIn, char sReason[])
{
    int64_t lExpectedSamples;

    /* Clear until a test below finds the first inconsistency. */
    Img_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (imgIn == 0)
    {   /* No buffer at all -- refused with a reason, so an encoder can answer normally. */
        Img_SetReason(sReason, IMG_REASON_BYTES, "%s", "image buffer is null");
        return(FALSE);
    }

    if (imgIn->IMG_iWidth < 1 || imgIn->IMG_iWidth > IMG_MAX_DIMENSION)
    {   /* Width field is unusable, so nothing derived from it can be trusted either. */
        Img_SetReason(sReason, IMG_REASON_BYTES, "image width %d is out of range 1..%d",
                       imgIn->IMG_iWidth, IMG_MAX_DIMENSION);
        return(FALSE);
    }

    if (imgIn->IMG_iHeight < 1 || imgIn->IMG_iHeight > IMG_MAX_DIMENSION)
    {   /* Height field is unusable for the same reason. */
        Img_SetReason(sReason, IMG_REASON_BYTES, "image height %d is out of range 1..%d",
                       imgIn->IMG_iHeight, IMG_MAX_DIMENSION);
        return(FALSE);
    }

    if (imgIn->IMG_iChannels < IMG_CHANNELS_GRAY || imgIn->IMG_iChannels > IMG_CHANNELS_RGBA)
    {   /* Channel count outside 1..4 makes the index arithmetic meaningless. */
        Img_SetReason(sReason, IMG_REASON_BYTES, "channel count %d is not 1, 2, 3 or 4",
                       imgIn->IMG_iChannels);
        return(FALSE);
    }

    /* How many samples the geometry says the live array must hold.  The       */
    /* record's own lengths stand in for an array's, which C does not carry;   */
    /* since they are signed ints, the at-least test below also refuses a      */
    /* geometry too large for an int index, which no int length can hold.      */
    lExpectedSamples = (int64_t)imgIn->IMG_iWidth * (int64_t)imgIn->IMG_iHeight
                       * (int64_t)imgIn->IMG_iChannels;

    if (imgIn->IMG_iBitsPerSample == IMG_BITS_8)
    {   /* Eight-bit: the byte array must be present, the uint16_t array absent, and long enough. */
        if (imgIn->IMG_pSamples8 == 0)
        {   /* Depth says 8-bit but the 8-bit array was never allocated.  This   */
            /* text and its three siblings name the arrays IMG_arrSamples8 and   */
            /* IMG_arrSamples16: refusal words kept unchanged for any caller     */
            /* that matches them.                                                */
            Img_SetReason(sReason, IMG_REASON_BYTES, "%s", "buffer is 8-bit but IMG_arrSamples8 is null");
            return(FALSE);
        }

        if (imgIn->IMG_pSamples16 != 0)
        {   /* Both arrays live: the invariant is broken and it is ambiguous which one is real. */
            Img_SetReason(sReason, IMG_REASON_BYTES, "%s", "buffer is 8-bit but IMG_arrSamples16 is also populated");
            return(FALSE);
        }

        if ((int64_t)imgIn->IMG_iSamples8Length < lExpectedSamples)
        {   /* Shorter than the geometry needs: a walk would run off the end.   */
            /* A LONGER array is accepted -- a caller may reuse one large       */
            /* buffer for pictures of several sizes -- and every walk counts    */
            /* the geometry's samples, never the array's length                 */
            /* (IMG_SampleCount).                                               */
            Img_SetReason(sReason, IMG_REASON_BYTES,
                           "8-bit sample array holds %d samples but the geometry needs %" PRId64,
                           imgIn->IMG_iSamples8Length, lExpectedSamples);
            return(FALSE);
        }
    }
    else if (imgIn->IMG_iBitsPerSample == IMG_BITS_16)
    {   /* Sixteen-bit: the mirror image of the checks above. */
        if (imgIn->IMG_pSamples16 == 0)
        {   /* Depth says 16-bit but the 16-bit array was never allocated. */
            Img_SetReason(sReason, IMG_REASON_BYTES, "%s", "buffer is 16-bit but IMG_arrSamples16 is null");
            return(FALSE);
        }

        if (imgIn->IMG_pSamples8 != 0)
        {   /* Both arrays live again, from the other direction. */
            Img_SetReason(sReason, IMG_REASON_BYTES, "%s", "buffer is 16-bit but IMG_arrSamples8 is also populated");
            return(FALSE);
        }

        if ((int64_t)imgIn->IMG_iSamples16Length < lExpectedSamples)
        {   /* Shorter than the geometry needs on the 16-bit path; a longer   */
            /* array is accepted, as on the 8-bit path above.                 */
            Img_SetReason(sReason, IMG_REASON_BYTES,
                           "16-bit sample array holds %d samples but the geometry needs %" PRId64,
                           imgIn->IMG_iSamples16Length, lExpectedSamples);
            return(FALSE);
        }
    }
    else
    {   /* Depth is neither 8 nor 16, so neither array can be interpreted at all. */
        Img_SetReason(sReason, IMG_REASON_BYTES, "bits per sample %d is not 8 or 16",
                       imgIn->IMG_iBitsPerSample);
        return(FALSE);
    }

    /* Geometry, depth, pointers and declared live length agree. Indexing is   */
    /* safe when the caller's actual storage matches that declared extent.     */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* IMG_SampleCount:                                                           */
/*                                                                            */
/* Returns the total number of samples in a buffer -- width times             */
/* height times channels.  It is NOT necessarily the length of the            */
/* live sample array: a caller may supply a longer, reused array, so          */
/* every walk over a picture's samples counts this, never the                 */
/* array's length (PNG's sub-byte check, QOI's decode and encode              */
/* walks and BMP's alpha fill call it for that).  It names the channel        */
/* factor, the single easiest mistake to make in this layout, and it          */
/* assumes the buffer has already passed IMG_TryValidate rather than          */
/* checking again.                                                            */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn  : A buffer that has already been validated.  A null record      */
/*              gives zero.                                                   */
/*                                                                            */
/* Returns:                                                                   */
/*     int    : Total sample count.  Guaranteed to fit an int because         */
/*              IMG_TryAllocate and IMG_TryValidate both reject any           */
/*              geometry whose product does not.                              */
/*----------------------------------------------------------------------------*/
int IMG_SampleCount(const IMG_strctBuffer *imgIn)
{
    if (imgIn == 0)
    {   /* A null record has no samples: zero, a count no valid picture has. */
        return(0);
    }

    /* Safe to multiply in int: the allocation and validation paths   */
    /* have both already refused anything that would overflow.        */
    return(imgIn->IMG_iWidth * imgIn->IMG_iHeight * imgIn->IMG_iChannels);
}

/*----------------------------------------------------------------------------*/
/* IMG_RowStride:                                                             */
/*                                                                            */
/* Returns the number of SAMPLES from the start of one pixel row to           */
/* the start of the next.  Samples, not bytes: on a 16-bit buffer the         */
/* byte stride is twice this.                                                 */
/*                                                                            */
/* Public surface, kept for callers outside the library.  There is no row     */
/* padding in this layout, so it is simply width times channels, which the    */
/* codecs inside the library work out for themselves.                         */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn  : A buffer that has already been validated.  A null record      */
/*              gives zero.                                                   */
/*                                                                            */
/* Returns:                                                                   */
/*     int    : Samples per row.                                              */
/*----------------------------------------------------------------------------*/
int IMG_RowStride(const IMG_strctBuffer *imgIn)
{
    if (imgIn == 0)
    {   /* No real validated image has a zero row stride. */
        return(0);
    }

    /* No inter-row padding exists in this layout, so the stride is   */
    /* exactly the width in samples.                                  */
    return(imgIn->IMG_iWidth * imgIn->IMG_iChannels);
}

/*----------------------------------------------------------------------------*/
/* IMG_SampleIndex:                                                           */
/*                                                                            */
/* Maps a pixel coordinate and channel to an index into the live              */
/* sample array, by the formula in the file header.                           */
/*                                                                            */
/* Public surface, for a caller's own indexing and tests; the codecs index    */
/* the arrays with their own arithmetic, so a change of layout has to reach   */
/* them too.                                                                  */
/*                                                                            */
/* Bounds are NOT checked: a caller that is not certain of them must          */
/* check before calling, not after.                                           */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn     : A validated buffer.  A null record gives -1.               */
/*     iX        : Pixel column, 0 to IMG_iWidth - 1.                         */
/*     iY        : Pixel row, 0 to IMG_iHeight - 1.                           */
/*     iChannel  : Channel within the pixel, 0 to IMG_iChannels - 1.          */
/*                                                                            */
/* Returns:                                                                   */
/*     int       : Index into IMG_pSamples8 or IMG_pSamples16,                */
/*                 whichever the buffer's depth makes live; -1 for null.      */
/*----------------------------------------------------------------------------*/
int IMG_SampleIndex(const IMG_strctBuffer *imgIn, int iX, int iY, int iChannel)
{
    if (imgIn == 0)
    {   /* No sample index can be derived from absent geometry. */
        return(-1);
    }

    /* Row-major, interleaved, no padding -- the one formula this   */
    /* whole library indexes by.                                    */
    return((((iY * imgIn->IMG_iWidth) + iX) * imgIn->IMG_iChannels) + iChannel);
}

/*----------------------------------------------------------------------------*/
/* IMG_TryConvertChannels:                                                    */
/*                                                                            */
/* Produces a NEW buffer holding the same image with a different              */
/* channel count -- grayscale to RGB, RGBA to RGB, and every other            */
/* combination of 1, 2, 3 and 4.  The sample depth is unchanged.              */
/*                                                                            */
/* Transcoded from stb_image.h v2.30 (nothings/stb, commit 2c980bb5),         */
/* its stbi__convert_format and stbi__convert_format16 combination            */
/* tables.  The twelve cases below are stb's twelve, tested by source         */
/* channel count where stb lists 3 to 4 before 3 to 1 and 4 to 3              */
/* last.  stb is dual-licensed MIT or public domain, either of which          */
/* permits its use under this file's MIT OR GPL-2.0-or-later.                 */
/*                                                                            */
/* WHY EVERY CODEC NEEDS THIS.  A decoder produces whatever the file          */
/* contained -- PNG alone can hand back any of the four -- while a            */
/* consumer usually wants one specific shape.  Without a shared               */
/* conversion, each codec would grow its own, and they would disagree         */
/* about the luma weights.                                                    */
/*                                                                            */
/* ALPHA IS SYNTHESISED AS FULLY OPAQUE when adding a channel that            */
/* the source did not have, which is the only defensible answer: an           */
/* image without an alpha channel is an image where every pixel is            */
/* opaque.                                                                    */
/*                                                                            */
/* ALPHA IS DISCARDED, NOT BLENDED AGAINST ANYTHING, when dropping it;        */
/* and color becomes luminance when dropping to grayscale.  Neither           */
/* is reversible, which is why this returns a new buffer rather than          */
/* converting in place -- a caller that still needs the original has          */
/* it.                                                                        */
/*                                                                            */
/* Converting to the SAME channel count is legal and returns a copy.          */
/* A copy rather than the same reference, so a caller can always              */
/* treat the result as its own to modify without having to know               */
/* whether a conversion actually happened.                                    */
/*                                                                            */
/* The successful image owns its record and live sample allocation.           */
/* Output slots must be empty; release the returned image with IMG_Release.   */
/*                                                                            */
/* THE ALLOCATING FORM, kept for every existing caller:                       */
/* IMG_TryConvertChannelsSizes makes every refusal, IMG_TryAllocate makes     */
/* the destination, and IMG_TryConvertChannelsInto, the one implementation,   */
/* converts into it.                                                          */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn         : Source buffer.  Must be valid per                      */
/*                     IMG_TryValidate; not modified.                         */
/*     iNewChannels  : Desired channel count, one of the                      */
/*                     IMG_CHANNELS_* values.                                 */
/*     ppImgOut      : Receives the converted buffer; null on                 */
/*                     failure.  A null pointer is refused.                   */
/*     sReason       : Receives "" on success, or the cause.                  */
/*                                                                            */
/* Returns:                                                                   */
/*     int           : TRUE when ppImgOut holds the converted image;          */
/*                     FALSE when the source is malformed, the target         */
/*                     count invalid, or the new buffer could not be          */
/*                     allocated (too many samples, or no memory).            */
/*----------------------------------------------------------------------------*/
int IMG_TryConvertChannels(const IMG_strctBuffer *imgIn, int iNewChannels,
                           IMG_strctBuffer **ppImgOut, char sReason[])
{
    IMG_strctBuffer *imgNew;
    int iSamples;

    /* Fail closed, as IMG_TryAllocate does. */
    Img_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (ppImgOut == 0)
    {   /* There is nowhere to transfer the new image's ownership. */
        Img_SetReason(sReason, IMG_REASON_BYTES, "%s", "image output is null");
        return(FALSE);
    }

    /* The source stays the caller's; only a complete new image is handed back. */
    *ppImgOut = 0;

    /* Every refusal the conversion makes, in the order and words it     */
    /* always made them, before anything is allocated.  The count it     */
    /* reports is the allocator's own product, so it is not used here.   */
    if (!IMG_TryConvertChannelsSizes(imgIn, iNewChannels, &iSamples, sReason))
    {   /* Refused; the reason stands. */
        return(FALSE);
    }

    /* The destination, zero-filled and owned here until it is handed     */
    /* over.  The geometry is the source's, which Sizes has just proved   */
    /* fits, so only running out of memory can refuse it now.             */
    if (!IMG_TryAllocate(imgIn->IMG_iWidth, imgIn->IMG_iHeight, iNewChannels,
                          imgIn->IMG_iBitsPerSample, &imgNew, sReason))
    {   /* The allocator says why. */
        return(FALSE);
    }

    /* The one implementation, into the new picture.  A fresh picture of   */
    /* the source's size and depth passes every check it makes, so this    */
    /* refusal is a guard; its reason is kept if it ever fires.            */
    if (!IMG_TryConvertChannelsInto(imgIn, imgNew, sReason))
    {   /* Refused: nothing is handed over, and the picture goes. */
        IMG_Release(&imgNew);
        return(FALSE);
    }

    /* Handed over only once every pixel is converted. */
    *ppImgOut = imgNew;

    /* A new buffer of the requested shape, holding the same image. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* IMG_TryConvertChannelsSizes:                                               */
/*                                                                            */
/* Every refusal IMG_TryConvertChannels makes, without converting or          */
/* allocating anything, and how many samples the converted picture holds:     */
/* what a caller of IMG_TryConvertChannelsInto allocates for the              */
/* destination's live array -- bytes at 8 bits, uint16_t elements at 16.      */
/*                                                                            */
/* The refusals are the allocating form's own, in its order and its words:    */
/* a source IMG_TryValidate rejects, a target count outside 1 to 4, and a     */
/* product of width, height and the target count that does not fit an int,    */
/* worded as IMG_TryAllocate words it.                                        */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn        : Source buffer; must be valid per IMG_TryValidate.       */
/*     iNewChannels : Desired channel count, one of the IMG_CHANNELS_*        */
/*                    values.                                                 */
/*     piSamplesOut : Receives width x height x iNewChannels; 0 on refusal.   */
/*                    A null pointer is refused.                              */
/*     sReason      : Receives "" or why the conversion would be refused.     */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the conversion is possible and the count was given;    */
/*           FALSE when it would be refused, with the reason.                 */
/*----------------------------------------------------------------------------*/
int IMG_TryConvertChannelsSizes(const IMG_strctBuffer *imgIn, int iNewChannels,
                                int *piSamplesOut, char sReason[])
{
    int64_t lSamples;

    /* Fail closed, as IMG_TryAllocate does. */
    Img_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (piSamplesOut == 0)
    {   /* There is nowhere to report the count. */
        Img_SetReason(sReason, IMG_REASON_BYTES, "%s", "sample count output is null");
        return(FALSE);
    }

    /* No count unless every check below passes. */
    *piSamplesOut = 0;

    if (!IMG_TryValidate(imgIn, sReason))
    {   /* Source is malformed; pass the validator's own reason up unchanged. */
        return(FALSE);
    }

    if (iNewChannels < IMG_CHANNELS_GRAY || iNewChannels > IMG_CHANNELS_RGBA)
    {   /* Target channel count outside 1..4 has no meaning in this layout. */
        Img_SetReason(sReason, IMG_REASON_BYTES,
                       "target channel count %d is not 1, 2, 3 or 4", iNewChannels);
        return(FALSE);
    }

    /* The destination's sample count in int64_t, as IMG_TryAllocate     */
    /* forms it: the source's sides are each legal, but a wider target   */
    /* can push their product past what an int can index.                */
    lSamples = (int64_t)imgIn->IMG_iWidth * (int64_t)imgIn->IMG_iHeight * (int64_t)iNewChannels;

    if (lSamples > (int64_t)INT_MAX)
    {   /* The product does not fit an array index; the allocator's words. */
        Img_SetReason(sReason, IMG_REASON_BYTES,
                       "image needs %" PRId64 " samples, which exceeds the maximum array length",
                       lSamples);
        return(FALSE);
    }

    /* The count, now known to fit. */
    *piSamplesOut = (int)lSamples;

    /* The conversion can be made into a picture of that many samples. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* IMG_TryConvertChannelsInto:                                                */
/*                                                                            */
/* The channel conversion of IMG_TryConvertChannels -- every one of the       */
/* twelve combinations and the same-count copy, with its alpha and luma       */
/* rules -- written into a picture the CALLER supplies, so a caller that      */
/* converts often can keep one destination and allocate nothing here.         */
/*                                                                            */
/* The destination's channel count IS the target.  Its width, height and      */
/* depth must equal the source's; its live array may be longer than its       */
/* geometry needs (IMG_TryValidate accepts that), and only the geometry's     */
/* samples are written, so the rest is left as it was.                        */
/*                                                                            */
/* THE TWO ARRAYS MUST NOT OVERLAP, and an overlap is refused: widening       */
/* writes ahead of the reads still to come, so converting a picture over      */
/* itself would read samples it had already overwritten.  Two pointers can    */
/* overlap in part, so the byte ranges are compared, not the pointers alone.  */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn       : Source buffer; must be valid per IMG_TryValidate; not    */
/*                   modified.                                                */
/*     imgIo       : Destination picture, valid per IMG_TryValidate, of the   */
/*                   source's width, height and depth; its samples are        */
/*                   overwritten.  A null pointer is refused with a reason.   */
/*     sReason     : Receives "" or why the conversion was refused.           */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when every pixel was converted into imgIo.  On FALSE        */
/*           nothing has been written.                                        */
/*----------------------------------------------------------------------------*/
int IMG_TryConvertChannelsInto(const IMG_strctBuffer *imgIn, IMG_strctBuffer *imgIo,
                               char sReason[])
{
    char sFinding[IMG_FINDING_BYTES];
    uintptr_t uInFirst;
    uintptr_t uInEnd;
    uintptr_t uOutFirst;
    uintptr_t uOutEnd;
    int iSamples;
    int iElementBytes;
    int iPixels;
    int iSrcChannels;
    int iNewChannels;
    int iOpaque;
    int iSrc;
    int iDst;
    int iLuma;
    int i;
    int c;

    /* Fail closed, as IMG_TryAllocate does. */
    Img_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (imgIo == 0)
    {   /* There is no picture to convert into. */
        Img_SetReason(sReason, IMG_REASON_BYTES, "%s", "image output is null");
        return(FALSE);
    }

    /* The source, the target count and its product, refused exactly as    */
    /* the allocating form refuses them; the destination's channel count   */
    /* is the target.                                                      */
    iNewChannels = imgIo->IMG_iChannels;

    if (!IMG_TryConvertChannelsSizes(imgIn, iNewChannels, &iSamples, sReason))
    {   /* Refused; the reason stands. */
        return(FALSE);
    }

    /* The destination must itself be sound before it is written: its        */
    /* geometry legal and its live array at least that geometry's samples.   */
    if (!IMG_TryValidate(imgIo, sFinding))
    {   /* Named as the destination, with the validator's own finding. */
        Img_SetReason(sReason, IMG_REASON_BYTES, "the destination picture: %s", sFinding);
        return(FALSE);
    }

    if (imgIo->IMG_iWidth != imgIn->IMG_iWidth || imgIo->IMG_iHeight != imgIn->IMG_iHeight ||
        imgIo->IMG_iBitsPerSample != imgIn->IMG_iBitsPerSample)
    {   /* A conversion changes the channels only; any other difference is   */
        /* a caller's mismatch, and walking it would index past one array.   */
        Img_SetReason(sReason, IMG_REASON_BYTES,
                       "the destination is %dx%d at %d bits; the source is %dx%d at %d bits",
                       imgIo->IMG_iWidth, imgIo->IMG_iHeight, imgIo->IMG_iBitsPerSample,
                       imgIn->IMG_iWidth, imgIn->IMG_iHeight, imgIn->IMG_iBitsPerSample);
        return(FALSE);
    }

    /* THE OVERLAP TEST, over the bytes each conversion touches: the      */
    /* source's geometry and the destination's.  The addresses are        */
    /* compared as uintptr_t, the one way C lets two pointers into what   */
    /* may be unrelated objects be ordered; on the flat-memory targets    */
    /* this library builds for, that is the true layout.  Two ranges      */
    /* overlap when each starts before the other ends.                    */
    if (imgIn->IMG_iBitsPerSample == IMG_BITS_8)
    {   /* Eight-bit: the byte arrays are live, one byte a sample. */
        iElementBytes = (int)sizeof(uint8_t);
        uInFirst = (uintptr_t)imgIn->IMG_pSamples8;
        uOutFirst = (uintptr_t)imgIo->IMG_pSamples8;
    }
    else
    {   /* Sixteen-bit: the uint16_t arrays are live instead. */
        iElementBytes = (int)sizeof(uint16_t);
        uInFirst = (uintptr_t)imgIn->IMG_pSamples16;
        uOutFirst = (uintptr_t)imgIo->IMG_pSamples16;
    }

    uInEnd = uInFirst + ((uintptr_t)IMG_SampleCount(imgIn) * (uintptr_t)iElementBytes);
    uOutEnd = uOutFirst + ((uintptr_t)iSamples * (uintptr_t)iElementBytes);

    if (uInFirst < uOutEnd && uOutFirst < uInEnd)
    {   /* The destination shares storage with the source: refused, as      */
        /* this function's header explains, before any sample is written.   */
        Img_SetReason(sReason, IMG_REASON_BYTES, "%s",
                       "the destination's samples overlap the source's; a conversion needs separate storage");
        return(FALSE);
    }

    /* The pixel count cannot overflow: a validated source holds at   */
    /* least this many samples in one array.                          */
    iPixels = imgIn->IMG_iWidth * imgIn->IMG_iHeight;
    iSrcChannels = imgIn->IMG_iChannels;

    if (imgIn->IMG_iBitsPerSample == IMG_BITS_8)
    {   /* Eight-bit path: both buffers use the byte arrays. */
        iOpaque = IMG_OPAQUE_8;
    }
    else
    {   /* Sixteen-bit path: both use the uint16_t arrays, and opaque is 0xFFFF not 0xFF. */
        iOpaque = IMG_OPAQUE_16;
    }

    /* Conversion preserves the source's pixel order. */
    for (i = 0; i < iPixels; i++)
    {   /* One pixel per iteration.  The index arithmetic is hoisted    */
        /* out of the per-channel work below because the two strides    */
        /* differ and recomputing them per channel is the easiest way   */
        /* to get this loop subtly wrong.                               */
        iSrc = i * iSrcChannels;
        iDst = i * iNewChannels;

        if (iSrcChannels == iNewChannels)
        {   /* No conversion: copy the pixel's samples straight across. */
            for (c = 0; c < iSrcChannels; c++)
            {   /* Same count, same order, same values. */
                Img_PutSample(imgIo, iDst + c, Img_GetSample(imgIn, iSrc + c));
            }
        }
        else if (iSrcChannels == IMG_CHANNELS_GRAY && iNewChannels == IMG_CHANNELS_GRAY_ALPHA)
        {   /* 1 to 2: keep the grey, add an opaque alpha. */
            Img_PutSample(imgIo, iDst, Img_GetSample(imgIn, iSrc));
            Img_PutSample(imgIo, iDst + 1, iOpaque);
        }
        else if (iSrcChannels == IMG_CHANNELS_GRAY && iNewChannels == IMG_CHANNELS_RGB)
        {   /* 1 to 3: the grey value becomes all three color channels. */
            Img_PutSample(imgIo, iDst, Img_GetSample(imgIn, iSrc));
            Img_PutSample(imgIo, iDst + 1, Img_GetSample(imgIn, iSrc));
            Img_PutSample(imgIo, iDst + 2, Img_GetSample(imgIn, iSrc));
        }
        else if (iSrcChannels == IMG_CHANNELS_GRAY && iNewChannels == IMG_CHANNELS_RGBA)
        {   /* 1 to 4: grey into all three colors, plus opaque alpha. */
            Img_PutSample(imgIo, iDst, Img_GetSample(imgIn, iSrc));
            Img_PutSample(imgIo, iDst + 1, Img_GetSample(imgIn, iSrc));
            Img_PutSample(imgIo, iDst + 2, Img_GetSample(imgIn, iSrc));
            Img_PutSample(imgIo, iDst + 3, iOpaque);
        }
        else if (iSrcChannels == IMG_CHANNELS_GRAY_ALPHA && iNewChannels == IMG_CHANNELS_GRAY)
        {   /* 2 to 1: keep the grey, discard the alpha. */
            Img_PutSample(imgIo, iDst, Img_GetSample(imgIn, iSrc));
        }
        else if (iSrcChannels == IMG_CHANNELS_GRAY_ALPHA && iNewChannels == IMG_CHANNELS_RGB)
        {   /* 2 to 3: grey into all three colors, alpha discarded. */
            Img_PutSample(imgIo, iDst, Img_GetSample(imgIn, iSrc));
            Img_PutSample(imgIo, iDst + 1, Img_GetSample(imgIn, iSrc));
            Img_PutSample(imgIo, iDst + 2, Img_GetSample(imgIn, iSrc));
        }
        else if (iSrcChannels == IMG_CHANNELS_GRAY_ALPHA && iNewChannels == IMG_CHANNELS_RGBA)
        {   /* 2 to 4: grey into all three colors, alpha carried across. */
            Img_PutSample(imgIo, iDst, Img_GetSample(imgIn, iSrc));
            Img_PutSample(imgIo, iDst + 1, Img_GetSample(imgIn, iSrc));
            Img_PutSample(imgIo, iDst + 2, Img_GetSample(imgIn, iSrc));
            Img_PutSample(imgIo, iDst + 3, Img_GetSample(imgIn, iSrc + 1));
        }
        else if (iSrcChannels == IMG_CHANNELS_RGB && iNewChannels == IMG_CHANNELS_GRAY)
        {   /* 3 to 1: color collapses to weighted luminance. */
            iLuma = Img_ComputeLuma(Img_GetSample(imgIn, iSrc),
                                     Img_GetSample(imgIn, iSrc + 1),
                                     Img_GetSample(imgIn, iSrc + 2));
            Img_PutSample(imgIo, iDst, iLuma);
        }
        else if (iSrcChannels == IMG_CHANNELS_RGB && iNewChannels == IMG_CHANNELS_GRAY_ALPHA)
        {   /* 3 to 2: luminance plus a synthesised opaque alpha. */
            iLuma = Img_ComputeLuma(Img_GetSample(imgIn, iSrc),
                                     Img_GetSample(imgIn, iSrc + 1),
                                     Img_GetSample(imgIn, iSrc + 2));
            Img_PutSample(imgIo, iDst, iLuma);
            Img_PutSample(imgIo, iDst + 1, iOpaque);
        }
        else if (iSrcChannels == IMG_CHANNELS_RGB && iNewChannels == IMG_CHANNELS_RGBA)
        {   /* 3 to 4: colors unchanged, opaque alpha appended. */
            Img_PutSample(imgIo, iDst, Img_GetSample(imgIn, iSrc));
            Img_PutSample(imgIo, iDst + 1, Img_GetSample(imgIn, iSrc + 1));
            Img_PutSample(imgIo, iDst + 2, Img_GetSample(imgIn, iSrc + 2));
            Img_PutSample(imgIo, iDst + 3, iOpaque);
        }
        else if (iSrcChannels == IMG_CHANNELS_RGBA && iNewChannels == IMG_CHANNELS_GRAY)
        {   /* 4 to 1: luminance of the color channels; alpha discarded. */
            iLuma = Img_ComputeLuma(Img_GetSample(imgIn, iSrc),
                                     Img_GetSample(imgIn, iSrc + 1),
                                     Img_GetSample(imgIn, iSrc + 2));
            Img_PutSample(imgIo, iDst, iLuma);
        }
        else if (iSrcChannels == IMG_CHANNELS_RGBA && iNewChannels == IMG_CHANNELS_GRAY_ALPHA)
        {   /* 4 to 2: luminance, with the original alpha carried across. */
            iLuma = Img_ComputeLuma(Img_GetSample(imgIn, iSrc),
                                     Img_GetSample(imgIn, iSrc + 1),
                                     Img_GetSample(imgIn, iSrc + 2));
            Img_PutSample(imgIo, iDst, iLuma);
            Img_PutSample(imgIo, iDst + 1, Img_GetSample(imgIn, iSrc + 3));
        }
        else
        {   /* The only combination left is 4 to 3: colors kept, alpha dropped. */
            Img_PutSample(imgIo, iDst, Img_GetSample(imgIn, iSrc));
            Img_PutSample(imgIo, iDst + 1, Img_GetSample(imgIn, iSrc + 1));
            Img_PutSample(imgIo, iDst + 2, Img_GetSample(imgIn, iSrc + 2));
        }
    }

    /* Every pixel of the picture is now in the caller's destination. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Img_ComputeLuma:                                                           */
/*                                                                            */
/* Collapses red, green and blue into a single luminance sample using         */
/* the BT.601 integer weights.  See the constants above for why these         */
/* particular numbers and why the same shift serves both depths.              */
/*                                                                            */
/* Arguments:                                                                 */
/*     iRed    : Red sample, in the buffer's own range.                       */
/*     iGreen  : Green sample.                                                */
/*     iBlue   : Blue sample.                                                 */
/*                                                                            */
/* Returns:                                                                   */
/*     int     : The luminance, in the same range as the inputs.              */
/*----------------------------------------------------------------------------*/
static int Img_ComputeLuma(int iRed, int iGreen, int iBlue)
{
    /* Weights sum to 256, so the shift is an exact divide by their   */
    /* total and the result cannot leave the input range.             */
    return(((iRed * IMG_LUMA_WEIGHT_R) + (iGreen * IMG_LUMA_WEIGHT_G)
              + (iBlue * IMG_LUMA_WEIGHT_B)) >> IMG_LUMA_SHIFT);
}

/*----------------------------------------------------------------------------*/
/* Img_GetSample:                                                             */
/*                                                                            */
/* Reads one sample by flat index from whichever array the buffer's           */
/* depth makes live, returning it as an int so callers do not branch          */
/* on depth themselves.                                                       */
/*                                                                            */
/* This is what keeps the channel conversion (IMG_TryConvertChannelsInto      */
/* and its cover) a single set of twelve cases rather than two                */
/* near-identical sets -- which is exactly the                                */
/* duplication that lets an 8-bit fix miss its 16-bit twin.  The cost         */
/* is one branch per sample; the conversion is not an inner loop that         */
/* runs per output pixel of a scaled image, so that is the right              */
/* trade here.                                                                */
/*                                                                            */
/* Bounds are not checked; the caller has already established them.           */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn   : A validated buffer.                                          */
/*     iIndex  : Flat sample index into the live array.                       */
/*                                                                            */
/* Returns:                                                                   */
/*     int     : The sample value, 0..255 or 0..65535 by depth.               */
/*----------------------------------------------------------------------------*/
static int Img_GetSample(const IMG_strctBuffer *imgIn, int iIndex)
{
    if (imgIn->IMG_iBitsPerSample == IMG_BITS_8)
    {   /* Eight-bit: the byte array is the live one. */
        return((int)imgIn->IMG_pSamples8[iIndex]);
    }

    /* Sixteen-bit: the uint16_t array is live instead. */
    return((int)imgIn->IMG_pSamples16[iIndex]);
}

/*----------------------------------------------------------------------------*/
/* Img_PutSample:                                                             */
/*                                                                            */
/* Writes one sample by flat index into whichever array the buffer's          */
/* depth makes live.  The counterpart of Img_GetSample and paired             */
/* with it for the same reason.                                               */
/*                                                                            */
/* Bounds are not checked; the caller has already established them.           */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIo   : A validated buffer, written in place.                        */
/*     iIndex  : Flat sample index into the live array.                       */
/*     iValue  : Value to store.  Narrowed to the array's element             */
/*               type, which is safe because every value written here         */
/*               originates from a sample of the same depth or from           */
/*               the matching IMG_OPAQUE_* constant.                          */
/*                                                                            */
/* Returns:                                                                   */
/*     void    : The sample is stored.                                        */
/*----------------------------------------------------------------------------*/
static void Img_PutSample(IMG_strctBuffer *imgIo, int iIndex, int iValue)
{
    if (imgIo->IMG_iBitsPerSample == IMG_BITS_8)
    {   /* Eight-bit: store into the byte array. */
        imgIo->IMG_pSamples8[iIndex] = (uint8_t)iValue;
    }
    else
    {   /* Sixteen-bit: store into the uint16_t array. */
        imgIo->IMG_pSamples16[iIndex] = (uint16_t)iValue;
    }
}

/*----------------------------------------------------------------------------*/
/* IMG_Release:                                                               */
/*                                                                            */
/* Frees what the image's ownership flags say it owns -- its sample array,    */
/* and the record itself -- and nulls the caller's slot.  A borrowed sample   */
/* array, or a record of the caller's own (on its stack, say), is emptied     */
/* but not freed.  Releasing the same slot again is safe.                     */
/*                                                                            */
/* Arguments:                                                                 */
/*     ppImg : where the caller holds the image; a null slot, or one holding  */
/*             null, does nothing.  A record built by hand must have gone     */
/*             through IMG_Init before its ownership flags were set.          */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the caller's slot is nulled, and nothing is owned through it    */
/*            any more.                                                       */
/*----------------------------------------------------------------------------*/
void IMG_Release(IMG_strctBuffer **ppImg)
{
    IMG_strctBuffer *img;
    int bOwnsRecord;

    if (ppImg == 0 || *ppImg == 0)
    {   /* An empty output slot owns nothing and is already released. */
        return;
    }

    /* Remember record ownership before clearing its fields. */
    img = *ppImg;
    bOwnsRecord = img->IMG_bOwnsRecord;

    if (img->IMG_bOwnsSamples8)
    {   /* Only explicitly transferred sample storage is ours to release. */
        free(img->IMG_pSamples8);
    }

    if (img->IMG_bOwnsSamples16)
    {   /* Release explicitly owned sixteen-bit sample storage. */
        free(img->IMG_pSamples16);
    }

    /* Make borrowed records reusable too, then revoke the caller's slot. */
    IMG_Init(img);
    *ppImg = 0;

    if (bOwnsRecord)
    {   /* Heap carriers created by TryAllocate are owned with their samples. */
        free(img);
    }
}

/*----------------------------------------------------------------------------*/
/* Img_SetReason:                                                             */
/*                                                                            */
/* Format a diagnostic into optional caller-owned storage. This adds no       */
/* allocation failure to an error path and keeps reasons out of owned state.  */
/*                                                                            */
/* Arguments:                                                                 */
/*     sReason     : writable text buffer, or null to suppress text.          */
/*     iReasonSize : byte capacity including the terminator; nonpositive      */
/*                   suppresses text.                                         */
/*     sFormat     : trusted printf-format text from this module.             */
/*     ...         : values matching that format.                             */
/*                                                                            */
/* Returns:                                                                   */
/*     void : nonempty supplied storage contains terminated, possibly         */
/*            truncated text. Operation status is independent of this text.   */
/*----------------------------------------------------------------------------*/
static void Img_SetReason(char sReason[], int iReasonSize,
                           const char *sFormat, ...)
{
    va_list args;

    if (sReason == 0 || iReasonSize < 1)
    {   /* A caller can request status alone without a diagnostic allocation. */
        return;
    }

    /* Initialize even an encoding-error result, then force the last byte   */
    /* to terminate independently of how much formatting could fit.         */
    sReason[0] = '\0';
    va_start(args, sFormat);
    vsnprintf(sReason, (size_t)iReasonSize, sFormat, args);
    va_end(args);
    sReason[iReasonSize - 1] = '\0';
}
