/*----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                           */
/* Copyright (c) 2026 B. C. Services                                          */
/*                                                                            */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for  */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.        */
/*----------------------------------------------------------------------------*/
/* JpegNeon.h -- the JPEG encoder's ARM NEON path: the scalar code's results  */
/* in JpegCodec.c, several values at a time in vector lanes.                  */
/*----------------------------------------------------------------------------*/
/* A SEPARATE PATH, AND SWITCHED.  The scalar code in JpegCodec.c is the      */
/* encoder; this file is an alternative to some of its stages, compiled only  */
/* where the compiler targets NEON (__ARM_NEON -- the library's armv7-neon    */
/* build, with -mfpu=neon-vfpv4) and never elsewhere.  JpegFast.c's fast      */
/* encoder uses this file's color conversion and reduction too (their two     */
/* switches below), and has its own switches for its load, DCT and quantiser  */
/* (JpegFast.h).  Each stage can be switched off at build time, alone or all  */
/* together, and the scalar stage then runs:                                  */
/*     -DJPEG_NO_NEON        no NEON stage at all                             */
/*     -DJPEG_NO_NEON_DCT    the forward DCT stays scalar                     */
/*     -DJPEG_NO_NEON_COLOR  the RGB to Y Cb Cr conversion stays scalar       */
/*     -DJPEG_NO_NEON_QUANT  the quantiser stays scalar                       */
/*     -DJPEG_NO_NEON_LOAD   every block is loaded by the scalar loader       */
/*     -DJPEG_NO_NEON_DOWN   the chroma downsampling stays scalar             */
/*                                                                            */
/* THE SAME BYTES, BY CONSTRUCTION AND BY CHECK.  Every NEON stage gives the  */
/* scalar stage's exact results -- the same products and the same rounding    */
/* in its lanes, or, for the quantiser's divide, a float estimate corrected   */
/* in exact integers -- so the JPEG it helps write is byte for byte the       */
/* scalar one's.  That is checked, not only argued: JPEG_CheckNeon in         */
/* JpegCodec.c runs both paths on the same blocks and counts the differences, */
/* and the screen helper's --neon-check reports it on the machine itself --   */
/* in a DEBUG build: the self-checks are compiled into no release build.      */
/*----------------------------------------------------------------------------*/

/* The header's once-only guard. */
#ifndef JPEGN_JPEGNEON_H
#define JPEGN_JPEGNEON_H

/* The fixed-width integers the stages' arguments use, and the   */
/* memory buffer records a caller's buffers travel in.           */
#include <stdint.h>
#include "../Core/ImageBuffer.h"

/*----------------------------------------------------------------------------*/
/* The switches -- documentation table.  Each is 1 when its NEON stage is     */
/* built and used, 0 when the scalar stage runs.                              */
/*----------------------------------------------------------------------------*/
#if defined(__ARM_NEON) && !defined(JPEG_NO_NEON)
#define JPEGN_NEON (1)                       // the compiler targets NEON and the path is not switched off
#else
#define JPEGN_NEON (0)                       // no NEON: every stage scalar
#endif

#if JPEGN_NEON && !defined(JPEG_NO_NEON_DCT)
#define JPEGN_NEON_DCT (1)                   // the forward DCT runs JPEGN_ForwardDct
#else
#define JPEGN_NEON_DCT (0)                   // the forward DCT runs JpegCodec.c's scalar transform
#endif

#if JPEGN_NEON && !defined(JPEG_NO_NEON_COLOR)
#define JPEGN_NEON_COLOR (1)                 // the color conversion runs JPEGN_BuildYCbCrPlanes
#else
#define JPEGN_NEON_COLOR (0)                 // the color conversion runs JpegCodec.c's scalar loop (and JpegFast.c its own)
#endif

#if JPEGN_NEON && !defined(JPEG_NO_NEON_QUANT)
#define JPEGN_NEON_QUANT (1)                 // the quantiser runs JPEGN_QuantizeNatural on divisors JPEGN_PrepareQuant made
#else
#define JPEGN_NEON_QUANT (0)                 // the quantiser runs JpegCodec.c's scalar divide
#endif

#if JPEGN_NEON && !defined(JPEG_NO_NEON_LOAD)
#define JPEGN_NEON_LOAD (1)                  // an interior block is loaded by JPEGN_LoadInteriorBlock (edge blocks keep the scalar loader)
#else
#define JPEGN_NEON_LOAD (0)                  // every block is loaded by JpegCodec.c's scalar loader
#endif

#if JPEGN_NEON && !defined(JPEG_NO_NEON_DOWN)
#define JPEGN_NEON_DOWN (1)                  // a 2 x 2 chroma reduction (4:2:0) runs JPEGN_Downsample2x2 (other factors stay scalar)
#else
#define JPEGN_NEON_DOWN (0)                  // every reduction runs JpegCodec.c's scalar loop (and JpegFast.c its own)
#endif

/* The module's functions -- documentation table. */
#if JPEGN_NEON_DCT
void JPEGN_ForwardDct(int arrBlockIo[]);     // the scalar Jpeg_ForwardDct's exact integer transform, rows then columns, in place, in NEON lanes
#endif
#if JPEGN_NEON_COLOR
void JPEGN_BuildYCbCrPlanes(IMG_strctBytes mbufRgb, uint8_t arrYOut[],
    uint8_t arrCbOut[], uint8_t arrCrOut[]); // the scalar Jpeg_BuildYCbCrPlanes's exact fixed-point conversion, eight pixels at a time, the tail one at a time
#endif
#if JPEGN_NEON_QUANT
void JPEGN_PrepareQuant(const int arrQuantIn[], int arrDivisorOut[],
    float arrRecipOut[]);                    // a quantisation table's 64 divisors (scaled by 8, as the DCT's output is) and their reciprocals, once per encode
void JPEGN_QuantizeNatural(const int arrBlockIn[], const int arrDivisorIn[],
    const float arrRecipIn[], int arrQuotientOut[]); // the scalar quantiser's exact rounded quotients, in NATURAL order (the caller reorders them to zig-zag)
#endif
#if JPEGN_NEON_LOAD
void JPEGN_LoadInteriorBlock(const uint8_t arrPlane[], int iWidth, int iBlockX, int iBlockY,
    int arrBlockOut[]);                      // an 8 x 8 block wholly inside its plane, level-shifted into ints, a row per step; the caller sends edge blocks to the scalar loader
#endif
#if JPEGN_NEON_DOWN
void JPEGN_Downsample2x2(const uint8_t arrFullIn[], int iFullW, int iFullH, uint8_t arrOut[],
    int iOutW, int iOutH);                   // the scalar 2 x 2 reduction's exact rounded averages, eight outputs a step, the edges by the scalar formula with its clamp
#endif

#endif
