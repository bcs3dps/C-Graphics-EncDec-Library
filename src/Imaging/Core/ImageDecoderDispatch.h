/*----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                           */
/* Copyright (c) 2026 B. C. Services                                          */
/*                                                                            */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for  */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.        */
/*----------------------------------------------------------------------------*/
/* ImageDecoderDispatch.h -- format sniffing and named codec dispatch.        */
/*----------------------------------------------------------------------------*/

/* Include once: the guard keeps a second inclusion from declaring the   */
/* format constants and the operations twice.                            */
#ifndef IMGDEC_IMAGEDECODERDISPATCH_H
#define IMGDEC_IMAGEDECODERDISPATCH_H

/* ImageBuffer.h: the image record the decodes fill, and the memory   */
/* buffer records every array argument travels in.                    */
#include "ImageBuffer.h"

/*----------------------------------------------------------------------------*/
/* Format identifiers returned by IMGDEC_TrySniffFormat.  Plain int           */
/* constants rather than an enum, to stay consistent with the rest of         */
/* the library's C-shaped surface and to keep the values stable if a          */
/* format is ever added in the middle of the list.                            */
/*----------------------------------------------------------------------------*/

#define IMGDEC_FORMAT_UNKNOWN 0  // no signature matched
#define IMGDEC_FORMAT_PNG 1      // Portable Network Graphics
#define IMGDEC_FORMAT_JPEG 2     // JFIF / EXIF JPEG
#define IMGDEC_FORMAT_BMP 3      // Windows / OS-2 device-independent bitmap
#define IMGDEC_FORMAT_QOI 4      // Quite OK Image
#define IMGDEC_FORMAT_GIF 5      // Graphics Interchange Format, 87a or 89a

/* Public operations -- documentation table.  Each borrows its input and an   */
/* optional reason buffer of IMG_REASON_BYTES.                                */
int IMGDEC_TryValidateWindow(IMG_strctBytes mbufData, int iOffset, int iLength,
    char sReason[]);  // Validate a nonempty source window using explicit extent.
int IMGDEC_TrySniffFormat(IMG_strctBytes mbufData, int iOffset, int iLength,
    int *piFormatOut, char sReason[]);  // Report a format id, UNKNOWN on failure.
int IMGDEC_TryDecodeAny(IMG_strctBytes mbufData, int iOffset, int iLength,
    IMG_strctBuffer **ppImgOut, char sReason[]);       // Transfer owned image output; release with IMG_Release.
int IMGDEC_TryMeasureDecodeAny(IMG_strctBytes mbufData, int iOffset, int iLength,
    int *piFormatOut, int *piWidthOut, int *piHeightOut, int *piChannelsOut,
    int *piBitsPerSampleOut, int *piByteScratchOut, int *piShortScratchOut,
    int *piUShortScratchOut, int *piIntScratchOut, char sReason[]);  // The buffer form's first half: format, picture shape and four scratch counts by element type.
int IMGDEC_TryDecodeAnyInto(IMG_strctBytes mbufData, int iOffset, int iLength,
    IMG_strctBuffer *imgIo, IMG_strctBytes mbufByteScratch, IMG_strctShorts mbufShortScratch,
    IMG_strctUShorts mbufUShortScratch, IMG_strctInts mbufIntScratch, char sReason[]);  // The buffer form's second half: decode into the caller's picture, every codec piece carved from the scratch; allocates nothing the picture sizes.
char *IMGDEC_FormatName(int iFormat, char sName[], int iNameCapacity);                  // Return caller string; NULL if storage is absent.

#endif
