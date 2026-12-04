/*----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                           */
/* Copyright (c) 2026 B. C. Services                                          */
/*                                                                            */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for  */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.        */
/*----------------------------------------------------------------------------*/
/* ImageBuffer.h -- interleaved, tightly packed decoded image samples.        */
/*----------------------------------------------------------------------------*/

/* Include once: the guard keeps a second inclusion from declaring the   */
/* records, the inline constructors and the operations twice.            */
#ifndef IMG_IMAGEBUFFER_H
#define IMG_IMAGEBUFFER_H

/* stdint.h: the fixed-width sample types, the same on every target;          */
/* ImagingDefs.h: TRUE / FALSE and IMG_REASON_BYTES, the size of the reason   */
/* buffer each refusing function writes, so every caller has them.            */
#include <stdint.h>
#include "../ImagingDefs.h"

/*----------------------------------------------------------------------------*/
/* IMG_strctBuffer:                                                           */
/* A decoded raster image, plus the helpers that create and check             */
/* one. The "exactly one sample array is live" invariant is enforced          */
/* by the helpers below; encoders validate incoming buffers before indexing.  */
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* Channel counts.  These are the only four legal values, and they            */
/* double as the count itself, so arithmetic can use the field                */
/* directly rather than switching on an enum.                                 */
/*----------------------------------------------------------------------------*/
#define IMG_CHANNELS_GRAY 1          // one sample: luminance
#define IMG_CHANNELS_GRAY_ALPHA 2    // luminance, then alpha
#define IMG_CHANNELS_RGB 3           // red, green, blue in that order
#define IMG_CHANNELS_RGBA 4          // red, green, blue, then alpha

/*----------------------------------------------------------------------------*/
/* Sample depths.  Eight or sixteen bits, nothing else.  Sub-byte             */
/* depths (PNG's 1, 2 and 4) are expanded to 8 by the decoder, so             */
/* they never reach this type.                                                */
/*----------------------------------------------------------------------------*/
#define IMG_BITS_8 8                 // samples live in IMG_pSamples8
#define IMG_BITS_16 16               // samples live in IMG_pSamples16

/*----------------------------------------------------------------------------*/
/* Sanity ceiling on a single dimension.  Matches stb_image's own             */
/* default limit of 1 << 24. Its purpose is not to be a real-world cap but    */
/* to make a corrupt header fail immediately instead of asking the            */
/* allocator for an absurd block -- a decoder meets malformed bytes as a      */
/* matter of course (a truncated file, a slicer's bad output), and a bogus    */
/* width is the cheapest corruption there is.                                 */
/*----------------------------------------------------------------------------*/
#define IMG_MAX_DIMENSION (1 << 24)  // 16777216 pixels per side

/*----------------------------------------------------------------------------*/
/* Fully opaque alpha, per depth.  Two constants rather than one              */
/* computed value, because writing 255 into a 16-bit alpha channel            */
/* produces an image that is very nearly transparent rather than very         */
/* nearly opaque -- a mistake that looks like a decoder bug and is            */
/* not.                                                                       */
/*                                                                            */
/* PUBLIC, because the question "what value means opaque at this              */
/* sample width?" belongs to the type that owns the sample width, and         */
/* PngCodec.c and GifCodec.c both need the answer.  The alternative           */
/* is a private copy per codec, which is how one of them eventually           */
/* gets 255 where it needed 65535.                                            */
/*----------------------------------------------------------------------------*/
#define IMG_OPAQUE_8 255             // 0xFF
#define IMG_OPAQUE_16 65535          // 0xFFFF

/*----------------------------------------------------------------------------*/
/* The image itself. Plain public fields: this is a data carrier              */
/* held in a C struct.                                                        */
/* Every name carries the IMG_ group prefix and a Hungarian type tag,         */
/* so a grep for any one of them returns exactly this definition and          */
/* its real uses.                                                             */
/*----------------------------------------------------------------------------*/

/* Image state -- documentation table. Rows are top-first, interleaved and        */
/* unpadded. Sample lengths are counts of elements, never byte counts. Init       */
/* every externally built record before filling it. Borrowed inputs leave         */
/* ownership flags false; transfer malloc-family storage by setting its flag.     */
/* Callers supply truthful storage extents and ownership; TryValidate checks      */
/* geometry, pointer choices and declared live length, not allocation metadata.   */
typedef struct IMG_strctBuffer
{
    int IMG_iWidth;             // pixels across; always >= 1 on a valid buffer
    int IMG_iHeight;            // pixel rows; always >= 1 on a valid buffer
    int IMG_iChannels;          // one of the IMG_CHANNELS_* values above
    int IMG_iBitsPerSample;     // IMG_BITS_8 or IMG_BITS_16; nothing else
    uint8_t *IMG_pSamples8;     // live when 8-bit, else null
    uint16_t *IMG_pSamples16;   // live when 16-bit, else null
    int IMG_iSamples8Length;    // readable/writable eight-bit element extent
    int IMG_iSamples16Length;   // readable/writable sixteen-bit element extent
    int IMG_bOwnsSamples8;      // TRUE: Release frees the eight-bit allocation
    int IMG_bOwnsSamples16;     // TRUE: Release frees the sixteen-bit allocation
    int IMG_bOwnsRecord;        // TRUE: Release also frees this record itself
} IMG_strctBuffer;

/*----------------------------------------------------------------------------*/
/* MEMORY BUFFERS -- A BUFFER AND ITS LENGTH AS ONE ARGUMENT.  Every array a  */
/* function of the library takes travels as one of these: the pointer and     */
/* how many ELEMENTS (not bytes) it holds, one record type per element type,  */
/* so a buffer carries its own length.  They are passed BY VALUE -- two       */
/* words, two registers -- and each function unpacks its memory buffers into  */
/* a pointer and a length at entry, which the compiler turns into nothing.    */
/* None is const: a memory buffer may be read or written, and which one is    */
/* the function's contract, stated in its header.  Its pointer may be NULL    */
/* with a count of 0 where a function says the buffer is optional.            */
/*----------------------------------------------------------------------------*/
typedef struct IMG_strctBytes
{
    uint8_t *IMGBY_pData;   // the bytes; borrowed, never freed through the record
    int      IMGBY_iCount;  // how many bytes the caller's buffer holds
} IMG_strctBytes;

typedef struct IMG_strctShorts
{
    int16_t *IMGSH_pData;   // the signed 16-bit elements (GIF's LZW prefix table); borrowed
    int      IMGSH_iCount;  // how many elements
} IMG_strctShorts;

typedef struct IMG_strctUShorts
{
    uint16_t *IMGUS_pData;   // the unsigned 16-bit elements (16-bit samples); borrowed
    int       IMGUS_iCount;  // how many elements
} IMG_strctUShorts;

typedef struct IMG_strctInts
{
    int *IMGIN_pData;   // the int elements (maps, work tables); borrowed
    int  IMGIN_iCount;  // how many elements
} IMG_strctInts;

typedef struct IMG_strctFloats
{
    float *IMGFL_pData;   // the float elements (the resampler's intermediate); borrowed
    int    IMGFL_iCount;  // how many elements
} IMG_strctFloats;

/*----------------------------------------------------------------------------*/
/* The memory buffers' constructors: one from a pointer and a count, written  */
/* where a call is made -- F(IMG_Bytes(arrData, iDataLength), ...).  Static   */
/* inline in this header, so each compiles to the two values themselves; a    */
/* plain local filled and returned, since the C rules bar the compound        */
/* literal that would otherwise do it.                                        */
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* IMG_Bytes:                                                                 */
/*                                                                            */
/* A byte memory buffer over a caller's buffer, for handing it to the library */
/* as one argument.                                                           */
/*                                                                            */
/* Arguments:                                                                 */
/*     pData  : the buffer; NULL only where the function takes no buffer.     */
/*     iCount : how many bytes it holds.                                      */
/*                                                                            */
/* Returns:                                                                   */
/*     IMG_strctBytes : the memory buffer, by value.                          */
/*----------------------------------------------------------------------------*/
static inline IMG_strctBytes IMG_Bytes(uint8_t *pData, int iCount)
{
    IMG_strctBytes mbufOut;

    /* The two fields, as given. */
    mbufOut.IMGBY_pData  = pData;
    mbufOut.IMGBY_iCount = iCount;

    /* The memory buffer, by value. */
    return(mbufOut);
}

/*----------------------------------------------------------------------------*/
/* IMG_Shorts:                                                                */
/*                                                                            */
/* A signed 16-bit memory buffer over a caller's table (GIF's LZW prefixes).  */
/*                                                                            */
/* Arguments:                                                                 */
/*     pData  : the table; NULL only where the function takes no table.       */
/*     iCount : how many elements it holds.                                   */
/*                                                                            */
/* Returns:                                                                   */
/*     IMG_strctShorts : the memory buffer, by value.                         */
/*----------------------------------------------------------------------------*/
static inline IMG_strctShorts IMG_Shorts(int16_t *pData, int iCount)
{
    IMG_strctShorts mbufOut;

    /* The two fields, as given. */
    mbufOut.IMGSH_pData  = pData;
    mbufOut.IMGSH_iCount = iCount;

    /* The memory buffer, by value. */
    return(mbufOut);
}

/*----------------------------------------------------------------------------*/
/* IMG_UShorts:                                                               */
/*                                                                            */
/* An unsigned 16-bit memory buffer over a caller's buffer (16-bit samples).  */
/*                                                                            */
/* Arguments:                                                                 */
/*     pData  : the buffer; NULL only where the function takes no buffer.     */
/*     iCount : how many elements it holds.                                   */
/*                                                                            */
/* Returns:                                                                   */
/*     IMG_strctUShorts : the memory buffer, by value.                        */
/*----------------------------------------------------------------------------*/
static inline IMG_strctUShorts IMG_UShorts(uint16_t *pData, int iCount)
{
    IMG_strctUShorts mbufOut;

    /* The two fields, as given. */
    mbufOut.IMGUS_pData  = pData;
    mbufOut.IMGUS_iCount = iCount;

    /* The memory buffer, by value. */
    return(mbufOut);
}

/*----------------------------------------------------------------------------*/
/* IMG_Ints:                                                                  */
/*                                                                            */
/* An int memory buffer over a caller's table (a map, a work table).          */
/*                                                                            */
/* Arguments:                                                                 */
/*     pData  : the table; NULL only where the function takes no table.       */
/*     iCount : how many elements it holds.                                   */
/*                                                                            */
/* Returns:                                                                   */
/*     IMG_strctInts : the memory buffer, by value.                           */
/*----------------------------------------------------------------------------*/
static inline IMG_strctInts IMG_Ints(int *pData, int iCount)
{
    IMG_strctInts mbufOut;

    /* The two fields, as given. */
    mbufOut.IMGIN_pData  = pData;
    mbufOut.IMGIN_iCount = iCount;

    /* The memory buffer, by value. */
    return(mbufOut);
}

/*----------------------------------------------------------------------------*/
/* IMG_Floats:                                                                */
/*                                                                            */
/* A float memory buffer over the resampler's intermediate picture.           */
/*                                                                            */
/* Arguments:                                                                 */
/*     pData  : the buffer; NULL only where the function takes no buffer.     */
/*     iCount : how many elements it holds.                                   */
/*                                                                            */
/* Returns:                                                                   */
/*     IMG_strctFloats : the memory buffer, by value.                         */
/*----------------------------------------------------------------------------*/
static inline IMG_strctFloats IMG_Floats(float *pData, int iCount)
{
    IMG_strctFloats mbufOut;

    /* The two fields, as given. */
    mbufOut.IMGFL_pData  = pData;
    mbufOut.IMGFL_iCount = iCount;

    /* The memory buffer, by value. */
    return(mbufOut);
}

/*----------------------------------------------------------------------------*/
/* Public operations -- documentation table. Output slots must not hold an    */
/* unreleased owned image. Reasons are optional caller-owned NUL-terminated   */
/* text buffers of IMG_REASON_BYTES: a null buffer suppresses the text, never */
/* the status, and a long text is cut to fit. Ownership is not reference      */
/* counted: do not duplicate an owning record or release its aliases twice.   */
/*----------------------------------------------------------------------------*/
void IMG_Init(IMG_strctBuffer *img); // clear a fresh record without freeing; a live record must be released first
int IMG_TryAllocate(int iWidth, int iHeight, int iChannels, int iBitsPerSample,
                    IMG_strctBuffer **ppImgOut, char sReason[]);    // allocate a zero-filled owned raster, or report failure with null output
int IMG_TryValidate(const IMG_strctBuffer *imgIn, char sReason[]);  // check geometry, live pointer and a sample extent at least the geometry's before any indexing
int IMG_SampleCount(const IMG_strctBuffer *imgIn);                  // total samples in an already validated image; zero for null
int IMG_RowStride(const IMG_strctBuffer *imgIn);                    // samples per row, not bytes, in an already validated image; zero for null
int IMG_SampleIndex(const IMG_strctBuffer *imgIn, int iX, int iY,
                     int iChannel); // unchecked flat index for validated geometry/in-range coordinates; -1 for null
int IMG_TryConvertChannels(const IMG_strctBuffer *imgIn, int iNewChannels,
                           IMG_strctBuffer **ppImgOut, char sReason[]);  // allocating cover: independently owned copy at the same depth, including when channel counts match
int IMG_TryConvertChannelsSizes(const IMG_strctBuffer *imgIn, int iNewChannels,
                                int *piSamplesOut, char sReason[]);  // every refusal of the conversion, and the destination's sample count
int IMG_TryConvertChannelsInto(const IMG_strctBuffer *imgIn, IMG_strctBuffer *imgIo,
                               char sReason[]);  // convert into the caller's picture (same size and depth, its channels the target, array at least the geometry, no overlap); allocates nothing
void IMG_Release(IMG_strctBuffer **ppImg);       // free only flagged ownership, clear borrowed records, null the caller's slot; safe twice or with a null slot

#endif
