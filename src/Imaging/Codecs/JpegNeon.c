/*----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                           */
/* Copyright (c) 2026 B. C. Services                                          */
/*                                                                            */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for  */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.        */
/*----------------------------------------------------------------------------*/
/* JpegNeon.c -- the JPEG encoder's ARM NEON stages.                          */
/*----------------------------------------------------------------------------*/
/* JpegNeon.h says what this path is, how it is switched off, and how its     */
/* output is checked against the scalar code's.  A build that does not        */
/* target NEON, or switches every stage off, compiles this file to nothing.   */
/*                                                                            */
/* THE FORWARD DCT.  JpegCodec.c's Jpeg_ForwardDct is the IJG accurate        */
/* integer transform: a row pass, then a column pass, each the same eight-    */
/* point butterfly with fixed-point multiplies and rounding shifts.  Here the */
/* butterfly is written once over eight VECTORS, each holding four            */
/* independent rows (or columns) in its lanes, so one call transforms four    */
/* at once.  The row pass needs each vector to hold one column position of    */
/* four rows, so the block is transposed in, transformed, transposed back --  */
/* after which each vector holds one row's four columns, the layout the       */
/* column pass wants as loaded.  Every operation is a 32-bit lane operation   */
/* matching the scalar statement it stands for:                               */
/*     a sum or difference         vaddq_s32 / vsubq_s32                      */
/*     a product by a constant     vmulq_n_s32 (and the multiply-accumulate   */
/*                                 forms), the low 32 bits as C's int gives   */
/*     (x + (1 << (n-1))) >> n     vrshrq_n_s32, the rounding shift           */
/*     x * (1 << 2)                vshlq_n_s32                                */
/* and a product by a negated value is taken as a product by the negated      */
/* constant, the same 32-bit result.  So the coefficients are the scalar      */
/* code's to the bit.                                                         */
/*----------------------------------------------------------------------------*/

/* This module's own header, which carries the switches. */
#include "JpegNeon.h"

#if JPEGN_NEON

/* The NEON intrinsics; the imaging library's flag values. */
#include <arm_neon.h>
#include "../ImagingDefs.h"

#if JPEGN_NEON_DCT
/*----------------------------------------------------------------------------*/
/* The transform's constants -- documentation table.  THEY MUST EQUAL         */
/* JpegCodec.c's JPEG_FDCT_* (file-private there, so repeated here); a        */
/* difference would show at once in JPEG_CheckNeon's comparison.              */
/*----------------------------------------------------------------------------*/
#define JPEGN_FDCT_0_298631336 (2446)        // FIX(0.298631336), at 1 << 13
#define JPEGN_FDCT_0_390180644 (3196)        // FIX(0.390180644)
#define JPEGN_FDCT_0_541196100 (4433)        // FIX(0.541196100)
#define JPEGN_FDCT_0_765366865 (6270)        // FIX(0.765366865)
#define JPEGN_FDCT_0_899976223 (7373)        // FIX(0.899976223)
#define JPEGN_FDCT_1_175875602 (9633)        // FIX(1.175875602)
#define JPEGN_FDCT_1_501321110 (12299)       // FIX(1.501321110)
#define JPEGN_FDCT_1_847759065 (15137)       // FIX(1.847759065)
#define JPEGN_FDCT_1_961570560 (16069)       // FIX(1.961570560)
#define JPEGN_FDCT_2_053119869 (16819)       // FIX(2.053119869)
#define JPEGN_FDCT_2_562915447 (20995)       // FIX(2.562915447)
#define JPEGN_FDCT_3_072711026 (25172)       // FIX(3.072711026)
#define JPEGN_FDCT_ROW_SHIFT (11)            // the row pass's rounding shift: CONST_BITS 13 less PASS1_BITS 2 (an immediate, so a literal)
#define JPEGN_FDCT_COLUMN_SHIFT (15)         // the column pass's: CONST_BITS 13 plus PASS1_BITS 2
#define JPEGN_FDCT_PASS1_BITS (2)            // the bits of precision the row pass keeps, taken off again by the column pass

/* The file-private helpers, declared ahead -- documentation table. */
static void Jpegn_Transpose4(const int32x4_t arrIn[], int32x4_t arrOut[]);  // a 4 x 4 block of lanes transposed: out[k] lane r = in[r] lane k
static void Jpegn_Dct1D(int32x4_t arrIo[], int bColumns);                   // the eight-point butterfly over eight vectors, four transforms at once, in place

/*----------------------------------------------------------------------------*/
/* Jpegn_Transpose4:                                                          */
/*                                                                            */
/* Transposes four vectors of four lanes: output vector k holds lane k of     */
/* each input vector in turn.  Two lane-pair swaps (vtrnq_s32) put the        */
/* pairs together, and recombining their halves finishes the turn -- the      */
/* usual ARMv7 way, as it has no single four-way transpose.                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrIn  : four vectors, the rows of the 4 x 4 block.                    */
/*     arrOut : receives four vectors, its columns; must not be arrIn.        */
/*                                                                            */
/* Returns:                                                                   */
/*     void : arrOut is written.                                              */
/*----------------------------------------------------------------------------*/
static void Jpegn_Transpose4(const int32x4_t arrIn[], int32x4_t arrOut[])
{
    int32x4x2_t vPair01;
    int32x4x2_t vPair23;

    /* Rows 0 and 1 interleaved by lane pairs: [a0 b0 a2 b2] and             */
    /* [a1 b1 a3 b3]; rows 2 and 3 the same: [c0 d0 c2 d2], [c1 d1 c3 d3].   */
    vPair01 = vtrnq_s32(arrIn[0], arrIn[1]);
    vPair23 = vtrnq_s32(arrIn[2], arrIn[3]);

    /* The low halves make columns 0 and 1, the high halves 2 and 3. */
    arrOut[0] = vcombine_s32(vget_low_s32(vPair01.val[0]), vget_low_s32(vPair23.val[0]));
    arrOut[1] = vcombine_s32(vget_low_s32(vPair01.val[1]), vget_low_s32(vPair23.val[1]));
    arrOut[2] = vcombine_s32(vget_high_s32(vPair01.val[0]), vget_high_s32(vPair23.val[0]));
    arrOut[3] = vcombine_s32(vget_high_s32(vPair01.val[1]), vget_high_s32(vPair23.val[1]));
}

/*----------------------------------------------------------------------------*/
/* Jpegn_Dct1D:                                                               */
/*                                                                            */
/* The scalar Jpeg_ForwardDct's eight-point butterfly, written over eight     */
/* vectors: vector j holds sample j of four independent rows (or columns),    */
/* and the outputs go back in place, coefficient k in vector k.  The two      */
/* passes differ only at the ends: the row pass keeps two extra bits          */
/* (coefficients 0 and 4 multiplied by 4, the other six rounded by 11), the   */
/* column pass takes them off again (0 and 4 rounded by 2, the other six by   */
/* 15).                                                                       */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrIo    : eight vectors in, the eight coefficients out.               */
/*     bColumns : FALSE for the row pass, TRUE for the column pass.           */
/*                                                                            */
/* Returns:                                                                   */
/*     void : arrIo holds the transformed values.                             */
/*----------------------------------------------------------------------------*/
static void Jpegn_Dct1D(int32x4_t arrIo[], int bColumns)
{
    int32x4_t vTmp0;
    int32x4_t vTmp1;
    int32x4_t vTmp2;
    int32x4_t vTmp3;
    int32x4_t vTmp4;
    int32x4_t vTmp5;
    int32x4_t vTmp6;
    int32x4_t vTmp7;
    int32x4_t vTmp10;
    int32x4_t vTmp11;
    int32x4_t vTmp12;
    int32x4_t vTmp13;
    int32x4_t vZ1;
    int32x4_t vZ2;
    int32x4_t vZ3;
    int32x4_t vZ4;
    int32x4_t vZ5;
    int32x4_t vEven2;
    int32x4_t vEven6;
    int32x4_t vOdd7;
    int32x4_t vOdd5;
    int32x4_t vOdd3;
    int32x4_t vOdd1;

    /* The first butterfly: the sums and differences of mirrored samples. */
    vTmp0 = vaddq_s32(arrIo[0], arrIo[7]);
    vTmp7 = vsubq_s32(arrIo[0], arrIo[7]);
    vTmp1 = vaddq_s32(arrIo[1], arrIo[6]);
    vTmp6 = vsubq_s32(arrIo[1], arrIo[6]);
    vTmp2 = vaddq_s32(arrIo[2], arrIo[5]);
    vTmp5 = vsubq_s32(arrIo[2], arrIo[5]);
    vTmp3 = vaddq_s32(arrIo[3], arrIo[4]);
    vTmp4 = vsubq_s32(arrIo[3], arrIo[4]);

    /* The even half's second butterfly. */
    vTmp10 = vaddq_s32(vTmp0, vTmp3);
    vTmp13 = vsubq_s32(vTmp0, vTmp3);
    vTmp11 = vaddq_s32(vTmp1, vTmp2);
    vTmp12 = vsubq_s32(vTmp1, vTmp2);

    /* Coefficients 2 and 6 before their shift: z1 + t13 * c and z1 - t12 * c. */
    vZ1 = vmulq_n_s32(vaddq_s32(vTmp12, vTmp13), JPEGN_FDCT_0_541196100);
    vEven2 = vmlaq_n_s32(vZ1, vTmp13, JPEGN_FDCT_0_765366865);
    vEven6 = vmlsq_n_s32(vZ1, vTmp12, JPEGN_FDCT_1_847759065);

    /* The odd half: the rotation's sums, then each term's product.  The   */
    /* scalar's (-z) * c is taken as z * (-c), the same 32-bit result.     */
    vZ1 = vaddq_s32(vTmp4, vTmp7);
    vZ2 = vaddq_s32(vTmp5, vTmp6);
    vZ3 = vaddq_s32(vTmp4, vTmp6);
    vZ4 = vaddq_s32(vTmp5, vTmp7);
    vZ5 = vmulq_n_s32(vaddq_s32(vZ3, vZ4), JPEGN_FDCT_1_175875602);
    vTmp4 = vmulq_n_s32(vTmp4, JPEGN_FDCT_0_298631336);
    vTmp5 = vmulq_n_s32(vTmp5, JPEGN_FDCT_2_053119869);
    vTmp6 = vmulq_n_s32(vTmp6, JPEGN_FDCT_3_072711026);
    vTmp7 = vmulq_n_s32(vTmp7, JPEGN_FDCT_1_501321110);
    vZ1 = vmulq_n_s32(vZ1, -JPEGN_FDCT_0_899976223);
    vZ2 = vmulq_n_s32(vZ2, -JPEGN_FDCT_2_562915447);
    vZ3 = vmlaq_n_s32(vZ5, vZ3, -JPEGN_FDCT_1_961570560);
    vZ4 = vmlaq_n_s32(vZ5, vZ4, -JPEGN_FDCT_0_390180644);

    /* Coefficients 7, 5, 3 and 1 before their shift. */
    vOdd7 = vaddq_s32(vaddq_s32(vTmp4, vZ1), vZ3);
    vOdd5 = vaddq_s32(vaddq_s32(vTmp5, vZ2), vZ4);
    vOdd3 = vaddq_s32(vaddq_s32(vTmp6, vZ2), vZ3);
    vOdd1 = vaddq_s32(vaddq_s32(vTmp7, vZ1), vZ4);

    if (!bColumns)
    {   /* The row pass: the even ends kept two bits larger (times 4),   */
        /* the rest rounded by 11 -- the shifts are immediates, so       */
        /* each pass has its own statements.                             */
        arrIo[0] = vshlq_n_s32(vaddq_s32(vTmp10, vTmp11), JPEGN_FDCT_PASS1_BITS);
        arrIo[4] = vshlq_n_s32(vsubq_s32(vTmp10, vTmp11), JPEGN_FDCT_PASS1_BITS);
        arrIo[2] = vrshrq_n_s32(vEven2, JPEGN_FDCT_ROW_SHIFT);
        arrIo[6] = vrshrq_n_s32(vEven6, JPEGN_FDCT_ROW_SHIFT);
        arrIo[7] = vrshrq_n_s32(vOdd7, JPEGN_FDCT_ROW_SHIFT);
        arrIo[5] = vrshrq_n_s32(vOdd5, JPEGN_FDCT_ROW_SHIFT);
        arrIo[3] = vrshrq_n_s32(vOdd3, JPEGN_FDCT_ROW_SHIFT);
        arrIo[1] = vrshrq_n_s32(vOdd1, JPEGN_FDCT_ROW_SHIFT);
    }
    else
    {   /* The column pass: the row pass's two bits rounded off the even   */
        /* ends, the rest rounded by 15.                                   */
        arrIo[0] = vrshrq_n_s32(vaddq_s32(vTmp10, vTmp11), JPEGN_FDCT_PASS1_BITS);
        arrIo[4] = vrshrq_n_s32(vsubq_s32(vTmp10, vTmp11), JPEGN_FDCT_PASS1_BITS);
        arrIo[2] = vrshrq_n_s32(vEven2, JPEGN_FDCT_COLUMN_SHIFT);
        arrIo[6] = vrshrq_n_s32(vEven6, JPEGN_FDCT_COLUMN_SHIFT);
        arrIo[7] = vrshrq_n_s32(vOdd7, JPEGN_FDCT_COLUMN_SHIFT);
        arrIo[5] = vrshrq_n_s32(vOdd5, JPEGN_FDCT_COLUMN_SHIFT);
        arrIo[3] = vrshrq_n_s32(vOdd3, JPEGN_FDCT_COLUMN_SHIFT);
        arrIo[1] = vrshrq_n_s32(vOdd1, JPEGN_FDCT_COLUMN_SHIFT);
    }
}

/*----------------------------------------------------------------------------*/
/* JPEGN_ForwardDct:                                                          */
/*                                                                            */
/* The forward DCT of one 8 x 8 block in place, the scalar Jpeg_ForwardDct's  */
/* exact result (output scaled by 8, as the quantiser expects), four rows or  */
/* columns at a time.                                                         */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrBlockIo : 64 level-shifted samples in, row by row; 64 coefficients  */
/*                  out, in natural order.                                    */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the block holds the coefficients.                               */
/*----------------------------------------------------------------------------*/
void JPEGN_ForwardDct(int arrBlockIo[])
{
    int32x4_t arrLeft[8];
    int32x4_t arrRight[8];
    int32x4_t arrTop[8];
    int32x4_t arrBottom[8];
    int r;

    for (r = 0; r < 8; r++)
    {   /* One row per iteration: its left four samples and its right four. */
        arrLeft[r] = vld1q_s32(&arrBlockIo[r * 8]);
        arrRight[r] = vld1q_s32(&arrBlockIo[(r * 8) + 4]);
    }

    /* Turned so each vector holds one column position of four rows: the   */
    /* top four rows' eight positions, then the bottom four's.             */
    Jpegn_Transpose4(&arrLeft[0], &arrTop[0]);
    Jpegn_Transpose4(&arrRight[0], &arrTop[4]);
    Jpegn_Transpose4(&arrLeft[4], &arrBottom[0]);
    Jpegn_Transpose4(&arrRight[4], &arrBottom[4]);

    /* The row pass, four rows per call. */
    Jpegn_Dct1D(arrTop, FALSE);
    Jpegn_Dct1D(arrBottom, FALSE);

    /* Turned back: each vector holds four columns of one row again, which   */
    /* is what the column pass wants -- vector r is row r.                   */
    Jpegn_Transpose4(&arrTop[0], &arrLeft[0]);
    Jpegn_Transpose4(&arrTop[4], &arrRight[0]);
    Jpegn_Transpose4(&arrBottom[0], &arrLeft[4]);
    Jpegn_Transpose4(&arrBottom[4], &arrRight[4]);

    /* The column pass, four columns per call. */
    Jpegn_Dct1D(arrLeft, TRUE);
    Jpegn_Dct1D(arrRight, TRUE);

    for (r = 0; r < 8; r++)
    {   /* One row of coefficients per iteration, back into the block. */
        vst1q_s32(&arrBlockIo[r * 8], arrLeft[r]);
        vst1q_s32(&arrBlockIo[(r * 8) + 4], arrRight[r]);
    }
}
#endif

#if JPEGN_NEON_COLOR
/*----------------------------------------------------------------------------*/
/* The color conversion's constants -- documentation table.  THEY MUST EQUAL  */
/* JpegCodec.c's JPEG_RGB_FIX_* and JPEG_CHROMA_CENTRE (file-private there,   */
/* so repeated here); a difference would show in JPEG_CheckNeonColor.         */
/*----------------------------------------------------------------------------*/
#define JPEGN_RGB_FIX_BITS (16)                      // the fixed-point scale, 1 << 16 (an immediate shift, so a literal)
#define JPEGN_RGB_FIX_HALF (32768)                   // a half at that scale, for rounding luma
#define JPEGN_RGB_FIX_Y_RED (19595)                  // FIX(0.29900)
#define JPEGN_RGB_FIX_Y_GREEN (38470)                // FIX(0.58700)
#define JPEGN_RGB_FIX_Y_BLUE (7471)                  // FIX(0.11400)
#define JPEGN_RGB_FIX_CB_RED (11059)                 // FIX(0.16874), subtracted
#define JPEGN_RGB_FIX_CB_GREEN (21709)               // FIX(0.33126), subtracted
#define JPEGN_RGB_FIX_HALF_SHARE (32768)             // FIX(0.50000): blue's share of Cb, red's of Cr
#define JPEGN_RGB_FIX_CR_GREEN (27439)               // FIX(0.41869), subtracted
#define JPEGN_RGB_FIX_CR_BLUE (5329)                 // FIX(0.08131), subtracted
#define JPEGN_CHROMA_BIAS ((128 << 16) + 32768 - 1)  // the chroma centre at the fixed-point scale plus just under a half: the scalar's iChromaBias
#define JPEGN_RGB_LANES (8)                          // pixels converted per NEON step: one vld3_u8's worth

/* The file-private helpers, declared ahead -- documentation table. */
static uint16x4_t Jpegn_LumaHalf(uint16x4_t vRed, uint16x4_t vGreen, uint16x4_t vBlue);    // four pixels' luma, in 16-bit lanes
static uint16x4_t Jpegn_ChromaHalf(uint16x4_t vShare, uint16x4_t vFirst, uint16x4_t vSecond,
    int bRed);                                                                               // four pixels' Cb (bRed FALSE) or Cr (TRUE), in 16-bit lanes

/*----------------------------------------------------------------------------*/
/* Jpegn_LumaHalf:                                                            */
/*                                                                            */
/* Four pixels' luma: the three weighted samples summed with a half and the   */
/* scale shifted off, exactly the scalar's sum.  The products are taken in    */
/* 32-bit lanes (vmull / vmlal), where the largest sum, 65535 x 255 plus the  */
/* half, fits with room to spare, and every value is positive, so the         */
/* unsigned lanes give the scalar's signed result.                            */
/*                                                                            */
/* Arguments:                                                                 */
/*     vRed, vGreen, vBlue : four pixels' samples, widened to 16 bits.        */
/*                                                                            */
/* Returns:                                                                   */
/*     uint16x4_t : the four lumas, 0 to 255.                                 */
/*----------------------------------------------------------------------------*/
static uint16x4_t Jpegn_LumaHalf(uint16x4_t vRed, uint16x4_t vGreen, uint16x4_t vBlue)
{
    uint32x4_t vSum;

    /* The weighted sum, and the half added for rounding. */
    vSum = vmull_n_u16(vRed, JPEGN_RGB_FIX_Y_RED);
    vSum = vmlal_n_u16(vSum, vGreen, JPEGN_RGB_FIX_Y_GREEN);
    vSum = vmlal_n_u16(vSum, vBlue, JPEGN_RGB_FIX_Y_BLUE);
    vSum = vaddq_u32(vSum, vdupq_n_u32(JPEGN_RGB_FIX_HALF));

    /* The scale shifted off and narrowed: the four lumas, 0 to 255. */
    return(vshrn_n_u32(vSum, JPEGN_RGB_FIX_BITS));
}

/*----------------------------------------------------------------------------*/
/* Jpegn_ChromaHalf:                                                          */
/*                                                                            */
/* Four pixels' Cb or Cr: half of one sample, less shares of the other two,   */
/* plus the bias, the scale shifted off.  WHY UNSIGNED LANES ARE EXACT: the   */
/* bias is added FIRST and the halved sample next, and even with that sample  */
/* zero and the other two at 255 the running value never drops below 65535    */
/* (the bias, 8 421 375, less 8 355 840) -- so no lane wraps, and the result  */
/* is the scalar's signed one.                                                */
/*                                                                            */
/* Arguments:                                                                 */
/*     vShare  : the sample taken at one half -- blue for Cb, red for Cr.     */
/*     vFirst  : red for Cb, green for Cr.                                    */
/*     vSecond : green for Cb, blue for Cr.                                   */
/*     bRed    : FALSE for Cb's weights, TRUE for Cr's.                       */
/*                                                                            */
/* Returns:                                                                   */
/*     uint16x4_t : the four chroma values, 0 to 255.                         */
/*----------------------------------------------------------------------------*/
static uint16x4_t Jpegn_ChromaHalf(uint16x4_t vShare, uint16x4_t vFirst, uint16x4_t vSecond,
    int bRed)
{
    uint32x4_t vSum;

    /* The bias, then the halved sample: the order that keeps every lane up. */
    vSum = vdupq_n_u32(JPEGN_CHROMA_BIAS);
    vSum = vmlal_n_u16(vSum, vShare, JPEGN_RGB_FIX_HALF_SHARE);

    if (!bRed)
    {   /* Cb: red's and green's shares taken off. */
        vSum = vmlsl_n_u16(vSum, vFirst, JPEGN_RGB_FIX_CB_RED);
        vSum = vmlsl_n_u16(vSum, vSecond, JPEGN_RGB_FIX_CB_GREEN);
    }
    else
    {   /* Cr: green's and blue's shares taken off. */
        vSum = vmlsl_n_u16(vSum, vFirst, JPEGN_RGB_FIX_CR_GREEN);
        vSum = vmlsl_n_u16(vSum, vSecond, JPEGN_RGB_FIX_CR_BLUE);
    }

    /* The scale shifted off and narrowed. */
    return(vshrn_n_u32(vSum, JPEGN_RGB_FIX_BITS));
}

/*----------------------------------------------------------------------------*/
/* JPEGN_BuildYCbCrPlanes:                                                    */
/*                                                                            */
/* Converts interleaved RGB into the three full planes, the scalar            */
/* Jpeg_BuildYCbCrPlanes's exact values (JpegCodec.c; JpegFast.c's            */
/* Jpegf_ColorRows has the same formulas): eight pixels a step, loaded        */
/* already split into their channels (vld3_u8), each channel widened and      */
/* converted four lanes at a time; a count not a multiple of eight finishes   */
/* one pixel at a time with the scalar formulas.                              */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufRgb  : the pixels, R G B interleaved.  Its count is the PIXELS,    */
/*                not the bytes (three times as many).                        */
/*     arrYOut  : receives one luma sample a pixel.                           */
/*     arrCbOut : receives one Cb sample a pixel.                             */
/*     arrCrOut : receives one Cr sample a pixel.                             */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the three planes are written.                                   */
/*----------------------------------------------------------------------------*/
void JPEGN_BuildYCbCrPlanes(IMG_strctBytes mbufRgb, uint8_t arrYOut[],
    uint8_t arrCbOut[], uint8_t arrCrOut[])
{
    uint8_t *pRgb;
    int iCount;
    uint8x8x3_t vRgb;
    uint16x8_t vRed;
    uint16x8_t vGreen;
    uint16x8_t vBlue;
    uint16x4_t vLow;
    uint16x4_t vHigh;
    int iRed;
    int iGreen;
    int iBlue;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pRgb = mbufRgb.IMGBY_pData;
    iCount = mbufRgb.IMGBY_iCount;

    for (i = 0; i + JPEGN_RGB_LANES <= iCount; i = i + JPEGN_RGB_LANES)
    {   /* Eight pixels per iteration: split into channels, each widened. */
        vRgb = vld3_u8(pRgb + (i * 3));
        vRed = vmovl_u8(vRgb.val[0]);
        vGreen = vmovl_u8(vRgb.val[1]);
        vBlue = vmovl_u8(vRgb.val[2]);

        /* Luma: the low four pixels and the high four, rejoined as bytes. */
        vLow = Jpegn_LumaHalf(vget_low_u16(vRed), vget_low_u16(vGreen), vget_low_u16(vBlue));
        vHigh = Jpegn_LumaHalf(vget_high_u16(vRed), vget_high_u16(vGreen), vget_high_u16(vBlue));
        vst1_u8(arrYOut + i, vmovn_u16(vcombine_u16(vLow, vHigh)));

        /* Cb: blue halved, red's and green's shares off. */
        vLow = Jpegn_ChromaHalf(vget_low_u16(vBlue), vget_low_u16(vRed), vget_low_u16(vGreen), FALSE);
        vHigh = Jpegn_ChromaHalf(vget_high_u16(vBlue), vget_high_u16(vRed), vget_high_u16(vGreen), FALSE);
        vst1_u8(arrCbOut + i, vmovn_u16(vcombine_u16(vLow, vHigh)));

        /* Cr: red halved, green's and blue's shares off. */
        vLow = Jpegn_ChromaHalf(vget_low_u16(vRed), vget_low_u16(vGreen), vget_low_u16(vBlue), TRUE);
        vHigh = Jpegn_ChromaHalf(vget_high_u16(vRed), vget_high_u16(vGreen), vget_high_u16(vBlue), TRUE);
        vst1_u8(arrCrOut + i, vmovn_u16(vcombine_u16(vLow, vHigh)));
    }

    for (; i < iCount; i++)
    {   /* The tail, one pixel per iteration, by the scalar formulas. */
        iRed = pRgb[i * 3];
        iGreen = pRgb[(i * 3) + 1];
        iBlue = pRgb[(i * 3) + 2];
        arrYOut[i] = (uint8_t)(((JPEGN_RGB_FIX_Y_RED * iRed) + (JPEGN_RGB_FIX_Y_GREEN * iGreen)
                               + (JPEGN_RGB_FIX_Y_BLUE * iBlue) + JPEGN_RGB_FIX_HALF) >> JPEGN_RGB_FIX_BITS);
        arrCbOut[i] = (uint8_t)(((JPEGN_RGB_FIX_HALF_SHARE * iBlue) - (JPEGN_RGB_FIX_CB_RED * iRed)
                                - (JPEGN_RGB_FIX_CB_GREEN * iGreen) + JPEGN_CHROMA_BIAS) >> JPEGN_RGB_FIX_BITS);
        arrCrOut[i] = (uint8_t)(((JPEGN_RGB_FIX_HALF_SHARE * iRed) - (JPEGN_RGB_FIX_CR_GREEN * iGreen)
                                - (JPEGN_RGB_FIX_CR_BLUE * iBlue) + JPEGN_CHROMA_BIAS) >> JPEGN_RGB_FIX_BITS);
    }
}
#endif

#if JPEGN_NEON_QUANT
/*----------------------------------------------------------------------------*/
/* The quantiser's constants -- documentation table.                          */
/*----------------------------------------------------------------------------*/
#define JPEGN_QUANT_SCALE_SHIFT (3)          // the divisor's scale, 1 << 3 = 8: MUST EQUAL JpegCodec.c's JPEG_FDCT_SCALE_OUT, the DCT's output scale
#define JPEGN_QUANT_COEFFICIENTS (64)        // the coefficients of one 8 x 8 block

/*----------------------------------------------------------------------------*/
/* JPEGN_PrepareQuant:                                                        */
/*                                                                            */
/* Makes, once per encode, what JPEGN_QuantizeNatural divides by: each of a   */
/* quantisation table's 64 entries scaled by 8 (the DCT's output scale, as    */
/* the scalar quantiser scales it), and that divisor's reciprocal as a float  */
/* -- 64 divides here so that no block needs one.                             */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrQuantIn    : the quality-scaled table, natural order, 1 to 255.     */
/*     arrDivisorOut : receives the 64 scaled divisors.                       */
/*     arrRecipOut   : receives their 64 reciprocals.                         */
/*                                                                            */
/* Returns:                                                                   */
/*     void : both arrays are written.                                        */
/*----------------------------------------------------------------------------*/
void JPEGN_PrepareQuant(const int arrQuantIn[], int arrDivisorOut[], float arrRecipOut[])
{
    int i;

    for (i = 0; i < JPEGN_QUANT_COEFFICIENTS; i++)
    {   /* One table entry per iteration: its divisor and its reciprocal. */
        arrDivisorOut[i] = arrQuantIn[i] << JPEGN_QUANT_SCALE_SHIFT;
        arrRecipOut[i] = 1.0f / (float)arrDivisorOut[i];
    }
}

/*----------------------------------------------------------------------------*/
/* JPEGN_QuantizeNatural:                                                     */
/*                                                                            */
/* The scalar quantiser's exact results, four coefficients at a time, left in */
/* natural order: each value's magnitude plus half its divisor, divided down, */
/* the sign put back -- rounding half away from zero.                         */
/*                                                                            */
/* WHY THE DIVIDE IS EXACT WITHOUT A DIVIDE.  NEON has no integer divide, so  */
/* the quotient is first estimated by a float multiply by the reciprocal and  */
/* truncated.  The dividend is below 2^17 (the DCT's largest output, 65 536,  */
/* plus half the largest divisor) and so is exact as a float, and the two     */
/* roundings in the estimate move it by far less than one, so the estimate is */
/* the true quotient or one either side of it.  The remainder n - q x d then  */
/* says which, in exact integers: below zero means one too many, d or more    */
/* one too few, and each lane is corrected by its own comparison mask.        */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrBlockIn     : 64 coefficients, natural order, scaled by 8.          */
/*     arrDivisorIn   : JPEGN_PrepareQuant's divisors for this table.         */
/*     arrRecipIn     : and their reciprocals.                                */
/*     arrQuotientOut : receives the 64 rounded quotients, natural order.     */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the quotients are written.                                      */
/*----------------------------------------------------------------------------*/
void JPEGN_QuantizeNatural(const int arrBlockIn[], const int arrDivisorIn[],
    const float arrRecipIn[], int arrQuotientOut[])
{
    int32x4_t vValue;
    int32x4_t vSign;
    int32x4_t vDivisor;
    int32x4_t vDividend;
    int32x4_t vQuotient;
    int32x4_t vRemainder;
    int k;

    for (k = 0; k < JPEGN_QUANT_COEFFICIENTS; k = k + 4)
    {   /* Four coefficients per iteration. */

        /* The values, their signs (all ones for a negative, else zero) and   */
        /* the dividend: the magnitude plus half the divisor.                 */
        vValue = vld1q_s32(&arrBlockIn[k]);
        vSign = vshrq_n_s32(vValue, 31);
        vDivisor = vld1q_s32(&arrDivisorIn[k]);
        vDividend = vaddq_s32(vabsq_s32(vValue), vshrq_n_s32(vDivisor, 1));

        /* The estimate: the dividend times the reciprocal, truncated. */
        vQuotient = vcvtq_s32_f32(vmulq_f32(vcvtq_f32_s32(vDividend), vld1q_f32(&arrRecipIn[k])));

        /* The exact correction: a remainder below zero takes one off (the   */
        /* mask is -1 there), one of d or more adds one.                     */
        vRemainder = vmlsq_s32(vDividend, vQuotient, vDivisor);
        vQuotient = vaddq_s32(vQuotient, vreinterpretq_s32_u32(vcltq_s32(vRemainder, vdupq_n_s32(0))));
        vQuotient = vsubq_s32(vQuotient, vreinterpretq_s32_u32(vcgeq_s32(vRemainder, vDivisor)));

        /* The sign put back -- (q ^ s) - s negates where s is all ones --   */
        /* and the four stored.                                              */
        vst1q_s32(&arrQuotientOut[k], vsubq_s32(veorq_s32(vQuotient, vSign), vSign));
    }
}
#endif

#if JPEGN_NEON_LOAD
/*----------------------------------------------------------------------------*/
/* The block load's constants -- documentation table.                         */
/*----------------------------------------------------------------------------*/
#define JPEGN_LEVEL_SHIFT (128)              // subtracted from each sample to centre it on zero: MUST EQUAL JpegCodec.c's JPEG_LEVEL_SHIFT

/*----------------------------------------------------------------------------*/
/* JPEGN_LoadInteriorBlock:                                                   */
/*                                                                            */
/* Loads one 8 x 8 block that lies wholly inside its plane -- so no sample    */
/* needs the scalar loader's clamp to the last row or column -- into 64 ints, */
/* each sample less the level shift, exactly the scalar values.  A row is     */
/* one eight-byte load, widened to sixteen bits, shifted (a byte less 128     */
/* fits sixteen bits signed), widened again and stored as eight ints.  The    */
/* caller decides which blocks are interior; an edge block goes to the        */
/* scalar loader, whose clamp it needs.                                       */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrPlane    : the plane, iWidth samples a row.                         */
/*     iWidth      : the plane's width (its row stride).                      */
/*     iBlockX     : the block's column, in blocks.                           */
/*     iBlockY     : its row, in blocks.                                      */
/*     arrBlockOut : receives the 64 level-shifted samples, row by row.       */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the block is written.                                           */
/*----------------------------------------------------------------------------*/
void JPEGN_LoadInteriorBlock(const uint8_t arrPlane[], int iWidth, int iBlockX, int iBlockY,
    int arrBlockOut[])
{
    const uint8_t *pRow;
    int16x8_t vShifted;
    int y;

    for (y = 0; y < 8; y++)
    {   /* One block row per iteration: eight samples loaded, shifted, stored. */
        pRow = arrPlane + ((((iBlockY * 8) + y) * iWidth) + (iBlockX * 8));
        vShifted = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vld1_u8(pRow))), vdupq_n_s16(JPEGN_LEVEL_SHIFT));
        vst1q_s32(&arrBlockOut[y * 8], vmovl_s16(vget_low_s16(vShifted)));
        vst1q_s32(&arrBlockOut[(y * 8) + 4], vmovl_s16(vget_high_s16(vShifted)));
    }
}
#endif

#if JPEGN_NEON_DOWN
/*----------------------------------------------------------------------------*/
/* The reduction's constants -- documentation table.                          */
/*----------------------------------------------------------------------------*/
#define JPEGN_DOWN_STEP (8)                  // outputs per NEON step: one 16-sample load of each of two rows
#define JPEGN_DOWN_SHIFT (2)                 // the group's four samples averaged: rounded and shifted by 2 (an immediate, so a literal)

/*-----------------------------------------------------------------------------*/
/* JPEGN_Downsample2x2:                                                        */
/*                                                                             */
/* Halves a plane both ways -- the 4:2:0 chroma reduction -- with the scalar   */
/* Jpeg_DownsamplePlane's exact values (JpegCodec.c; JpegFast.c's              */
/* Jpegf_Downsample2x2 has the same formula): each output the sum of its 2 x 2 */
/* group plus 2, divided by 4.  Where a whole group of sixteen source columns  */
/* on two real rows is there, eight outputs are made at once: each row's       */
/* sixteen samples pairwise-added into eight 16-bit sums (vpaddlq_u8), the     */
/* two rows' sums added, and the rounding narrow (vrshrn_n_u16 by 2) gives     */
/* (sum + 2) >> 2 -- for a sum that is never negative, the scalar division.    */
/* The rest -- a last odd column, an odd last row -- is done one output at a   */
/* time by the scalar formula with its clamp to the last real sample.          */
/*                                                                             */
/* Arguments:                                                                  */
/*     arrFullIn : the full plane, iFullW samples a row.                       */
/*     iFullW    : its width.                                                  */
/*     iFullH    : its height.                                                 */
/*     arrOut    : receives the reduced plane, iOutW samples a row.            */
/*     iOutW     : the reduced width, the full one halved and rounded up.      */
/*     iOutH     : the reduced height, likewise.                               */
/*                                                                             */
/* Returns:                                                                    */
/*     void : the reduced plane is written.                                    */
/*-----------------------------------------------------------------------------*/
void JPEGN_Downsample2x2(const uint8_t arrFullIn[], int iFullW, int iFullH, uint8_t arrOut[],
    int iOutW, int iOutH)
{
    const uint8_t *pTop;
    const uint8_t *pBottom;
    uint16x8_t vSum;
    int iTopY;
    int iBottomY;
    int iLeftX;
    int iRightX;
    int iSum;
    int x;
    int y;

    for (y = 0; y < iOutH; y++)
    {   /* One output row per iteration: its two source rows, the second   */
        /* clamped to the last real row as the scalar loop clamps it.      */
        iTopY = y * 2;
        iBottomY = iTopY + 1;

        if (iBottomY >= iFullH)
        {   /* An odd last row: its pair is itself. */
            iBottomY = iFullH - 1;
        }

        /* The pair's two source rows; the outputs start at the left. */
        pTop = arrFullIn + (iTopY * iFullW);
        pBottom = arrFullIn + (iBottomY * iFullW);
        x = 0;

        while (((x + JPEGN_DOWN_STEP) * 2) <= iFullW)
        {   /* Eight outputs per iteration, from sixteen real columns of each row. */
            vSum = vaddq_u16(vpaddlq_u8(vld1q_u8(pTop + (x * 2))), vpaddlq_u8(vld1q_u8(pBottom + (x * 2))));
            vst1_u8(arrOut + (y * iOutW) + x, vrshrn_n_u16(vSum, JPEGN_DOWN_SHIFT));
            x = x + JPEGN_DOWN_STEP;
        }

        for (; x < iOutW; x++)
        {   /* The row's rest, one output per iteration: the scalar formula,   */
            /* the right column clamped to the last real one.                  */
            iLeftX = x * 2;
            iRightX = iLeftX + 1;

            if (iRightX >= iFullW)
            {   /* An odd last column: its pair is itself. */
                iRightX = iFullW - 1;
            }

            /* The group's four summed, then the rounded divide by four. */
            iSum = pTop[iLeftX] + pTop[iRightX] + pBottom[iLeftX] + pBottom[iRightX];
            arrOut[(y * iOutW) + x] = (uint8_t)((iSum + 2) / 4);
        }
    }
}
#endif

#else

/* Strict C requires a translation unit that is not empty.  This type emits   */
/* neither code nor data where no NEON stage is built.                        */
typedef int Jpegn_intDisabledUnit;

#endif
