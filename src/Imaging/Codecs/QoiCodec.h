/*----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                           */
/* Copyright (c) 2026 B. C. Services                                          */
/*                                                                            */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for  */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.        */
/*----------------------------------------------------------------------------*/
/* QoiCodec.h -- the Quite OK Image codec and its encoder options.            */
/*----------------------------------------------------------------------------*/

/* Include once: the guard keeps a second inclusion from declaring the   */
/* options record, the colorspace values and the operations twice.       */
#ifndef QOI_QOICODEC_H
#define QOI_QOICODEC_H

/* ImageBuffer.h: the image record (a decode hands back an owned one, an   */
/* encode borrows a validated one) and the memory buffer records.          */
#include "../Core/ImageBuffer.h"

/*----------------------------------------------------------------------------*/
/* QOIOPT_strctEncodeOptions:                                                 */
/* Encoder settings for QOI.  There is exactly one, because the format        */
/* has no quality, no filter choice and no compression level -- it is         */
/* lossless and single-pass, so the only thing left to say about an image     */
/* is how its color values should be interpreted.                             */
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* The colorspace byte written into the header.  Purely advisory:             */
/* QOI stores whatever values it is given either way, and neither this        */
/* decoder nor qoi.h converts samples on the strength of it.                  */
/* It records the author's intent for a consumer that cares.                  */
/*----------------------------------------------------------------------------*/
typedef struct QOIOPT_strctEncodeOptions
{
    int QOIOPT_iColorspace; // QOI_SRGB_LINEAR_ALPHA or QOI_LINEAR
} QOIOPT_strctEncodeOptions;

/*----------------------------------------------------------------------------*/
/* Colorspace values, as written into the header's fourteenth byte.           */
/*----------------------------------------------------------------------------*/
#define QOI_SRGB_LINEAR_ALPHA 0 // sRGB color channels, linear alpha
#define QOI_LINEAR 1            // all channels linear

/*-----------------------------------------------------------------------------*/
/* Public operations -- documentation table. Default options are a value       */
/* record with no allocation. Encode borrows imgIn and optional optIn.         */
/* Decode returns an owned image released with IMG_Release; encode returns     */
/* malloc memory freed by its caller. Pass empty, non-null output slots.       */
/* With valid slots, failures leave image/data null and encoded length zero.   */
/* Reasons are optional caller-owned text of IMG_REASON_BYTES; a null buffer   */
/* suppresses the text, and truncation never changes operation status.         */
/* Callers guarantee readable input extents and valid image storage/ownership; */
/* the length checks trust the stated lengths, as C cannot see an allocation.  */
/*-----------------------------------------------------------------------------*/
QOIOPT_strctEncodeOptions QOI_DefaultEncodeOptions(void); // return the source's default colorspace as a plain value, with no owned memory
int QOI_TryDecode(IMG_strctBytes mbufData, int iOffset,
                  int iLength, IMG_strctBuffer **ppImgOut,
                  char sReason[]); // allocating cover over QOI_TryDecodeInto: an owned eight-bit RGB/RGBA image
int QOI_TryMeasureDecode(IMG_strctBytes mbufData, int iOffset,
                         int iLength, int *piWidth, int *piHeight,
                         int *piChannels, char sReason[]); // check the header and end marker and give the picture's size; no allocation
int QOI_TryDecodeInto(IMG_strctBytes mbufData, int iOffset,
                      int iLength, IMG_strctBuffer *imgOut,
                      char sReason[]); // decode into the caller's picture of the file's exact shape, its array that size or larger; no allocation
int QOI_TryEncode(const IMG_strctBuffer *imgIn,
                  const QOIOPT_strctEncodeOptions *optIn, uint8_t **ppDataOut,
                  int *piLengthOut, char sReason[]); // allocating cover over QOI_TryEncodeInto: a worst-case buffer, the file written, shrunk to it
int QOI_TryEncodeSizes(const IMG_strctBuffer *imgIn, int *piOutputBytes,
                       char sReason[]); // check the picture and give the worst-case file size; no allocation
int QOI_TryEncodeInto(const IMG_strctBuffer *imgIn,
                      const QOIOPT_strctEncodeOptions *optIn, IMG_strctBytes mbufOut, int iOutOffset, int iOutCapacity,
                      int *piWritten, int *pbOverflow, char sReason[]); // write the file into the caller's window, widening 1/2 channels per pixel; overflow flagged, no allocation

/* The end of the once-only guard. */
#endif
