/*----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                           */
/* Copyright (c) 2026 B. C. Services                                          */
/*                                                                            */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for  */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.        */
/*----------------------------------------------------------------------------*/
/* BmpCodec.h -- Windows and OS/2 bitmap decode/encode operations.            */
/*----------------------------------------------------------------------------*/

/* Include once: a second include would define the options record again. */
#ifndef BMP_BMPCODEC_H
#define BMP_BMPCODEC_H

/* The image record, the memory-buffer records and IMG_REASON_BYTES the   */
/* prototypes below name, with the fixed-width integers they use.         */
#include "../Core/ImageBuffer.h"

/*----------------------------------------------------------------------------*/
/* BMPOPT_strctEncodeOptions:                                                 */
/* Encoder settings for BMP.  The format has no quality or effort setting     */
/* -- only the pixel layout to write, and run-length compression at the       */
/* palettised depths.                                                         */
/*----------------------------------------------------------------------------*/

typedef struct BMPOPT_strctEncodeOptions
{
    /*------------------------------------------------------------------------*/
    /* 4 and 8 write PALETTISED files with a 40-byte BITMAPINFOHEADER and     */
    /* a color table. The source must have at most 16 or 256 distinct         */
    /* colors respectively; see Bmp_TryEncodePalettised for why more is       */
    /* refused rather than quantised.                                         */
    /*                                                                        */
    /* 24 writes BI_RGB with a 40-byte BITMAPINFOHEADER and no alpha.         */
    /* 32 writes BI_BITFIELDS with a 108-byte V4 header carrying explicit     */
    /* channel masks -- which is what stb does, and for a good reason         */
    /* recorded at BMP_TryEncodeInto: plain BI_RGB at 32 bits with an alpha   */
    /* mask is ignored by most readers.                                       */
    /*------------------------------------------------------------------------*/
    int BMPOPT_iBitsPerPixel; // 4, 8, 24 or 32

    /*------------------------------------------------------------------------*/
    /* TRUE run-length compresses a palettised file: BI_RLE8 at 8 bits,       */
    /* BI_RLE4 at 4.  REFUSED at 24 and 32 bits, where the format defines     */
    /* no compression, and with a top-down file.                              */
    /*                                                                        */
    /* Off by default. RLE can be smaller on flat synthetic images and LARGER */
    /* on photographic ones -- a row with no repeats costs a two-byte         */
    /* absolute-run header on top of its pixels -- so it is a choice the      */
    /* caller makes about their own data, not one to make for them.           */
    /*------------------------------------------------------------------------*/
    int BMPOPT_bRleCompress; // FALSE selects uncompressed pixels; the chosen depth sets RGB/bitfields

    /*----------------------------------------------------------------------------*/
    /* TRUE writes a negative height, meaning the first row in the file           */
    /* is the TOP row.  Legal for an uncompressed file only -- a top-down DIB     */
    /* cannot be RLE compressed, and the encoder refuses the pair -- and not      */
    /* what stb's writer does; the default stays bottom-up, the form              */
    /* stb_image_write.h emits.  Which other readers refuse a top-down file is    */
    /* not established here.                                                      */
    /*----------------------------------------------------------------------------*/
    int BMPOPT_bTopDown; // FALSE writes the conventional bottom-up form
} BMPOPT_strctEncodeOptions;

/* The scratch tables the buffer forms take -- documentation table. The     */
/* decode's palette is 256 entries of R, G, B, A; the encode's palette is   */
/* the same shape, and its color lookup holds twice the palette's entries   */
/* as keys and again as values. A caller's table may be longer; a           */
/* 4-bit encode needs only a sixteenth of the encode's two.                 */
#define BMP_DECODE_PALETTE_BYTES (256 * 4)      // bytes; the palette BMP_TryDecodeInto reads a file's colors into
#define BMP_ENCODE_PALETTE_BYTES (256 * 4)      // bytes; the palette BMP_TryEncodeInto builds at 4 or 8 bits
#define BMP_ENCODE_MAP_INTS      (256 * 2 * 2)  // ints; the color lookup BMP_TryEncodeInto builds at 4 or 8 bits

/*-----------------------------------------------------------------------------*/
/* Public operations -- documentation table. Options are a plain value record, */
/* borrowed by encode; null settings request the defaults. Images supplied     */
/* for encoding stay caller-owned. Successful decode images are released with  */
/* IMG_Release; encoded bytes are malloc storage freed by the caller.          */
/* Pass non-null output slots (whatever they hold is overwritten). With valid  */
/* slots, failures hand back a null image/data and a zero encoded length.      */
/* Reasons use optional caller storage of                                      */
/* IMG_REASON_BYTES; a null buffer suppresses the text, never the status.      */
/* Callers guarantee readable input extents and valid image storage/ownership; */
/* the length checks trust the stated lengths, as C cannot see an allocation.  */
/*-----------------------------------------------------------------------------*/
BMPOPT_strctEncodeOptions BMP_DefaultEncodeOptions(void); // return 24-bit bottom-up defaults as an allocation-free value record
int BMP_TryDecode(IMG_strctBytes mbufData, int iOffset,
                  int iLength, IMG_strctBuffer **ppImgOut,
                  char sReason[]); // allocating cover over BMP_TryDecodeInto: an owned picture of the file's shape
int BMP_TryMeasureDecode(IMG_strctBytes mbufData, int iOffset,
                         int iLength, int *piWidth, int *piHeight,
                         int *piChannels, char sReason[]); // parse the headers and give the picture's size; no allocation
int BMP_TryDecodeInto(IMG_strctBytes mbufData, int iOffset,
                      int iLength, IMG_strctBytes mbufPalette,
                      IMG_strctBuffer *imgOut, char sReason[]); // decode into the caller's exact-shape picture, a BMP_DECODE_PALETTE_BYTES table as scratch; no allocation
int BMP_TryEncode(const IMG_strctBuffer *imgIn,
                  const BMPOPT_strctEncodeOptions *optIn, uint8_t **ppDataOut,
                  int *piLengthOut, char sReason[]); // allocating cover over BMP_TryEncodeInto: the largest file's buffer and the scratch, the file written, shrunk to it
int BMP_TryEncodeSizes(const IMG_strctBuffer *imgIn,
                       const BMPOPT_strctEncodeOptions *optIn,
                       int *piOutputBytes, int *piIndexBytes,
                       char sReason[]); // check the picture and options; give the largest file and the index scratch (0 at 24 / 32 bits); no allocation
int BMP_TryEncodeInto(const IMG_strctBuffer *imgIn,
                      const BMPOPT_strctEncodeOptions *optIn,
                      IMG_strctBytes mbufPalette,
                      IMG_strctBytes mbufIndices,
                      IMG_strctInts mbufMap, IMG_strctBytes mbufOut, int iOutOffset, int iOutCapacity,
                      int *piWritten, int *pbOverflow, char sReason[]); // write the file into the caller's window, widening per pixel, the three tables scratch at 4 / 8 bits; overflow flagged, no allocation

#endif
