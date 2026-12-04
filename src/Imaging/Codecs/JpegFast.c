/*----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                           */
/* Copyright (c) 2026 B. C. Services                                          */
/*                                                                            */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for  */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.        */
/*----------------------------------------------------------------------------*/
/* JpegFast.c -- the screen camera's fast JPEG encoder: changed rows only.    */
/*----------------------------------------------------------------------------*/
/* JpegFast.h says what this encoder is for, how it is fast and what each     */
/* choice gives up, and how its NEON stages are switched off.                 */
/*                                                                            */
/* THE FILE IT WRITES.  SOI; a JFIF APP0; one DQT with the luma and chroma    */
/* tables; SOF0 (baseline, 8-bit, three components, luma sampled 2 x 2 and    */
/* chroma 1 x 1 -- 4:2:0); one DHT with the four standard tables of ITU-T     */
/* T.81 Annex K; DRI with the restart interval set to one row of MCUs; SOS;   */
/* then each MCU row's entropy-coded bytes, each but the last followed by a   */
/* restart marker RSTn (n counting 0..7 and round again); EOI.  Every row's   */
/* bytes start with the DC predictors at zero and end padded to a whole byte  */
/* with one bits, as T.81 requires before a marker, so a row's bytes depend   */
/* only on that row's pixels: the last frame's bytes for an unchanged row are */
/* this frame's too, and are copied rather than made again.                   */
/*                                                                            */
/* EACH STAGE OVER A WHOLE ROW.  A changed row is taken through the stages    */
/* one at a time over all of its blocks -- color, reduction, load, DCT,       */
/* quantiser, entropy coding -- rather than one block through every stage.    */
/* A row of a screen about 530 pixels wide is about two hundred blocks of     */
/* 128 bytes (six a 16-pixel MCU), which stays in the first level cache       */
/* between stages, and it lets a DEBUG build time each stage over             */
/* the whole row with two clock reads (DebugTiming.h says why that matters).  */
/*----------------------------------------------------------------------------*/

/* The standard library: text for the reasons, memory copies. */
#include <stdio.h>
#include <string.h>

/* The imaging library's flag values; the main encoder's header for the        */
/* marker codes, the quality range, the Annex K tables and the per-block       */
/* output bound; JpegNeon.c's color conversion and reduction where the build   */
/* has them; and this module's own header.                                     */
#include "../ImagingDefs.h"
#include "JpegCodec.h"
#include "JpegNeon.h"
#include "JpegFast.h"

/* The NEON intrinsics, where any vector stage of this file is built. */
#if JPEGF_NEON_LOAD || JPEGF_NEON_DCT || JPEGF_NEON_QUANT
#include <arm_neon.h>
#endif

/* DEBUG builds only: the stage timing, which the screen helper's --timing   */
/* turns on.                                                                 */
#if defined(DEBUG) && DEBUG
#include "../../Util/DebugTiming.h"
#endif

/*----------------------------------------------------------------------------*/
/* The encoder's constants -- documentation table.                            */
/*----------------------------------------------------------------------------*/
#define JPEGF_LEVEL_SHIFT (128)              // subtracted from every 8-bit sample before the DCT (T.81 A.3.1), so samples are -128..127
#define JPEGF_DCT_GAIN (8)                   // the fast DCT's output is 8 times the true DCT's (and further by the AAN scales), folded into the divisors
#define JPEGF_AAN_SCALE_ONE (16384)          // the AAN scale table's 1.0: JPEGF_ARRAANSCALE's entries are scales times this
#define JPEGF_Q15_ONE (32768)                // 1.0 in the Q15 fixed point the DCT's multiplies use
#define JPEGF_Q15_BIAS (0x40000000)          // 2^30, added before the Q15 shift so the shifted value is never negative (Jpegf_MulQ15)
#define JPEGF_Q15_0_382683433 (12540)        // 0.382683433 in Q15 (cos(3 pi / 8))
#define JPEGF_Q15_0_541196100 (17734)        // 0.541196100 in Q15 (cos(pi/8) - cos(3 pi/8))
#define JPEGF_Q15_0_707106781 (23170)        // 0.707106781 in Q15 (cos(pi / 4))
#define JPEGF_Q15_0_306562965 (10045)        // 0.306562965 in Q15: 1.306562965 (cos(pi/8) + cos(3 pi/8)) less one, the one added separately
#define JPEGF_RGB_BITS (16)                  // the color conversion's fixed-point scale, 1 << 16 (IJG jccolor.c, as JpegCodec.c)
#define JPEGF_RGB_HALF (32768)               // a half at that scale, for rounding
#define JPEGF_RGB_Y_RED (19595)              // FIX(0.29900): red's share of luma
#define JPEGF_RGB_Y_GREEN (38470)            // FIX(0.58700): green's
#define JPEGF_RGB_Y_BLUE (7471)              // FIX(0.11400): blue's
#define JPEGF_RGB_CB_RED (11059)             // FIX(0.16874), subtracted from Cb
#define JPEGF_RGB_CB_GREEN (21709)           // FIX(0.33126), subtracted from Cb
#define JPEGF_RGB_HALF_SHARE (32768)         // FIX(0.50000): blue's share of Cb, red's of Cr
#define JPEGF_RGB_CR_GREEN (27439)           // FIX(0.41869), subtracted from Cr
#define JPEGF_RGB_CR_BLUE (5329)             // FIX(0.08131), subtracted from Cr
#define JPEGF_CHROMA_CENTRE (128)            // the chroma planes' zero point (T.81's level shift, carried in the value)
#define JPEGF_DC_MAX (2047)                  // the largest DC difference a baseline file can code (an 11-bit size); a larger one is clamped
#define JPEGF_AC_MAX (1023)                  // the largest AC coefficient a baseline file can code (a 10-bit size); a larger one is clamped
#define JPEGF_ZRL (0xF0)                     // the AC symbol for a run of sixteen zeros
#define JPEGF_EOB (0x00)                     // the AC symbol that ends a block's coefficients early
#define JPEGF_MARKER_BYTES (2)               // a restart marker's or EOI's bytes: 0xFF and the code
#define JPEGF_ROW_TAIL_BOUND (4)             // a row's end at most: one padding byte, its stuffed zero, and the restart marker's two bytes
#define JPEGF_JFIF_LENGTH (16)               // the JFIF APP0 segment's length field
#define JPEGF_SOF_LENGTH (17)                // SOF0's length field for three components
#define JPEGF_DRI_LENGTH (4)                 // DRI's length field
#define JPEGF_SOS_LENGTH (12)                // SOS's length field for three components
#define JPEGF_MARKER_APP0 (0xE0)             // the JFIF application segment's marker code
#define JPEGF_LUMA_SAMPLING (0x22)           // luma's sampling factors in SOF0: 2 across, 2 down
#define JPEGF_CHROMA_SAMPLING (0x11)         // each chroma component's: 1 across, 1 down
#define JPEGF_DEBRUIJN32 (0x077CB531U)       // the de Bruijn multiplier that maps a word's lowest set bit to a unique 5-bit index (Jpegf_LowestBit)
#define JPEGF_CHECK_BLOCKS (20000)           // the pseudo-random blocks JPEGF_CheckNeon compares, per quality
#define JPEGF_CHECK_SEED (0x2545F491U)       // its generator's starting state: any fixed value, so a failure repeats

/*----------------------------------------------------------------------------*/
/* JPEGF_ARRNATURAL -- documentation table: the coefficient read for each     */
/* zig-zag position, as its natural (row * 8 + column) index (T.81 Figure     */
/* A.6).  The quantiser writes position k from natural index [k], so its      */
/* output is in the order the entropy coder walks.                            */
/*----------------------------------------------------------------------------*/
static const uint8_t JPEGF_ARRNATURAL[JPEGF_BLOCK_SAMPLES] =
{
     0,  1,  8, 16,  9,  2,  3, 10,          // zig-zag 0..7: DC, then the first diagonals
    17, 24, 32, 25, 18, 11,  4,  5,          // 8..15
    12, 19, 26, 33, 40, 48, 41, 34,          // 16..23
    27, 20, 13,  6,  7, 14, 21, 28,          // 24..31
    35, 42, 49, 56, 57, 50, 43, 36,          // 32..39
    29, 22, 15, 23, 30, 37, 44, 51,          // 40..47
    58, 59, 52, 45, 38, 31, 39, 46,          // 48..55
    53, 60, 61, 54, 47, 55, 62, 63           // 56..63: the highest frequencies last
};

/*----------------------------------------------------------------------------*/
/* JPEGF_ARRAANSCALE -- documentation table: the AAN transform's scale for    */
/* each natural coefficient, times JPEGF_AAN_SCALE_ONE (IJG jcdctmgr.c's      */
/* aanscales).  Entry [u * 8 + v] is s(u) * s(v), where s(0) = 1 and s(k) =   */
/* cos(k pi / 16) * sqrt(2): the fast DCT leaves each coefficient multiplied  */
/* by it, and the quantiser's divisor takes it back out.                      */
/*----------------------------------------------------------------------------*/
static const uint16_t JPEGF_ARRAANSCALE[JPEGF_BLOCK_SAMPLES] =
{
    16384, 22725, 21407, 19266, 16384, 12873,  8867,  4520,   // u = 0
    22725, 31521, 29692, 26722, 22725, 17855, 12299,  6270,   // u = 1
    21407, 29692, 27969, 25172, 21407, 16819, 11585,  5906,   // u = 2
    19266, 26722, 25172, 22654, 19266, 15137, 10426,  5315,   // u = 3
    16384, 22725, 21407, 19266, 16384, 12873,  8867,  4520,   // u = 4
    12873, 17855, 16819, 15137, 12873, 10114,  6967,  3552,   // u = 5
     8867, 12299, 11585, 10426,  8867,  6967,  4799,  2446,   // u = 6
     4520,  6270,  5906,  5315,  4520,  3552,  2446,  1247    // u = 7
};

/*----------------------------------------------------------------------------*/
/* JPEGF_ARRDEBRUIJN -- documentation table: the bit position for each index  */
/* the de Bruijn product of a word's lowest set bit gives (Jpegf_LowestBit).  */
/*----------------------------------------------------------------------------*/
static const uint8_t JPEGF_ARRDEBRUIJN[32] =
{
     0,  1, 28,  2, 29, 14, 24,  3,          // indices 0..7
    30, 22, 20, 15, 25, 17,  4,  8,          // 8..15
    31, 27, 13, 23, 21, 19, 16,  7,          // 16..23
    26, 12, 18,  6, 11,  5, 10,  9           // 24..31
};

#if JPEGF_NEON_QUANT
/*----------------------------------------------------------------------------*/
/* JPEGF_ARRBITWEIGHT -- documentation table: lane j's bit, 1 << j, which the */
/* vector quantiser ANDs with each group of eight "not zero" bytes before     */
/* summing them into one mask byte.                                           */
/*----------------------------------------------------------------------------*/
static const uint8_t JPEGF_ARRBITWEIGHT[8] =
{
    1, 2, 4, 8, 16, 32, 64, 128              // lanes 0..7
};
#endif

/*----------------------------------------------------------------------------*/
/* Jpegf_strctBits:                                                           */
/* The entropy coder's bit writer: whole bytes go straight to the output as   */
/* soon as eight bits are waiting, an 0xFF followed by its stuffed zero.  The */
/* caller has checked the room for a block's worst case before coding it, so  */
/* no write here checks.                                                      */
/*----------------------------------------------------------------------------*/
typedef struct Jpegf_strctBits
{
    uint32_t Jpegf_uAccumulator;             // the bits not yet written, the newest in the low end; only the low Jpegf_iCount are meaningful
    int Jpegf_iCount;                        // how many bits are waiting: 0..7 between calls
    uint8_t *Jpegf_pOut;                     // where the next byte goes
} Jpegf_strctBits;

/* The file-private helpers, declared ahead -- documentation table. */
static void Jpegf_SetReason(char sReason[], int iReasonSize, const char *sText);  // a refusal's text, cut to the caller's buffer
#if !JPEGF_NEON_DCT || (defined(DEBUG) && DEBUG)
static int Jpegf_MulQ15(int iValue, int iConst);                                  // floor(iValue * iConst / 32768): the DCT's multiply, as NEON's vqdmulh computes it (built with the scalar DCT that uses it)
#endif
static void Jpegf_BuildHuffman(const uint8_t arrBits[], const uint8_t arrVals[], int iVals,
    uint16_t arrCodeOut[], uint8_t arrSizeOut[]);                                 // a table's codes and lengths per symbol, from its counts and symbols
static void Jpegf_PutBits(Jpegf_strctBits *pBits, uint32_t uValue, int iCount);   // iCount bits written, whole bytes out with 0xFF stuffing
static void Jpegf_PadRow(Jpegf_strctBits *pBits);                                 // the row's last partial byte filled with one bits and written
static int Jpegf_LowestBit(uint32_t uWord);                                       // the position of a non-zero word's lowest set bit
static int Jpegf_WriteHeader(const JPEGF_strctTables *pTables, int iWidth, int iHeight, int iMcuAcross,
    IMG_strctBytes mbufOut);                                                // every marker segment up to the scan's data; its length, 0 if it will not fit
#if !JPEGN_NEON_COLOR
static void Jpegf_ColorRows(IMG_strctBytes mbufRgb, uint8_t arrYOut[], uint8_t arrCbOut[],
    uint8_t arrCrOut[]);                                                          // RGB pixels to the three planes, the scalar fixed-point formulas (JpegNeon.c's vector one where built)
#endif
#if !JPEGN_NEON_DOWN
static void Jpegf_Downsample2x2(const uint8_t arrFullIn[], int iFullW, int iFullH, uint8_t arrOut[],
    int iOutW, int iOutH);                                                        // a chroma plane's rows reduced 2 x 2, rounded, the edges clamped (JpegNeon.c's vector one where built)
#endif
static void Jpegf_LoadBlock(const uint8_t arrPlane[], int iWidth, int iHeight, int iBlockX, int iBlockY,
    int16_t arrBlockOut[]);                                                       // one 8 x 8 block, level-shifted, the plane's edge repeated past it
#if !JPEGF_NEON_DCT || (defined(DEBUG) && DEBUG)
static void Jpegf_Pass8(int16_t *p0, int16_t *p1, int16_t *p2, int16_t *p3, int16_t *p4, int16_t *p5,
    int16_t *p6, int16_t *p7);                                                    // one eight-point AAN pass over eight values, in place (built where the vector DCT is not, or for the DEBUG self-check)
static void Jpegf_ForwardDct(int16_t arrBlockIo[]);                               // the fast DCT, columns then rows, in place, the scalar way (likewise)
#endif
#if !JPEGF_NEON_QUANT || (defined(DEBUG) && DEBUG)
static void Jpegf_Quantize(const int16_t arrBlockIn[], const float arrRecipIn[], int16_t arrZigzagOut[],
    uint32_t *puMaskLow, uint32_t *puMaskHigh);                                   // quotients by reciprocal, reordered to zig-zag, the non-zero mask made (built where the vector quantiser is not, or for the DEBUG self-check)
#endif
static void Jpegf_CodeBlock(Jpegf_strctBits *pBits, const int16_t arrZigzag[], uint32_t uMaskLow,
    uint32_t uMaskHigh, int *piPredIo, const JPEGF_strctTables *pTables, int iTable); // one block's Huffman codes
#if JPEGF_NEON_LOAD
static void Jpegf_LoadBlockNeon(const uint8_t arrPlane[], int iWidth, int iBlockX, int iBlockY,
    int16_t arrBlockOut[]);                                                       // an interior block, a row of eight samples a step
#endif
#if JPEGF_NEON_DCT
static void Jpegf_Transpose8(int16x8_t arrIo[]);                                  // eight vectors of eight lanes transposed in place
static void Jpegf_Pass8Neon(int16x8_t arrIo[]);                                   // the AAN pass across eight vectors, eight transforms at once
static void Jpegf_ForwardDctNeon(int16_t arrBlockIo[]);                           // the fast DCT in 16-bit lanes: the scalar one's exact result
#endif
#if JPEGF_NEON_QUANT
static void Jpegf_QuantizeNeon(const int16_t arrBlockIn[], const float arrRecipIn[], int16_t arrZigzagOut[],
    uint32_t *puMaskLow, uint32_t *puMaskHigh);                                   // the reciprocal quotients eight lanes a step, then the reorder and mask
#endif

/*----------------------------------------------------------------------------*/
/* Jpegf_SetReason:                                                           */
/*                                                                            */
/* Writes a refusal's text into the caller's reason buffer, cut to its size   */
/* and always NUL-terminated; a null buffer or a size under one is left       */
/* alone, so every refusal path may call it unconditionally.                  */
/*                                                                            */
/* Arguments:                                                                 */
/*     sReason     : the caller's buffer, or null.                            */
/*     iReasonSize : its size in bytes.                                       */
/*     sText       : the reason.                                              */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the text is in the buffer.                                      */
/*----------------------------------------------------------------------------*/
static void Jpegf_SetReason(char sReason[], int iReasonSize, const char *sText)
{
    if (sReason == 0 || iReasonSize < 1)
    {   /* Nowhere to write: the refusal stands without a reason. */
        return;
    }

    /* The text, cut to the buffer; snprintf always terminates it. */
    snprintf(sReason, (size_t)iReasonSize, "%s", sText);
}

/* Built with the scalar DCT, its only user: where the vector DCT is not,   */
/* or for the DEBUG self-check.                                             */
#if !JPEGF_NEON_DCT || (defined(DEBUG) && DEBUG)

/*----------------------------------------------------------------------------*/
/* Jpegf_MulQ15:                                                              */
/*                                                                            */
/* The fast DCT's multiply: iValue times a Q15 constant, the product's low 15 */
/* bits dropped toward minus infinity -- floor(iValue * iConst / 32768) --    */
/* which is exactly what NEON's vqdmulh gives ((2 a c) >> 16), so the vector  */
/* DCT and this one agree to the bit.  A right shift of a negative int is     */
/* implementation-defined in C, so the product is moved into the positive     */
/* range first (JPEGF_Q15_BIAS, a multiple of 2^15, so the floor is the       */
/* same), shifted unsigned, and moved back.  The DCT's values stay under      */
/* 2^14 and the constants under 2^15, so the biased product never leaves      */
/* 0..2^31.                                                                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     iValue : a DCT intermediate, -16384..16383.                            */
/*     iConst : a JPEGF_Q15_ constant.                                        */
/*                                                                            */
/* Returns:                                                                   */
/*     int : the floored Q15 product.                                         */
/*----------------------------------------------------------------------------*/
static int Jpegf_MulQ15(int iValue, int iConst)
{
    /* The product biased positive, shifted without a sign, unbiased. */
    return((int)(((uint32_t)((iValue * iConst) + JPEGF_Q15_BIAS)) >> 15) - (JPEGF_Q15_BIAS >> 15));
}

#endif

/*----------------------------------------------------------------------------*/
/* Jpegf_BuildHuffman:                                                        */
/*                                                                            */
/* One Huffman table's code and length for every symbol it carries, from the  */
/* form a DHT segment states it in: how many codes of each length 1..16, and  */
/* the symbols in code order.  T.81 Annex C's procedure: codes are counted up */
/* within a length and doubled on moving to the next.  A symbol the table     */
/* does not carry keeps length 0 (the caller cleared both arrays).            */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrBits    : the 16 counts, codes of length 1 first.                   */
/*     arrVals    : the symbols, in code order.                               */
/*     iVals      : how many symbols (the counts' sum).                       */
/*     arrCodeOut : per symbol, its code (the low bits).                      */
/*     arrSizeOut : per symbol, its length in bits.                           */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the two arrays filled for every symbol the table carries.       */
/*----------------------------------------------------------------------------*/
static void Jpegf_BuildHuffman(const uint8_t arrBits[], const uint8_t arrVals[], int iVals,
    uint16_t arrCodeOut[], uint8_t arrSizeOut[])
{
    unsigned int uCode;
    int iLength;
    int iSymbol;
    int i;

    /* The first code of length 1 is 0; iSymbol walks the symbol list. */
    uCode = 0U;
    iSymbol = 0;

    for (iLength = 1; iLength <= 16; iLength++)
    {   /* One code length per iteration: its codes handed out in order. */
        for (i = 0; i < (int)arrBits[iLength - 1] && iSymbol < iVals; i++)
        {   /* One code of this length per iteration, to the next symbol. */
            arrCodeOut[arrVals[iSymbol]] = (uint16_t)uCode;
            arrSizeOut[arrVals[iSymbol]] = (uint8_t)iLength;
            uCode++;
            iSymbol++;
        }

        /* The next length's first code: this one's next, doubled. */
        uCode = uCode << 1;
    }
}

/*----------------------------------------------------------------------------*/
/* Jpegf_PutBits:                                                             */
/*                                                                            */
/* Appends the low iCount bits of uValue, most significant first, and writes  */
/* each byte the moment eight bits are waiting -- an 0xFF followed at once by */
/* the zero byte T.81 B.1.1.5 requires inside entropy-coded data, so no data  */
/* byte reads as a marker.  The accumulator holds at most 7 waiting bits      */
/* plus a 16-bit code, so its 32 bits never lose a meaningful one; the bits   */
/* above the waiting ones shift out unread.                                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     pBits   : the writer.                                                  */
/*     uValue  : the bits, in its low iCount bits and zero above them.        */
/*     iCount  : how many, 1..16.                                             */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the bits are written or waiting.                                */
/*----------------------------------------------------------------------------*/
static void Jpegf_PutBits(Jpegf_strctBits *pBits, uint32_t uValue, int iCount)
{
    uint8_t uByte;

    /* The new bits below the waiting ones. */
    pBits->Jpegf_uAccumulator = (pBits->Jpegf_uAccumulator << iCount) | uValue;
    pBits->Jpegf_iCount = pBits->Jpegf_iCount + iCount;

    while (pBits->Jpegf_iCount >= 8)
    {   /* One whole byte per iteration: the oldest eight waiting bits. */
        pBits->Jpegf_iCount = pBits->Jpegf_iCount - 8;
        uByte = (uint8_t)(pBits->Jpegf_uAccumulator >> pBits->Jpegf_iCount);
        *pBits->Jpegf_pOut = uByte;
        pBits->Jpegf_pOut++;

        if (uByte == 0xFFU)
        {   /* A data byte that would read as a marker's start: a zero follows it. */
            *pBits->Jpegf_pOut = 0;
            pBits->Jpegf_pOut++;
        }
    }
}

/*----------------------------------------------------------------------------*/
/* Jpegf_PadRow:                                                              */
/*                                                                            */
/* Ends a row's entropy-coded bytes on a byte boundary: the waiting bits      */
/* filled out with one bits and written (T.81 F.1.2.3: padding before a       */
/* marker is ones).  With nothing waiting, nothing is written.                */
/*                                                                            */
/* Arguments:                                                                 */
/*     pBits : the writer.                                                    */
/*                                                                            */
/* Returns:                                                                   */
/*     void : no bits are waiting.                                            */
/*----------------------------------------------------------------------------*/
static void Jpegf_PadRow(Jpegf_strctBits *pBits)
{
    int iFill;

    if (pBits->Jpegf_iCount > 0)
    {   /* A partial byte: filled with ones to its end, which writes it. */
        iFill = 8 - pBits->Jpegf_iCount;
        Jpegf_PutBits(pBits, (1U << iFill) - 1U, iFill);
    }
}

/*----------------------------------------------------------------------------*/
/* Jpegf_LowestBit:                                                           */
/*                                                                            */
/* The position, 0..31, of a word's lowest set bit -- how the entropy coder   */
/* jumps to the next non-zero coefficient.  The word's lowest bit alone       */
/* (word AND its two's complement) times a de Bruijn constant puts a          */
/* different 5-bit pattern in the top bits for each position, and a table     */
/* turns the pattern back into the position: portable C, no compiler          */
/* builtin, a multiply and a look-up.                                         */
/*                                                                            */
/* Arguments:                                                                 */
/*     uWord : a word with at least one bit set (zero gives 0, never asked).  */
/*                                                                            */
/* Returns:                                                                   */
/*     int : the lowest set bit's position.                                   */
/*----------------------------------------------------------------------------*/
static int Jpegf_LowestBit(uint32_t uWord)
{
    /* The lowest bit isolated, multiplied, its top five bits looked up. */
    return((int)JPEGF_ARRDEBRUIJN[(uint32_t)((uWord & (0U - uWord)) * JPEGF_DEBRUIJN32) >> 27]);
}

/*-----------------------------------------------------------------------------*/
/* Jpegf_WriteHeader:                                                          */
/*                                                                             */
/* Writes every marker segment that comes before the scan's data, in the       */
/* order the file comment above lists them.  The same for every frame of one   */
/* size and quality, so an unchanged row's bytes copied from the last frame    */
/* sit after the same header they were coded under.                            */
/*                                                                             */
/* Arguments:                                                                  */
/*     pTables    : the quality's tables (the DQT values, and the counts and   */
/*                  symbols the DHT states are the Annex K tables themselves). */
/*     iWidth     : the picture's width, 1..65535.                             */
/*     iHeight    : its height, 1..65535.                                      */
/*     iMcuAcross : the MCUs in one row: DRI's restart interval.               */
/*     mbufOut    : where the header goes.                                     */
/*                                                                             */
/* Returns:                                                                    */
/*     int : the header's length in bytes; 0 when it does not fit.             */
/*-----------------------------------------------------------------------------*/
static int Jpegf_WriteHeader(const JPEGF_strctTables *pTables, int iWidth, int iHeight, int iMcuAcross,
    IMG_strctBytes mbufOut)
{
    uint8_t *pOut;
    int iCapacity;
    int iDhtLength;
    int iLength;
    int iPos;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pOut = mbufOut.IMGBY_pData;
    iCapacity = mbufOut.IMGBY_iCount;

    /* The DHT segment's length: its own two bytes, then per table a class   */
    /* and id byte, the sixteen counts and the symbols.                      */
    iDhtLength = 2 + (4 * 17) + (int)sizeof(JPEG_arrDcLumaVals) + (int)sizeof(JPEG_arrAcLumaVals)
        + (int)sizeof(JPEG_arrDcChromaVals) + (int)sizeof(JPEG_arrAcChromaVals);

    /* The whole header's length, checked against the room before any byte   */
    /* is written: SOI, APP0, DQT (two tables), SOF0, DHT, DRI, SOS.         */
    iLength = 2 + (2 + JPEGF_JFIF_LENGTH) + (2 + 2 + (2 * (1 + JPEGF_BLOCK_SAMPLES))) + (2 + JPEGF_SOF_LENGTH)
        + (2 + iDhtLength) + (2 + JPEGF_DRI_LENGTH) + (2 + JPEGF_SOS_LENGTH);

    if (iLength > iCapacity)
    {   /* Not even the header fits: the caller's buffer is far too small. */
        return(0);
    }

    /* Writing starts at the buffer's first byte; iPos counts what is   */
    /* written, and is the header's length at the end.                  */
    iPos = 0;

    /* SOI: the file's first marker. */
    pOut[iPos++] = 0xFF;
    pOut[iPos++] = JPEG_MARKER_SOI;

    /* APP0, JFIF 1.01, no units, a 1 x 1 aspect, no thumbnail: what          */
    /* browsers and decoders expect to find first, though baseline decoding   */
    /* does not need it.  Byte by byte after the marker: the two-byte         */
    /* length, "JFIF" and its NUL, the version (1, then 1), the density       */
    /* units (0: the densities are only an aspect ratio), the horizontal      */
    /* and the vertical density (1 each, two bytes, high first), and the      */
    /* thumbnail's width and height (0 and 0: none).                          */
    pOut[iPos++] = 0xFF;
    pOut[iPos++] = JPEGF_MARKER_APP0;
    pOut[iPos++] = 0;
    pOut[iPos++] = JPEGF_JFIF_LENGTH;
    pOut[iPos++] = 'J';
    pOut[iPos++] = 'F';
    pOut[iPos++] = 'I';
    pOut[iPos++] = 'F';
    pOut[iPos++] = 0;
    pOut[iPos++] = 1;
    pOut[iPos++] = 1;
    pOut[iPos++] = 0;
    pOut[iPos++] = 0;
    pOut[iPos++] = 1;
    pOut[iPos++] = 0;
    pOut[iPos++] = 1;
    pOut[iPos++] = 0;
    pOut[iPos++] = 0;

    /* DQT: one segment, table 0 (luma) then table 1 (chroma), 8-bit   */
    /* precision, each in zig-zag order.                               */
    pOut[iPos++] = 0xFF;
    pOut[iPos++] = JPEG_MARKER_DQT;
    pOut[iPos++] = 0;
    pOut[iPos++] = (uint8_t)(2 + (2 * (1 + JPEGF_BLOCK_SAMPLES)));
    pOut[iPos++] = 0x00;
    memcpy(pOut + iPos, pTables->JPEGF_arrQuantZigzag[0], JPEGF_BLOCK_SAMPLES);
    iPos = iPos + JPEGF_BLOCK_SAMPLES;
    pOut[iPos++] = 0x01;
    memcpy(pOut + iPos, pTables->JPEGF_arrQuantZigzag[1], JPEGF_BLOCK_SAMPLES);
    iPos = iPos + JPEGF_BLOCK_SAMPLES;

    /* SOF0: baseline, 8-bit, the size, three components -- Y (id 1) at   */
    /* 2 x 2 on table 0, Cb (2) and Cr (3) at 1 x 1 on table 1.           */
    pOut[iPos++] = 0xFF;
    pOut[iPos++] = JPEG_MARKER_SOF0;
    pOut[iPos++] = 0;
    pOut[iPos++] = JPEGF_SOF_LENGTH;
    pOut[iPos++] = 8;
    pOut[iPos++] = (uint8_t)((iHeight >> 8) & 0xFF);
    pOut[iPos++] = (uint8_t)(iHeight & 0xFF);
    pOut[iPos++] = (uint8_t)((iWidth >> 8) & 0xFF);
    pOut[iPos++] = (uint8_t)(iWidth & 0xFF);
    pOut[iPos++] = 3;
    pOut[iPos++] = 1;
    pOut[iPos++] = JPEGF_LUMA_SAMPLING;
    pOut[iPos++] = 0;
    pOut[iPos++] = 2;
    pOut[iPos++] = JPEGF_CHROMA_SAMPLING;
    pOut[iPos++] = 1;
    pOut[iPos++] = 3;
    pOut[iPos++] = JPEGF_CHROMA_SAMPLING;
    pOut[iPos++] = 1;

    /* DHT: the four Annex K tables in one segment -- DC luma (class 0, id   */
    /* 0), AC luma (1, 0), DC chroma (0, 1), AC chroma (1, 1).               */
    pOut[iPos++] = 0xFF;
    pOut[iPos++] = JPEG_MARKER_DHT;
    pOut[iPos++] = (uint8_t)((iDhtLength >> 8) & 0xFF);
    pOut[iPos++] = (uint8_t)(iDhtLength & 0xFF);
    pOut[iPos++] = 0x00;
    memcpy(pOut + iPos, JPEG_arrDcLumaBits, 16);
    iPos = iPos + 16;
    memcpy(pOut + iPos, JPEG_arrDcLumaVals, sizeof(JPEG_arrDcLumaVals));
    iPos = iPos + (int)sizeof(JPEG_arrDcLumaVals);
    pOut[iPos++] = 0x10;
    memcpy(pOut + iPos, JPEG_arrAcLumaBits, 16);
    iPos = iPos + 16;
    memcpy(pOut + iPos, JPEG_arrAcLumaVals, sizeof(JPEG_arrAcLumaVals));
    iPos = iPos + (int)sizeof(JPEG_arrAcLumaVals);
    pOut[iPos++] = 0x01;
    memcpy(pOut + iPos, JPEG_arrDcChromaBits, 16);
    iPos = iPos + 16;
    memcpy(pOut + iPos, JPEG_arrDcChromaVals, sizeof(JPEG_arrDcChromaVals));
    iPos = iPos + (int)sizeof(JPEG_arrDcChromaVals);
    pOut[iPos++] = 0x11;
    memcpy(pOut + iPos, JPEG_arrAcChromaBits, 16);
    iPos = iPos + 16;
    memcpy(pOut + iPos, JPEG_arrAcChromaVals, sizeof(JPEG_arrAcChromaVals));
    iPos = iPos + (int)sizeof(JPEG_arrAcChromaVals);

    /* DRI: a restart after every row of MCUs -- what makes each row's   */
    /* bytes independent of the others.                                  */
    pOut[iPos++] = 0xFF;
    pOut[iPos++] = JPEG_MARKER_DRI;
    pOut[iPos++] = 0;
    pOut[iPos++] = JPEGF_DRI_LENGTH;
    pOut[iPos++] = (uint8_t)((iMcuAcross >> 8) & 0xFF);
    pOut[iPos++] = (uint8_t)(iMcuAcross & 0xFF);

    /* SOS: all three components in one interleaved scan, Y on Huffman       */
    /* tables 0/0, Cb and Cr on 1/1; the whole spectrum, no approximation.   */
    pOut[iPos++] = 0xFF;
    pOut[iPos++] = JPEG_MARKER_SOS;
    pOut[iPos++] = 0;
    pOut[iPos++] = JPEGF_SOS_LENGTH;
    pOut[iPos++] = 3;
    pOut[iPos++] = 1;
    pOut[iPos++] = 0x00;
    pOut[iPos++] = 2;
    pOut[iPos++] = 0x11;
    pOut[iPos++] = 3;
    pOut[iPos++] = 0x11;
    pOut[iPos++] = 0;
    pOut[iPos++] = 63;
    pOut[iPos++] = 0;

    /* The header's length: what was written, the length checked above. */
    return(iPos);
}

#if !JPEGN_NEON_COLOR
/*----------------------------------------------------------------------------*/
/* Jpegf_ColorRows:                                                           */
/*                                                                            */
/* RGB pixels to the Y, Cb and Cr planes by IJG jccolor.c's fixed-point       */
/* formulas -- the same as JpegCodec.c's, so JpegNeon.c's vector version of   */
/* them stands in for this where the build has it.  Every sum is positive     */
/* (the chroma carries its centre and the rounding half inside), so each      */
/* shift is of a non-negative value and the results are always 0..255.        */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufRgb  : the pixels, R, G, B a byte each.  Its count is the PIXELS,  */
/*                not the bytes (three times as many), as JpegNeon.c's        */
/*                vector twin takes it too.                                   */
/*     arrYOut  : the luma samples, one per pixel.                            */
/*     arrCbOut : the Cb samples.                                             */
/*     arrCrOut : the Cr samples.                                             */
/*                                                                            */
/* Returns:                                                                   */
/*     void : one sample a pixel written to each of the three planes.         */
/*----------------------------------------------------------------------------*/
static void Jpegf_ColorRows(IMG_strctBytes mbufRgb, uint8_t arrYOut[], uint8_t arrCbOut[],
    uint8_t arrCrOut[])
{
    uint8_t *pRgb;
    int iCount;
    int iChromaBias;
    int iRed;
    int iGreen;
    int iBlue;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pRgb = mbufRgb.IMGBY_pData;
    iCount = mbufRgb.IMGBY_iCount;

    /* The chroma's centre and its rounding, at the fixed-point scale. */
    iChromaBias = (JPEGF_CHROMA_CENTRE << JPEGF_RGB_BITS) + JPEGF_RGB_HALF - 1;

    for (i = 0; i < iCount; i++)
    {   /* One pixel per iteration: its three samples. */
        iRed = pRgb[i * 3];
        iGreen = pRgb[(i * 3) + 1];
        iBlue = pRgb[(i * 3) + 2];

        /* Y, Cb and Cr by the fixed-point formulas: each sum rounded at   */
        /* the scale and shifted down, so the cast takes a value already   */
        /* 0..255 (the header says why every sum is positive).             */
        arrYOut[i] = (uint8_t)((uint32_t)((JPEGF_RGB_Y_RED * iRed) + (JPEGF_RGB_Y_GREEN * iGreen)
                                          + (JPEGF_RGB_Y_BLUE * iBlue) + JPEGF_RGB_HALF) >> JPEGF_RGB_BITS);
        arrCbOut[i] = (uint8_t)((uint32_t)((JPEGF_RGB_HALF_SHARE * iBlue) - (JPEGF_RGB_CB_RED * iRed)
                                           - (JPEGF_RGB_CB_GREEN * iGreen) + iChromaBias) >> JPEGF_RGB_BITS);
        arrCrOut[i] = (uint8_t)((uint32_t)((JPEGF_RGB_HALF_SHARE * iRed) - (JPEGF_RGB_CR_GREEN * iGreen)
                                           - (JPEGF_RGB_CR_BLUE * iBlue) + iChromaBias) >> JPEGF_RGB_BITS);
    }
}
#endif

#if !JPEGN_NEON_DOWN
/*----------------------------------------------------------------------------*/
/* Jpegf_Downsample2x2:                                                       */
/*                                                                            */
/* A chroma plane's rows reduced 2 x 2: each output sample is the rounded     */
/* average of the four full samples it covers, a pair past the right or       */
/* bottom edge taking the last real column or row instead -- JpegCodec.c's    */
/* formula, so JpegNeon.c's vector reduction stands in for this where the     */
/* build has it.  Called a row of MCUs at a time: the full plane's sixteen    */
/* rows (fewer at the bottom) and the reduced plane's eight.                  */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrFullIn : the full rows, iFullW samples each.                        */
/*     iFullW    : the full width.                                            */
/*     iFullH    : the full rows given.                                       */
/*     arrOut    : the reduced rows, iOutW samples each.                      */
/*     iOutW     : the reduced width, half the full one rounded up.           */
/*     iOutH     : the reduced rows to make, half the full ones rounded up.   */
/*                                                                            */
/* Returns:                                                                   */
/*     void : iOutH reduced rows written.                                     */
/*----------------------------------------------------------------------------*/
static void Jpegf_Downsample2x2(const uint8_t arrFullIn[], int iFullW, int iFullH, uint8_t arrOut[],
    int iOutW, int iOutH)
{
    const uint8_t *pTop;
    const uint8_t *pBottom;
    int iLeftX;
    int iRightX;
    int iBottomY;
    int x;
    int y;

    for (y = 0; y < iOutH; y++)
    {   /* One reduced row per iteration, from its pair of full rows. */
        iBottomY = (y * 2) + 1;

        if (iBottomY >= iFullH)
        {   /* An odd last row: its pair is itself. */
            iBottomY = iFullH - 1;
        }

        /* The pair's two full rows. */
        pTop = arrFullIn + ((y * 2) * iFullW);
        pBottom = arrFullIn + (iBottomY * iFullW);

        for (x = 0; x < iOutW; x++)
        {   /* One reduced sample per iteration: four averaged, rounded. */
            iLeftX = x * 2;
            iRightX = iLeftX + 1;

            if (iRightX >= iFullW)
            {   /* An odd last column: its pair is itself. */
                iRightX = iFullW - 1;
            }

            /* The four averaged; the 2 is the rounding half of the divide   */
            /* by four.                                                      */
            arrOut[(y * iOutW) + x] = (uint8_t)((pTop[iLeftX] + pTop[iRightX] + pBottom[iLeftX]
                                                 + pBottom[iRightX] + 2) / 4);
        }
    }
}
#endif

/*----------------------------------------------------------------------------*/
/* Jpegf_LoadBlock:                                                           */
/*                                                                            */
/* One 8 x 8 block of a plane into 16-bit samples, each less                  */
/* JPEGF_LEVEL_SHIFT.  A block reaching past the plane's right or bottom      */
/* edge repeats the last real column or row there -- T.81 leaves the padding  */
/* to the encoder, and repeating the edge keeps the padding from adding       */
/* frequencies the picture does not have.                                     */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrPlane    : the plane, iWidth samples a row.                         */
/*     iWidth      : its width.                                               */
/*     iHeight     : its height.                                              */
/*     iBlockX     : the block's column, in blocks.                           */
/*     iBlockY     : its row, in blocks.                                      */
/*     arrBlockOut : the 64 samples, row by row.                              */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the block written.                                              */
/*----------------------------------------------------------------------------*/
static void Jpegf_LoadBlock(const uint8_t arrPlane[], int iWidth, int iHeight, int iBlockX, int iBlockY,
    int16_t arrBlockOut[])
{
    int iSourceX;
    int iSourceY;
    int r;
    int c;

    for (r = 0; r < 8; r++)
    {   /* One block row per iteration, its source row clamped to the plane. */
        iSourceY = (iBlockY * 8) + r;

        if (iSourceY >= iHeight)
        {   /* Past the bottom: the last real row again. */
            iSourceY = iHeight - 1;
        }

        for (c = 0; c < 8; c++)
        {   /* One sample per iteration, its column clamped likewise. */
            iSourceX = (iBlockX * 8) + c;

            if (iSourceX >= iWidth)
            {   /* Past the right edge: the last real column again. */
                iSourceX = iWidth - 1;
            }

            /* The sample, less the level shift. */
            arrBlockOut[(r * 8) + c] = (int16_t)(arrPlane[(iSourceY * iWidth) + iSourceX] - JPEGF_LEVEL_SHIFT);
        }
    }
}

/* The scalar DCT (its pass and its two-pass driver) is built where the      */
/* vector DCT is not, or for the DEBUG self-check that compares the two: a   */
/* NEON release build has no use for it.                                     */
#if !JPEGF_NEON_DCT || (defined(DEBUG) && DEBUG)

/*----------------------------------------------------------------------------*/
/* Jpegf_Pass8:                                                               */
/*                                                                            */
/* One eight-point pass of the AAN fast DCT (IJG jfdctfst.c) over eight       */
/* values -- a column's or a row's -- in place.  The even half is a           */
/* butterfly and one multiply; the odd half the "rotator" of four multiplies; */
/* each multiply is Jpegf_MulQ15, and the 1.306562965 factor, too large for   */
/* Q15, is a multiply by its fraction plus the value itself.  Output k is the */
/* true DCT's coefficient k times its AAN scale times sqrt(8) per pass, which */
/* the quantiser's divisors undo.  The vector pass (Jpegf_Pass8Neon) is this  */
/* statement for statement, so the two agree to the bit.                      */
/*                                                                            */
/* Arguments:                                                                 */
/*     p0..p7 : the eight values, in order along the column or row.           */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the eight replaced by their transform, coefficient 0 in *p0.    */
/*----------------------------------------------------------------------------*/
static void Jpegf_Pass8(int16_t *p0, int16_t *p1, int16_t *p2, int16_t *p3, int16_t *p4, int16_t *p5,
    int16_t *p6, int16_t *p7)
{
    int iTmp0;
    int iTmp1;
    int iTmp2;
    int iTmp3;
    int iTmp4;
    int iTmp5;
    int iTmp6;
    int iTmp7;
    int iTmp10;
    int iTmp11;
    int iTmp12;
    int iTmp13;
    int iZ1;
    int iZ2;
    int iZ3;
    int iZ4;
    int iZ5;
    int iZ11;
    int iZ13;

    /* The first butterfly: sums and differences of the mirrored pairs. */
    iTmp0 = *p0 + *p7;
    iTmp7 = *p0 - *p7;
    iTmp1 = *p1 + *p6;
    iTmp6 = *p1 - *p6;
    iTmp2 = *p2 + *p5;
    iTmp5 = *p2 - *p5;
    iTmp3 = *p3 + *p4;
    iTmp4 = *p3 - *p4;

    /* The even half: coefficients 0 and 4 from a second butterfly, 2 and   */
    /* 6 from the difference pair turned by cos(pi/4).                      */
    iTmp10 = iTmp0 + iTmp3;
    iTmp13 = iTmp0 - iTmp3;
    iTmp11 = iTmp1 + iTmp2;
    iTmp12 = iTmp1 - iTmp2;
    *p0 = (int16_t)(iTmp10 + iTmp11);
    *p4 = (int16_t)(iTmp10 - iTmp11);
    iZ1 = Jpegf_MulQ15(iTmp12 + iTmp13, JPEGF_Q15_0_707106781);
    *p2 = (int16_t)(iTmp13 + iZ1);
    *p6 = (int16_t)(iTmp13 - iZ1);

    /* The odd half: the rotator's sums, its shared product z5, the three    */
    /* scaled terms (z4's 1.306... as fraction-times plus the value), then   */
    /* the last butterfly into coefficients 1, 3, 5 and 7.                   */
    iTmp10 = iTmp4 + iTmp5;
    iTmp11 = iTmp5 + iTmp6;
    iTmp12 = iTmp6 + iTmp7;
    iZ5 = Jpegf_MulQ15(iTmp10 - iTmp12, JPEGF_Q15_0_382683433);
    iZ2 = Jpegf_MulQ15(iTmp10, JPEGF_Q15_0_541196100) + iZ5;
    iZ4 = (iTmp12 + Jpegf_MulQ15(iTmp12, JPEGF_Q15_0_306562965)) + iZ5;
    iZ3 = Jpegf_MulQ15(iTmp11, JPEGF_Q15_0_707106781);
    iZ11 = iTmp7 + iZ3;
    iZ13 = iTmp7 - iZ3;
    *p5 = (int16_t)(iZ13 + iZ2);
    *p3 = (int16_t)(iZ13 - iZ2);
    *p1 = (int16_t)(iZ11 + iZ4);
    *p7 = (int16_t)(iZ11 - iZ4);
}

/*----------------------------------------------------------------------------*/
/* Jpegf_ForwardDct:                                                          */
/*                                                                            */
/* The fast DCT of one block, in place: the eight-point pass down each        */
/* column first, then along each row -- the order the vector version needs    */
/* (its vectors are rows, so a pass across them is a column pass, and one     */
/* transpose then makes them columns for the row pass).  A level-shifted      */
/* block's values stay inside 16 bits throughout (at most 64 x 128 = 8192 for */
/* the DC), so the int16 storage between passes loses nothing.                */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrBlockIo : the 64 samples in, the 64 scaled coefficients out, both   */
/*                  in natural (row * 8 + column) order.                      */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the block transformed.                                          */
/*----------------------------------------------------------------------------*/
static void Jpegf_ForwardDct(int16_t arrBlockIo[])
{
    int16_t *p;
    int i;

    for (i = 0; i < 8; i++)
    {   /* One column per iteration: its eight values, eight apart. */
        p = arrBlockIo + i;
        Jpegf_Pass8(p, p + 8, p + 16, p + 24, p + 32, p + 40, p + 48, p + 56);
    }

    for (i = 0; i < 8; i++)
    {   /* One row per iteration: its eight values, side by side. */
        p = arrBlockIo + (i * 8);
        Jpegf_Pass8(p, p + 1, p + 2, p + 3, p + 4, p + 5, p + 6, p + 7);
    }
}

#endif

/* The scalar quantiser is built where the vector quantiser is not, or for   */
/* the DEBUG self-check that compares the two.                               */
#if !JPEGF_NEON_QUANT || (defined(DEBUG) && DEBUG)

/*----------------------------------------------------------------------------*/
/* Jpegf_Quantize:                                                            */
/*                                                                            */
/* A block's quantised coefficients, in zig-zag order, and which are not      */
/* zero.  Each coefficient is multiplied by its reciprocal divisor (the step, */
/* the AAN scale and the DCT's gain folded together) and rounded half away    */
/* from zero by adding a signed half and truncating -- NO integer correction  */
/* afterwards, so a quotient may be one off where the product falls within a  */
/* float rounding error of a half: the accuracy given up for speed, invisible */
/* on a screen.  The vector version computes the same float products and the  */
/* same sums, so the two agree to the bit.  The quotients are made in natural */
/* order into a local block first, so the output may be the input's own       */
/* storage.                                                                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrBlockIn   : the DCT's 64 coefficients, natural order.               */
/*     arrRecipIn   : the 64 reciprocal divisors, natural order.              */
/*     arrZigzagOut : the 64 quotients, zig-zag order.                        */
/*     puMaskLow    : bit k set when zig-zag coefficient k (1..31) is not     */
/*                    zero; bit 0 (the DC) is never set.                      */
/*     puMaskHigh   : bit k set when coefficient 32 + k is not zero.          */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the quotients and the two mask words written.                   */
/*----------------------------------------------------------------------------*/
static void Jpegf_Quantize(const int16_t arrBlockIn[], const float arrRecipIn[], int16_t arrZigzagOut[],
    uint32_t *puMaskLow, uint32_t *puMaskHigh)
{
    int16_t arrQuotient[JPEGF_BLOCK_SAMPLES];
    uint32_t uLow;
    uint32_t uHigh;
    float fValue;
    int k;

    for (k = 0; k < JPEGF_BLOCK_SAMPLES; k++)
    {   /* One coefficient per iteration, natural order: the product, a half   */
        /* of the value's sign added, truncated toward zero.                   */
        fValue = (float)arrBlockIn[k] * arrRecipIn[k];

        if (arrBlockIn[k] < 0)
        {   /* Negative: a half taken away, so truncation rounds away from zero. */
            fValue = fValue - 0.5f;
        }
        else
        {   /* Zero or positive: a half added. */
            fValue = fValue + 0.5f;
        }

        /* Truncated toward zero, which with the half added rounds half   */
        /* away from zero.                                                */
        arrQuotient[k] = (int16_t)(int)fValue;
    }

    /* The reorder into zig-zag positions, the mask made as it goes; the    */
    /* DC (position 0) is copied and kept out of the mask, which only the   */
    /* AC walk reads.                                                       */
    uLow = 0U;
    uHigh = 0U;
    arrZigzagOut[0] = arrQuotient[0];

    for (k = 1; k < JPEGF_BLOCK_SAMPLES; k++)
    {   /* One zig-zag position per iteration, from its natural index. */
        arrZigzagOut[k] = arrQuotient[JPEGF_ARRNATURAL[k]];

        if (arrZigzagOut[k] != 0)
        {   /* Not zero: its bit, in the low word or the high. */
            if (k < 32)
            {   /* Positions 1..31. */
                uLow = uLow | (1U << k);
            }
            else
            {   /* Positions 32..63. */
                uHigh = uHigh | (1U << (k - 32));
            }
        }
    }

    /* The mask, to the caller. */
    *puMaskLow = uLow;
    *puMaskHigh = uHigh;
}

#endif

/*----------------------------------------------------------------------------*/
/* Jpegf_CodeBlock:                                                           */
/*                                                                            */
/* One block's Huffman codes (T.81 F.1.2): the DC as a difference from the    */
/* component's last DC, then each non-zero AC coefficient as a run of zeros   */
/* and a size, its value's bits after, ending with EOB unless the last        */
/* coefficient is not zero.  The non-zero mask drives the AC walk: the next   */
/* coefficient to code is the mask's lowest set bit, so a block of zeros      */
/* costs one test, not 63.  A value too large for baseline (possible only     */
/* from an extreme input with the fast DCT's rounding) is clamped to the      */
/* largest that is, so the file always decodes.                               */
/*                                                                            */
/* Arguments:                                                                 */
/*     pBits      : the writer; the caller has checked room for               */
/*                  JPEG_ENCODE_BLOCK_BOUND bytes.                            */
/*     arrZigzag  : the 64 quotients, zig-zag order.                          */
/*     uMaskLow   : the non-zero mask for positions 1..31 (bit 0 clear).      */
/*     uMaskHigh  : for positions 32..63.                                     */
/*     piPredIo   : this component's last DC; replaced by this block's.       */
/*     pTables    : the Huffman codes and the bit-length table.               */
/*     iTable     : 0 for luma's tables, 1 for chroma's.                      */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the block's codes written or waiting in the writer.             */
/*----------------------------------------------------------------------------*/
static void Jpegf_CodeBlock(Jpegf_strctBits *pBits, const int16_t arrZigzag[], uint32_t uMaskLow,
    uint32_t uMaskHigh, int *piPredIo, const JPEGF_strctTables *pTables, int iTable)
{
    uint32_t uMask;
    int iDiff;
    int iMagnitude;
    int iSize;
    int iSymbol;
    int iRun;
    int iLast;
    int iBase;
    int iHalf;
    int k;

    /* THE DC: the difference from this component's last DC, which then   */
    /* becomes this block's.                                              */
    iDiff = arrZigzag[0] - *piPredIo;
    *piPredIo = arrZigzag[0];
    iMagnitude = iDiff;

    if (iDiff < 0)
    {   /* Negative: coded by its magnitude's size. */
        iMagnitude = -iDiff;
    }

    if (iMagnitude > JPEGF_DC_MAX)
    {   /* Beyond baseline's eleven bits: clamped. */
        iMagnitude = JPEGF_DC_MAX;
    }

    /* Its size category's code, then the value's bits: a negative value       */
    /* is its magnitude's ones' complement in that many bits (T.81 F.1.2.1).   */
    iSize = pTables->JPEGF_arrBits[iMagnitude];
    Jpegf_PutBits(pBits, pTables->JPEGF_arrDcCode[iTable][iSize], pTables->JPEGF_arrDcSize[iTable][iSize]);

    if (iSize > 0)
    {   /* A non-zero difference: its bits follow its size's code. */
        if (iDiff < 0)
        {   /* Negative: the complement. */
            Jpegf_PutBits(pBits, (uint32_t)(((1 << iSize) - 1) - iMagnitude), iSize);
        }
        else
        {   /* Positive: the value itself. */
            Jpegf_PutBits(pBits, (uint32_t)iMagnitude, iSize);
        }
    }

    /* THE AC COEFFICIENTS: the mask's set bits in order, the low word        */
    /* (positions 1..31) then the high (32..63); iLast is the last position   */
    /* coded, the run of zeros before a coefficient the gap from it.          */
    iLast = 0;

    for (iHalf = 0; iHalf < 2; iHalf++)
    {   /* One mask word per iteration. */
        uMask = uMaskLow;
        iBase = 0;

        if (iHalf == 1)
        {   /* The high word, its bit 0 being position 32. */
            uMask = uMaskHigh;
            iBase = 32;
        }

        while (uMask != 0U)
        {   /* One non-zero coefficient per iteration: the lowest set bit,   */
            /* cleared once found.                                           */
            k = iBase + Jpegf_LowestBit(uMask);
            uMask = uMask & (uMask - 1U);
            iRun = k - iLast - 1;

            while (iRun >= 16)
            {   /* Sixteen zeros or more before it: a ZRL for each sixteen. */
                Jpegf_PutBits(pBits, pTables->JPEGF_arrAcCode[iTable][JPEGF_ZRL],
                              pTables->JPEGF_arrAcSize[iTable][JPEGF_ZRL]);
                iRun = iRun - 16;
            }

            /* Its magnitude, clamped to baseline's ten bits, and size. */
            iMagnitude = arrZigzag[k];

            if (iMagnitude < 0)
            {   /* Negative: the magnitude. */
                iMagnitude = -iMagnitude;
            }

            if (iMagnitude > JPEGF_AC_MAX)
            {   /* Beyond baseline: clamped. */
                iMagnitude = JPEGF_AC_MAX;
            }

            /* Its size category, by one look-up. */
            iSize = pTables->JPEGF_arrBits[iMagnitude];

            /* The run/size symbol's code, then the value's bits as for the DC. */
            iSymbol = (iRun << 4) | iSize;
            Jpegf_PutBits(pBits, pTables->JPEGF_arrAcCode[iTable][iSymbol], pTables->JPEGF_arrAcSize[iTable][iSymbol]);

            if (arrZigzag[k] < 0)
            {   /* Negative: the complement. */
                Jpegf_PutBits(pBits, (uint32_t)(((1 << iSize) - 1) - iMagnitude), iSize);
            }
            else
            {   /* Positive: the value. */
                Jpegf_PutBits(pBits, (uint32_t)iMagnitude, iSize);
            }

            /* The position just coded: the next run counts from it. */
            iLast = k;
        }
    }

    if (iLast != JPEGF_BLOCK_SAMPLES - 1)
    {   /* The block ends in zeros: EOB says so. */
        Jpegf_PutBits(pBits, pTables->JPEGF_arrAcCode[iTable][JPEGF_EOB], pTables->JPEGF_arrAcSize[iTable][JPEGF_EOB]);
    }
}

#if JPEGF_NEON_LOAD
/*----------------------------------------------------------------------------*/
/* Jpegf_LoadBlockNeon:                                                       */
/*                                                                            */
/* An 8 x 8 block wholly inside its plane, level-shifted into 16-bit lanes:   */
/* each row's eight bytes loaded at once, widened, less JPEGF_LEVEL_SHIFT.    */
/* The same values as Jpegf_LoadBlock gives an interior block (no clamp is    */
/* needed there); the caller sends edge blocks to that one.                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrPlane    : the plane, iWidth samples a row.                         */
/*     iWidth      : its width.                                               */
/*     iBlockX     : the block's column, in blocks.                           */
/*     iBlockY     : its row, in blocks.                                      */
/*     arrBlockOut : the 64 samples, row by row.                              */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the block written.                                              */
/*----------------------------------------------------------------------------*/
static void Jpegf_LoadBlockNeon(const uint8_t arrPlane[], int iWidth, int iBlockX, int iBlockY,
    int16_t arrBlockOut[])
{
    const uint8_t *pRow;
    int16x8_t vShift;
    int r;

    /* The level shift in every lane, and the block's first row. */
    vShift = vdupq_n_s16(JPEGF_LEVEL_SHIFT);
    pRow = arrPlane + ((iBlockY * 8) * iWidth) + (iBlockX * 8);

    for (r = 0; r < 8; r++)
    {   /* One row per iteration: eight bytes widened, shifted, stored. */
        vst1q_s16(arrBlockOut + (r * 8), vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vld1_u8(pRow))), vShift));
        pRow = pRow + iWidth;
    }
}
#endif

#if JPEGF_NEON_DCT
/*----------------------------------------------------------------------------*/
/* Jpegf_Transpose8:                                                          */
/*                                                                            */
/* Transposes eight vectors of eight 16-bit lanes in place, so lane k of      */
/* vector r becomes lane r of vector k.  Three rounds, the usual ARMv7 way:   */
/* 16-bit lane pairs swapped (vtrnq_s16), then 32-bit pairs (vtrnq_s32), then */
/* the 64-bit halves recombined.                                              */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrIo : the eight vectors.                                             */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the eight replaced by their transpose.                          */
/*----------------------------------------------------------------------------*/
static void Jpegf_Transpose8(int16x8_t arrIo[])
{
    int16x8x2_t t01;
    int16x8x2_t t23;
    int16x8x2_t t45;
    int16x8x2_t t67;
    int32x4x2_t u02;
    int32x4x2_t u13;
    int32x4x2_t u46;
    int32x4x2_t u57;

    /* Round one: neighbouring vectors' 16-bit lanes paired. */
    t01 = vtrnq_s16(arrIo[0], arrIo[1]);
    t23 = vtrnq_s16(arrIo[2], arrIo[3]);
    t45 = vtrnq_s16(arrIo[4], arrIo[5]);
    t67 = vtrnq_s16(arrIo[6], arrIo[7]);

    /* Round two: those pairs, as 32-bit lanes, paired across two vectors. */
    u02 = vtrnq_s32(vreinterpretq_s32_s16(t01.val[0]), vreinterpretq_s32_s16(t23.val[0]));
    u13 = vtrnq_s32(vreinterpretq_s32_s16(t01.val[1]), vreinterpretq_s32_s16(t23.val[1]));
    u46 = vtrnq_s32(vreinterpretq_s32_s16(t45.val[0]), vreinterpretq_s32_s16(t67.val[0]));
    u57 = vtrnq_s32(vreinterpretq_s32_s16(t45.val[1]), vreinterpretq_s32_s16(t67.val[1]));

    /* Round three: each output vector the low or high halves of a pair --   */
    /* rows 0..3 from the first group, 4..7 from the second.                 */
    arrIo[0] = vcombine_s16(vget_low_s16(vreinterpretq_s16_s32(u02.val[0])), vget_low_s16(vreinterpretq_s16_s32(u46.val[0])));
    arrIo[4] = vcombine_s16(vget_high_s16(vreinterpretq_s16_s32(u02.val[0])), vget_high_s16(vreinterpretq_s16_s32(u46.val[0])));
    arrIo[2] = vcombine_s16(vget_low_s16(vreinterpretq_s16_s32(u02.val[1])), vget_low_s16(vreinterpretq_s16_s32(u46.val[1])));
    arrIo[6] = vcombine_s16(vget_high_s16(vreinterpretq_s16_s32(u02.val[1])), vget_high_s16(vreinterpretq_s16_s32(u46.val[1])));
    arrIo[1] = vcombine_s16(vget_low_s16(vreinterpretq_s16_s32(u13.val[0])), vget_low_s16(vreinterpretq_s16_s32(u57.val[0])));
    arrIo[5] = vcombine_s16(vget_high_s16(vreinterpretq_s16_s32(u13.val[0])), vget_high_s16(vreinterpretq_s16_s32(u57.val[0])));
    arrIo[3] = vcombine_s16(vget_low_s16(vreinterpretq_s16_s32(u13.val[1])), vget_low_s16(vreinterpretq_s16_s32(u57.val[1])));
    arrIo[7] = vcombine_s16(vget_high_s16(vreinterpretq_s16_s32(u13.val[1])), vget_high_s16(vreinterpretq_s16_s32(u57.val[1])));
}

/*----------------------------------------------------------------------------*/
/* Jpegf_Pass8Neon:                                                           */
/*                                                                            */
/* Jpegf_Pass8 across eight vectors: lane j of the eight is one eight-point   */
/* transform, so eight run at once.  Statement for statement the scalar       */
/* pass: vaddq / vsubq for its sums, vqdmulhq_n_s16 for Jpegf_MulQ15 (the     */
/* same floored Q15 product; the values never reach its saturation).          */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrIo : the eight vectors, input k in arrIo[k]; output k replaces it.  */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the eight transformed.                                          */
/*----------------------------------------------------------------------------*/
static void Jpegf_Pass8Neon(int16x8_t arrIo[])
{
    int16x8_t vTmp0;
    int16x8_t vTmp1;
    int16x8_t vTmp2;
    int16x8_t vTmp3;
    int16x8_t vTmp4;
    int16x8_t vTmp5;
    int16x8_t vTmp6;
    int16x8_t vTmp7;
    int16x8_t vTmp10;
    int16x8_t vTmp11;
    int16x8_t vTmp12;
    int16x8_t vTmp13;
    int16x8_t vZ1;
    int16x8_t vZ2;
    int16x8_t vZ3;
    int16x8_t vZ4;
    int16x8_t vZ5;
    int16x8_t vZ11;
    int16x8_t vZ13;

    /* The first butterfly. */
    vTmp0 = vaddq_s16(arrIo[0], arrIo[7]);
    vTmp7 = vsubq_s16(arrIo[0], arrIo[7]);
    vTmp1 = vaddq_s16(arrIo[1], arrIo[6]);
    vTmp6 = vsubq_s16(arrIo[1], arrIo[6]);
    vTmp2 = vaddq_s16(arrIo[2], arrIo[5]);
    vTmp5 = vsubq_s16(arrIo[2], arrIo[5]);
    vTmp3 = vaddq_s16(arrIo[3], arrIo[4]);
    vTmp4 = vsubq_s16(arrIo[3], arrIo[4]);

    /* The even half. */
    vTmp10 = vaddq_s16(vTmp0, vTmp3);
    vTmp13 = vsubq_s16(vTmp0, vTmp3);
    vTmp11 = vaddq_s16(vTmp1, vTmp2);
    vTmp12 = vsubq_s16(vTmp1, vTmp2);
    arrIo[0] = vaddq_s16(vTmp10, vTmp11);
    arrIo[4] = vsubq_s16(vTmp10, vTmp11);
    vZ1 = vqdmulhq_n_s16(vaddq_s16(vTmp12, vTmp13), JPEGF_Q15_0_707106781);
    arrIo[2] = vaddq_s16(vTmp13, vZ1);
    arrIo[6] = vsubq_s16(vTmp13, vZ1);

    /* The odd half. */
    vTmp10 = vaddq_s16(vTmp4, vTmp5);
    vTmp11 = vaddq_s16(vTmp5, vTmp6);
    vTmp12 = vaddq_s16(vTmp6, vTmp7);
    vZ5 = vqdmulhq_n_s16(vsubq_s16(vTmp10, vTmp12), JPEGF_Q15_0_382683433);
    vZ2 = vaddq_s16(vqdmulhq_n_s16(vTmp10, JPEGF_Q15_0_541196100), vZ5);
    vZ4 = vaddq_s16(vaddq_s16(vTmp12, vqdmulhq_n_s16(vTmp12, JPEGF_Q15_0_306562965)), vZ5);
    vZ3 = vqdmulhq_n_s16(vTmp11, JPEGF_Q15_0_707106781);
    vZ11 = vaddq_s16(vTmp7, vZ3);
    vZ13 = vsubq_s16(vTmp7, vZ3);
    arrIo[5] = vaddq_s16(vZ13, vZ2);
    arrIo[3] = vsubq_s16(vZ13, vZ2);
    arrIo[1] = vaddq_s16(vZ11, vZ4);
    arrIo[7] = vsubq_s16(vZ11, vZ4);
}

/*----------------------------------------------------------------------------*/
/* Jpegf_ForwardDctNeon:                                                      */
/*                                                                            */
/* The fast DCT of one block in NEON lanes, Jpegf_ForwardDct's exact result:  */
/* the eight rows loaded as vectors, so a pass across them is the column      */
/* pass; a transpose makes them columns, and a pass across them is the row    */
/* pass; a second transpose puts the coefficients back in natural order.      */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrBlockIo : the 64 samples in, the 64 scaled coefficients out,        */
/*                  natural order.                                            */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the block transformed.                                          */
/*----------------------------------------------------------------------------*/
static void Jpegf_ForwardDctNeon(int16_t arrBlockIo[])
{
    int16x8_t arrRows[8];
    int i;

    for (i = 0; i < 8; i++)
    {   /* One row per iteration, into its vector. */
        arrRows[i] = vld1q_s16(arrBlockIo + (i * 8));
    }

    /* The column pass, the turn, the row pass, the turn back. */
    Jpegf_Pass8Neon(arrRows);
    Jpegf_Transpose8(arrRows);
    Jpegf_Pass8Neon(arrRows);
    Jpegf_Transpose8(arrRows);

    for (i = 0; i < 8; i++)
    {   /* One coefficient row per iteration, stored. */
        vst1q_s16(arrBlockIo + (i * 8), arrRows[i]);
    }
}
#endif

#if JPEGF_NEON_QUANT
/*----------------------------------------------------------------------------*/
/* Jpegf_QuantizeNeon:                                                        */
/*                                                                            */
/* Jpegf_Quantize with the quotients made eight lanes a step: each row of     */
/* coefficients widened to 32 bits, converted to float, multiplied by its     */
/* reciprocals, a half of its sign added, truncated toward zero               */
/* (vcvtq_s32_f32 truncates, as C's conversion does) and narrowed back.  The  */
/* same float operations in the same order, so the same quotients.  The       */
/* reorder into zig-zag is table look-ups over the quotients' byte planes,    */
/* and the mask a compare and three pairwise sums -- no per-coefficient       */
/* branch (the scalar loop's branches were the quantiser's main cost).        */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrBlockIn   : the DCT's 64 coefficients, natural order.               */
/*     arrRecipIn   : the 64 reciprocal divisors, natural order.              */
/*     arrZigzagOut : the 64 quotients, zig-zag order.                        */
/*     puMaskLow    : the non-zero mask for positions 1..31.                  */
/*     puMaskHigh   : for positions 32..63.                                   */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the quotients and the two mask words written.                   */
/*----------------------------------------------------------------------------*/
static void Jpegf_QuantizeNeon(const int16_t arrBlockIn[], const float arrRecipIn[], int16_t arrZigzagOut[],
    uint32_t *puMaskLow, uint32_t *puMaskHigh)
{
    int16x8_t arrRows[8];
    uint8x8_t arrMasked[8];
    uint8x8x4_t tblLowFirst;
    uint8x8x4_t tblLowSecond;
    uint8x8x4_t tblHighFirst;
    uint8x8x4_t tblHighSecond;
    float32x4_t vHalf;
    float32x4_t vMinusHalf;
    int16x8_t vRow;
    int16x8_t vZigzag;
    int32x4_t vLow;
    int32x4_t vHigh;
    float32x4_t vProductLow;
    float32x4_t vProductHigh;
    uint8x8_t vIndex;
    uint8x8_t vIndexSecond;
    uint8x8_t vLowBytes;
    uint8x8_t vHighBytes;
    uint8x8_t vWeights;
    uint8x8_t vSum;
    int i;

    /* The two signed halves, one per lane. */
    vHalf = vdupq_n_f32(0.5f);
    vMinusHalf = vdupq_n_f32(-0.5f);

    for (i = 0; i < 8; i++)
    {   /* One row of eight coefficients per iteration. */
        vRow = vld1q_s16(arrBlockIn + (i * 8));
        vLow = vmovl_s16(vget_low_s16(vRow));
        vHigh = vmovl_s16(vget_high_s16(vRow));

        /* The products, then the half of each value's sign added: a lane   */
        /* below zero takes the minus half.                                 */
        vProductLow = vmulq_f32(vcvtq_f32_s32(vLow), vld1q_f32(arrRecipIn + (i * 8)));
        vProductHigh = vmulq_f32(vcvtq_f32_s32(vHigh), vld1q_f32(arrRecipIn + (i * 8) + 4));
        vProductLow = vaddq_f32(vProductLow, vbslq_f32(vcltq_s32(vLow, vdupq_n_s32(0)), vMinusHalf, vHalf));
        vProductHigh = vaddq_f32(vProductHigh, vbslq_f32(vcltq_s32(vHigh, vdupq_n_s32(0)), vMinusHalf, vHalf));

        /* Truncated and narrowed to 16 bits (the quotients are far inside),   */
        /* kept in a register for the reorder.                                 */
        arrRows[i] = vcombine_s16(vmovn_s32(vcvtq_s32_f32(vProductLow)), vmovn_s32(vcvtq_s32_f32(vProductHigh)));
    }

    /* THE REORDER, IN VECTORS.  The 64 quotients split into two 64-byte   */
    /* planes, their low bytes and their high bytes, each held as two      */
    /* four-register tables (natural indices 0..31, then 32..63) -- what   */
    /* vtbl4 can index.                                                    */
    for (i = 0; i < 4; i++)
    {   /* One natural row per table register per iteration: the first   */
        /* table from rows 0..3, the second from rows 4..7.              */
        tblLowFirst.val[i] = vmovn_u16(vreinterpretq_u16_s16(arrRows[i]));
        tblHighFirst.val[i] = vshrn_n_u16(vreinterpretq_u16_s16(arrRows[i]), 8);
        tblLowSecond.val[i] = vmovn_u16(vreinterpretq_u16_s16(arrRows[i + 4]));
        tblHighSecond.val[i] = vshrn_n_u16(vreinterpretq_u16_s16(arrRows[i + 4]), 8);
    }

    /* The bit weights the mask is built from: lane j carries 1 << j. */
    vWeights = vld1_u8(JPEGF_ARRBITWEIGHT);

    for (i = 0; i < 8; i++)
    {   /* Eight zig-zag positions per iteration.  Their natural indices     */
        /* look up the first table (an index of 32 or more gives 0 there),   */
        /* then the second fills the rest (index less 32; a first-table      */
        /* index wraps past 223, out of range, and is left alone) -- for     */
        /* the low bytes and the high bytes alike, which are rejoined into   */
        /* the eight 16-bit quotients and stored.                            */
        vIndex = vld1_u8(JPEGF_ARRNATURAL + (i * 8));
        vIndexSecond = vsub_u8(vIndex, vdup_n_u8(32));
        vLowBytes = vtbx4_u8(vtbl4_u8(tblLowFirst, vIndex), tblLowSecond, vIndexSecond);
        vHighBytes = vtbx4_u8(vtbl4_u8(tblHighFirst, vIndex), tblHighSecond, vIndexSecond);
        vZigzag = vreinterpretq_s16_u16(vorrq_u16(vmovl_u8(vLowBytes), vshlq_n_u16(vmovl_u8(vHighBytes), 8)));
        vst1q_s16(arrZigzagOut + (i * 8), vZigzag);

        /* Which of the eight are not zero, as a byte each holding its bit   */
        /* weight (0xFF or 0, narrowed, masked by the weights).              */
        arrMasked[i] = vand_u8(vmovn_u16(vmvnq_u16(vceqq_s16(vZigzag, vdupq_n_s16(0)))), vWeights);
    }

    /* THE MASK: three rounds of pairwise sums fold each group's eight    */
    /* weighted bytes into one byte, group i in lane i -- so the eight    */
    /* lanes, read as two little-endian words, are positions 0..31 and    */
    /* 32..63, one bit each.  The DC's bit is cleared: only the AC walk   */
    /* reads the mask.                                                    */
    vSum = vpadd_u8(vpadd_u8(vpadd_u8(arrMasked[0], arrMasked[1]), vpadd_u8(arrMasked[2], arrMasked[3])),
                    vpadd_u8(vpadd_u8(arrMasked[4], arrMasked[5]), vpadd_u8(arrMasked[6], arrMasked[7])));
    *puMaskLow = vget_lane_u32(vreinterpret_u32_u8(vSum), 0) & ~1U;
    *puMaskHigh = vget_lane_u32(vreinterpret_u32_u8(vSum), 1);
}
#endif

/*----------------------------------------------------------------------------*/
/* JPEGF_PrepareTables:                                                       */
/*                                                                            */
/* Makes everything an encode needs that depends only on the quality: the     */
/* Annex K quantisation tables scaled as IJG scales them (below 50, 5000 /    */
/* quality percent; from 50, 200 - 2 x quality), clamped to 1..255 and kept   */
/* in zig-zag order for the DQT; their reciprocal divisors with the AAN scale */
/* and the DCT's gain folded in, natural order; the four Huffman tables'      */
/* codes; and the bit-length table.  Made once per quality and only read      */
/* after, so one set serves every frame.                                      */
/*                                                                            */
/* Arguments:                                                                 */
/*     iQuality : 1..100.                                                     */
/*     pTables  : the record to fill.                                         */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when made; FALSE for a quality outside the range or a null  */
/*           record.                                                          */
/*----------------------------------------------------------------------------*/
int JPEGF_PrepareTables(int iQuality, JPEGF_strctTables *pTables)
{
    const int *piBase;
    int iScale;
    int iStep;
    int iValue;
    int iBits;
    int t;
    int k;
    int n;

    if (pTables == 0 || iQuality < JPEG_QUALITY_MIN || iQuality > JPEG_QUALITY_MAX)
    {   /* Nothing to fill, or a quality the scale does not define. */
        return(FALSE);
    }

    /* Everything starts at zero -- a Huffman symbol a table does not   */
    /* carry keeps length 0 -- and the quality is recorded with the     */
    /* tables made for it.                                              */
    memset(pTables, 0, sizeof(*pTables));
    pTables->JPEGF_iQuality = iQuality;

    /* IJG's quality scale, in percent of the Annex K tables. */
    if (iQuality < 50)
    {   /* Low quality: the tables multiplied up. */
        iScale = 5000 / iQuality;
    }
    else
    {   /* 50 and up: the tables scaled down toward 1. */
        iScale = 200 - (iQuality * 2);
    }

    for (t = 0; t < JPEGF_TABLES; t++)
    {   /* One table set per iteration: luma, then chroma. */
        piBase = JPEG_arrQuantLumaBase;

        if (t == 1)
        {   /* The chroma set. */
            piBase = JPEG_arrQuantChromaBase;
        }

        for (n = 0; n < JPEGF_BLOCK_SAMPLES; n++)
        {   /* One natural position per iteration: its step, rounded and   */
            /* clamped to what an 8-bit DQT entry can carry, then its      */
            /* reciprocal divisor -- step x AAN scale x the DCT's gain.    */
            iStep = ((piBase[n] * iScale) + 50) / 100;

            if (iStep < 1)
            {   /* Never a zero step. */
                iStep = 1;
            }

            if (iStep > 255)
            {   /* Never past an 8-bit entry. */
                iStep = 255;
            }

            /* Its reciprocal divisor, worked in double and stored as       */
            /* float: JPEGF_ARRAANSCALE holds the scale times               */
            /* JPEGF_AAN_SCALE_ONE, which the numerator divides back out.   */
            pTables->JPEGF_arrRecip[t][n] = (float)((double)JPEGF_AAN_SCALE_ONE
                / ((double)iStep * (double)JPEGF_ARRAANSCALE[n] * (double)JPEGF_DCT_GAIN));

            for (k = 0; k < JPEGF_BLOCK_SAMPLES; k++)
            {   /* Find this natural position's zig-zag slot for the DQT copy. */
                if (JPEGF_ARRNATURAL[k] == n)
                {   /* Found: the step in its zig-zag place. */
                    pTables->JPEGF_arrQuantZigzag[t][k] = (uint8_t)iStep;
                }
            }
        }
    }

    /* The four Huffman tables, Annex K's luma and chroma DC and AC. */
    Jpegf_BuildHuffman(JPEG_arrDcLumaBits, JPEG_arrDcLumaVals, (int)sizeof(JPEG_arrDcLumaVals),
                       pTables->JPEGF_arrDcCode[0], pTables->JPEGF_arrDcSize[0]);
    Jpegf_BuildHuffman(JPEG_arrDcChromaBits, JPEG_arrDcChromaVals, (int)sizeof(JPEG_arrDcChromaVals),
                       pTables->JPEGF_arrDcCode[1], pTables->JPEGF_arrDcSize[1]);
    Jpegf_BuildHuffman(JPEG_arrAcLumaBits, JPEG_arrAcLumaVals, (int)sizeof(JPEG_arrAcLumaVals),
                       pTables->JPEGF_arrAcCode[0], pTables->JPEGF_arrAcSize[0]);
    Jpegf_BuildHuffman(JPEG_arrAcChromaBits, JPEG_arrAcChromaVals, (int)sizeof(JPEG_arrAcChromaVals),
                       pTables->JPEGF_arrAcCode[1], pTables->JPEGF_arrAcSize[1]);

    /* The bit-length table: each value's JPEG size category, so the    */
    /* entropy coder finds it by one look-up rather than by counting.   */
    for (iValue = 0; iValue < JPEGF_BITS_RANGE; iValue++)
    {   /* One value per iteration: its bit length, counted. */
        iBits = 0;

        while ((iValue >> iBits) != 0)
        {   /* One more bit holds a set bit. */
            iBits++;
        }

        /* The count is the value's size; 0 for 0. */
        pTables->JPEGF_arrBits[iValue] = (uint8_t)iBits;
    }

    /* The tables are ready. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* JPEGF_TryEncodeSizes:                                                      */
/*                                                                            */
/* Every buffer JPEGF_TryEncodeRows needs for a picture of this size: the     */
/* rows of MCUs (the length of the row offset and length arrays), each full   */
/* plane, each reduced chroma plane, the blocks of one MCU row (the block     */
/* buffer holds that many times 64 samples, the mask buffer twice that many   */
/* words), and an output size that always suffices -- the header's bound,     */
/* every block's worst case, and each row's padding and marker.               */
/*                                                                            */
/* Arguments:                                                                 */
/*     iWidth        : the picture's width, 1..JPEGF_MAX_SIDE.                */
/*     iHeight       : its height, likewise.                                  */
/*     piRows        : the MCU rows.                                          */
/*     piPlaneBytes  : each full plane's bytes (Y, Cb, Cr).                   */
/*     piChromaBytes : each reduced chroma plane's bytes.                     */
/*     piBlockCount  : the blocks of one MCU row.                             */
/*     piOutputBound : the output that always suffices.                       */
/*     sReason       : why not, on a refusal.                                 */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE with every size set; FALSE for a null size output, a size   */
/*           outside the range, or one whose buffers would pass the largest   */
/*           int.                                                             */
/*----------------------------------------------------------------------------*/
int JPEGF_TryEncodeSizes(int iWidth, int iHeight, int *piRows, int *piPlaneBytes, int *piChromaBytes,
    int *piBlockCount, int *piOutputBound, char sReason[])
{
    long long llBound;
    int iMcuAcross;
    int iRows;

    if (piRows == 0 || piPlaneBytes == 0 || piChromaBytes == 0 || piBlockCount == 0 || piOutputBound == 0)
    {   /* Nowhere to say the sizes. */
        Jpegf_SetReason(sReason, IMG_REASON_BYTES, "JPEG fast: a size output is missing");
        return(FALSE);
    }

    if (iWidth < 1 || iHeight < 1 || iWidth > JPEGF_MAX_SIDE || iHeight > JPEGF_MAX_SIDE)
    {   /* A size the frame header cannot carry. */
        Jpegf_SetReason(sReason, IMG_REASON_BYTES, "JPEG fast: the picture's size is outside 1..65535");
        return(FALSE);
    }

    /* The MCU grid, partial MCUs at the right and bottom included. */
    iMcuAcross = (iWidth + JPEGF_MCU_SIZE - 1) / JPEGF_MCU_SIZE;
    iRows = (iHeight + JPEGF_MCU_SIZE - 1) / JPEGF_MCU_SIZE;

    /* The output's bound, in 64 bits so its size can be checked. */
    llBound = (long long)JPEG_ENCODE_HEADER_BOUND
        + ((long long)iRows * (((long long)iMcuAcross * JPEGF_BLOCKS_PER_MCU * JPEG_ENCODE_BLOCK_BOUND)
                               + JPEGF_ROW_TAIL_BOUND))
        + JPEGF_MARKER_BYTES;

    if (llBound > 0x7FFFFFFFLL || (long long)iWidth * (long long)iHeight > 0x7FFFFFFFLL)
    {   /* Buffers past the largest int: refused rather than sized wrongly. */
        Jpegf_SetReason(sReason, IMG_REASON_BYTES, "JPEG fast: the picture is too large for its buffers");
        return(FALSE);
    }

    /* The sizes. */
    *piRows = iRows;
    *piPlaneBytes = iWidth * iHeight;
    *piChromaBytes = ((iWidth + 1) / 2) * ((iHeight + 1) / 2);
    *piBlockCount = iMcuAcross * JPEGF_BLOCKS_PER_MCU;
    *piOutputBound = (int)llBound;

    /* Every size stated. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* JPEGF_TryEncodeRows:                                                       */
/*                                                                            */
/* One frame.  Each row of MCUs whose pixels changed (pbRowChanged), or every */
/* row when there is no last frame (pPrev null) or no change list, is taken   */
/* through the stages -- color, reduction, load, DCT, quantiser, entropy      */
/* coding -- and its bytes written; every other row's bytes are copied from   */
/* the last frame's file, which the caller keeps (the file this function      */
/* wrote last time, with its row offsets and lengths).  Rows are written in   */
/* order after the header, each but the last followed by its restart marker,  */
/* and this frame's row offsets and lengths are stated for the next frame to  */
/* copy from.  The last frame's file must be the same size and quality --     */
/* the caller passes none after either changes.                               */
/*                                                                            */
/* The output may be any size: when a row will not fit, the encode stops      */
/* with *pbOverflow TRUE, and a buffer of JPEGF_TryEncodeSizes' bound always  */
/* fits.  The last frame's file is only read, so it must not be the output.   */
/*                                                                            */
/* Arguments:                                                                 */
/*     pRgb          : the picture, R, G, B a byte each, iWidth * iHeight     */
/*                     pixels (three times as many bytes).                    */
/*     iWidth        : its width.                                             */
/*     iHeight       : its height.                                            */
/*     pTables       : the quality's tables (JPEGF_PrepareTables).            */
/*     pbRowChanged  : per MCU row, non-zero when its pixels changed; null    */
/*                     for every row.                                         */
/*     pPlaneY       : the full luma plane, iPlaneBytes or more.              */
/*     pPlaneCb      : the full Cb plane, likewise.                           */
/*     pPlaneCr      : the full Cr plane, likewise.                           */
/*     iPlaneBytes   : each full plane's length.                              */
/*     pChromaCb     : the reduced Cb plane, iChromaBytes or more.            */
/*     pChromaCr     : the reduced Cr plane, likewise.                        */
/*     iChromaBytes  : each reduced plane's length.                           */
/*     pBlocks       : one MCU row's blocks, iBlockCount x 64 samples.        */
/*     pMasks        : their non-zero masks, iBlockCount x 2 words.           */
/*     iBlockCount   : the blocks those two hold room for.                    */
/*     pPrev         : the last frame's file, or null for none.               */
/*     aiPrevOffset  : its rows' offsets in it (when pPrev is not null),      */
/*                     trusted: pPrev's own length is not given, so no row    */
/*                     can be checked against it.                             */
/*     aiPrevLength  : its rows' lengths, markers not included; a negative    */
/*                     one, copied for a row, is refused.                     */
/*     mbufOut       : this frame's file.                                     */
/*     aiRowOffset   : this frame's rows' offsets in mbufOut.                 */
/*     aiRowLength   : their lengths, markers not included.                   */
/*     piOutLength   : the file's length.                                     */
/*     piRowsCoded   : how many rows were coded (the rest copied).            */
/*     pbOverflow    : TRUE when the refusal is that mbufOut is too small.    */
/*     sReason       : why not, on a refusal.                                 */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE with a complete file in mbufOut; FALSE for a missing        */
/*           output or buffer, a size refused, a working buffer too short,    */
/*           a negative last-frame row length, or an output too small         */
/*           (pbOverflow TRUE for that last case alone).                      */
/*----------------------------------------------------------------------------*/
int JPEGF_TryEncodeRows(uint8_t *pRgb, int iWidth, int iHeight, const JPEGF_strctTables *pTables,
    const uint8_t *pbRowChanged, uint8_t *pPlaneY, uint8_t *pPlaneCb, uint8_t *pPlaneCr, int iPlaneBytes,
    uint8_t *pChromaCb, uint8_t *pChromaCr, int iChromaBytes, int16_t *pBlocks, uint32_t *pMasks,
    int iBlockCount, const uint8_t *pPrev, const int *aiPrevOffset, const int *aiPrevLength,
    IMG_strctBytes mbufOut, int *aiRowOffset, int *aiRowLength, int *piOutLength,
    int *piRowsCoded, int *pbOverflow, char sReason[])
{
    uint8_t *pOut;
    int iOutCapacity;
    Jpegf_strctBits bits;
    uint8_t *pEnd;
    uint8_t *pRowStart;
    int16_t *pBlock;
    int aiPred[3];
    int iRows;
    int iPlaneNeeded;
    int iChromaNeeded;
    int iBlocksNeeded;
    int iBound;
    int iMcuAcross;
    int iChromaW;
    int iChromaH;
    int iHeader;
    int iRowY;
    int iRowPixels;
    int iChromaRowY;
    int iChromaRows;
    int iBlockX;
    int iBlockY;
    int iPlaneW;
    int iPlaneH;
    int iTable;
    int iComponent;
    int iRowsCoded;
    int bCode;
    int r;
    int x;
    int b;
    int i;
#if defined(DEBUG) && DEBUG
    int64_t lMarkNs;
#endif

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pOut = mbufOut.IMGBY_pData;
    iOutCapacity = mbufOut.IMGBY_iCount;

    if (pbOverflow == 0 || piOutLength == 0 || piRowsCoded == 0)
    {   /* Nowhere to say the result: nothing done. */
        Jpegf_SetReason(sReason, IMG_REASON_BYTES, "JPEG fast: a result output is missing");
        return(FALSE);
    }

    /* Nothing said yet: no overflow, no file, no rows. */
    *pbOverflow = FALSE;
    *piOutLength = 0;
    *piRowsCoded = 0;

    if (pRgb == 0 || pTables == 0 || pPlaneY == 0 || pPlaneCb == 0 || pPlaneCr == 0 || pChromaCb == 0
        || pChromaCr == 0 || pBlocks == 0 || pMasks == 0 || pOut == 0 || aiRowOffset == 0 || aiRowLength == 0
        || (pPrev != 0 && (aiPrevOffset == 0 || aiPrevLength == 0)))
    {   /* A buffer the encode needs is missing. */
        Jpegf_SetReason(sReason, IMG_REASON_BYTES, "JPEG fast: a buffer is missing");
        return(FALSE);
    }

    /* What this size needs, checked against what was given -- each buffer   */
    /* the size needed or larger.                                            */
    if (!JPEGF_TryEncodeSizes(iWidth, iHeight, &iRows, &iPlaneNeeded, &iChromaNeeded, &iBlocksNeeded, &iBound,
                              sReason))
    {   /* A size the encoder refuses; the reason is set. */
        return(FALSE);
    }

    if (iPlaneBytes < iPlaneNeeded || iChromaBytes < iChromaNeeded || iBlockCount < iBlocksNeeded)
    {   /* A working buffer shorter than the picture needs. */
        Jpegf_SetReason(sReason, IMG_REASON_BYTES, "JPEG fast: a plane or block buffer is too small");
        return(FALSE);
    }

    /* The geometry the rows walk: the MCUs across, the reduced planes. */
    iMcuAcross = (iWidth + JPEGF_MCU_SIZE - 1) / JPEGF_MCU_SIZE;
    iChromaW = (iWidth + 1) / 2;
    iChromaH = (iHeight + 1) / 2;
    pEnd = pOut + iOutCapacity;

    /* THE HEADER, the same for every frame of this size and quality. */
    iHeader = Jpegf_WriteHeader(pTables, iWidth, iHeight, iMcuAcross, IMG_Bytes(pOut, iOutCapacity));

    if (iHeader == 0)
    {   /* Not even the header fits. */
        *pbOverflow = TRUE;
        Jpegf_SetReason(sReason, IMG_REASON_BYTES, "JPEG fast: the output buffer is too small");
        return(FALSE);
    }

    /* The rows' bytes follow the header; no row coded yet.  The writer's   */
    /* accumulator and count are set at the start of each coded row.        */
    bits.Jpegf_pOut = pOut + iHeader;
    iRowsCoded = 0;

#if defined(DEBUG) && DEBUG
    /* DEBUG: no stage timed yet. */
    lMarkNs = 0;
#endif

    for (r = 0; r < iRows; r++)
    {   /* ONE ROW OF MCUs PER ITERATION: coded or copied, then its marker. */

        /* Where this row's bytes start, recorded for the next frame; the   */
        /* row is coded unless the test below finds it can be copied.       */
        pRowStart = bits.Jpegf_pOut;
        aiRowOffset[r] = (int)(pRowStart - pOut);
        bCode = TRUE;

        if (pPrev != 0 && pbRowChanged != 0 && pbRowChanged[r] == 0)
        {   /* A last frame to copy from, and this row unchanged: copied. */
            bCode = FALSE;
        }

#if defined(DEBUG) && DEBUG
        if (DBGT_bJpegTiming)
        {   /* DEBUG, timing: the row's first stage starts now. */
            lMarkNs = DBGT_NowNs();
        }
#endif

        if (!bCode)
        {   /* UNCHANGED: the last frame's bytes for this row, as they were. */

            /* A negative length is the caller's arrays at fault, not the   */
            /* output's size, so it is refused on its own with overflow     */
            /* left FALSE: no larger output could clear it, and a caller    */
            /* that grows its output on an overflow would retry for ever.   */
            if (aiPrevLength[r] < 0)
            {   /* Not a length: the last frame's row lengths are wrong. */
                Jpegf_SetReason(sReason, IMG_REASON_BYTES, "JPEG fast: a last-frame row length is negative");
                return(FALSE);
            }

            if (pEnd - bits.Jpegf_pOut < aiPrevLength[r] + JPEGF_ROW_TAIL_BOUND)
            {   /* No room for it and the row's end: the output is too   */
                /* small for this frame.                                 */
                *pbOverflow = TRUE;
                Jpegf_SetReason(sReason, IMG_REASON_BYTES, "JPEG fast: the output buffer is too small");
                return(FALSE);
            }

            /* The row's bytes copied whole, from its offset in the last   */
            /* frame's file; the room for its marker was in the test.      */
            memcpy(bits.Jpegf_pOut, pPrev + aiPrevOffset[r], (size_t)aiPrevLength[r]);
            bits.Jpegf_pOut = bits.Jpegf_pOut + aiPrevLength[r];

#if defined(DEBUG) && DEBUG
            if (DBGT_bJpegTiming)
            {   /* DEBUG, timing: the copy's time. */
                DBGT_AddJpegStage(DBGT_JPEG_COPY, &lMarkNs);
            }
#endif
        }
        else
        {   /* CHANGED (or nothing to copy): the row coded. */
            iRowsCoded++;

            /* STAGE 1, COLOR: the row's pixel rows to the three full planes   */
            /* -- sixteen, fewer in a short last row.                          */
            iRowY = r * JPEGF_MCU_SIZE;
            iRowPixels = iHeight - iRowY;

            if (iRowPixels > JPEGF_MCU_SIZE)
            {   /* A full row of MCUs. */
                iRowPixels = JPEGF_MCU_SIZE;
            }

            /* The row's pixels converted -- JpegNeon.c's vector version   */
            /* where it is built, the scalar one otherwise -- each plane   */
            /* written at the row's own place; the count handed over is    */
            /* the row's PIXELS.                                           */
#if JPEGN_NEON_COLOR
            JPEGN_BuildYCbCrPlanes(IMG_Bytes(pRgb + ((size_t)iRowY * (size_t)iWidth * 3U), iRowPixels * iWidth),
                                   pPlaneY + (iRowY * iWidth), pPlaneCb + (iRowY * iWidth), pPlaneCr + (iRowY * iWidth));
#else
            Jpegf_ColorRows(IMG_Bytes(pRgb + ((size_t)iRowY * (size_t)iWidth * 3U), iRowPixels * iWidth),
                            pPlaneY + (iRowY * iWidth), pPlaneCb + (iRowY * iWidth), pPlaneCr + (iRowY * iWidth));
#endif

#if defined(DEBUG) && DEBUG
            if (DBGT_bJpegTiming)
            {   /* DEBUG, timing: the color stage's time. */
                DBGT_AddJpegStage(DBGT_JPEG_COLOR, &lMarkNs);
            }
#endif

            /* STAGE 2, REDUCTION: the chroma planes' rows for this row of   */
            /* MCUs, 2 x 2 -- eight reduced rows from sixteen full ones.     */
            iChromaRowY = r * (JPEGF_MCU_SIZE / 2);
            iChromaRows = (iRowPixels + 1) / 2;

            /* Cb then Cr reduced -- JpegNeon.c's vector reduction where   */
            /* it is built, the scalar one otherwise -- into the reduced   */
            /* planes at this row's place.                                 */
#if JPEGN_NEON_DOWN
            JPEGN_Downsample2x2(pPlaneCb + (iRowY * iWidth), iWidth, iRowPixels, pChromaCb + (iChromaRowY * iChromaW),
                                iChromaW, iChromaRows);
            JPEGN_Downsample2x2(pPlaneCr + (iRowY * iWidth), iWidth, iRowPixels, pChromaCr + (iChromaRowY * iChromaW),
                                iChromaW, iChromaRows);
#else
            Jpegf_Downsample2x2(pPlaneCb + (iRowY * iWidth), iWidth, iRowPixels, pChromaCb + (iChromaRowY * iChromaW),
                                iChromaW, iChromaRows);
            Jpegf_Downsample2x2(pPlaneCr + (iRowY * iWidth), iWidth, iRowPixels, pChromaCr + (iChromaRowY * iChromaW),
                                iChromaW, iChromaRows);
#endif

#if defined(DEBUG) && DEBUG
            if (DBGT_bJpegTiming)
            {   /* DEBUG, timing: the reduction's time. */
                DBGT_AddJpegStage(DBGT_JPEG_DOWNSAMPLE, &lMarkNs);
            }
#endif

            /* STAGE 3, LOAD: every block of the row, in coding order -- per   */
            /* MCU the four luma blocks (left to right, top to bottom), then   */
            /* Cb, then Cr.  A block wholly inside its plane goes to the       */
            /* vector loader where it is built; one at the edge to the         */
            /* scalar one, which repeats the edge.                             */
            for (x = 0; x < iMcuAcross; x++)
            {   /* One MCU per iteration: its six blocks. */
                for (b = 0; b < JPEGF_BLOCKS_PER_MCU; b++)
                {   /* One block per iteration: its plane and position. */
                    pBlock = pBlocks + ((size_t)((x * JPEGF_BLOCKS_PER_MCU) + b) * JPEGF_BLOCK_SAMPLES);

                    if (b < 4)
                    {   /* A luma block: the 2 x 2 of the MCU's sixteen pixels. */
                        iBlockX = (x * 2) + (b & 1);
                        iBlockY = (r * 2) + (b >> 1);
                        iPlaneW = iWidth;
                        iPlaneH = iHeight;
                    }
                    else
                    {   /* A chroma block: the MCU's one, in the reduced plane. */
                        iBlockX = x;
                        iBlockY = r;
                        iPlaneW = iChromaW;
                        iPlaneH = iChromaH;
                    }

#if JPEGF_NEON_LOAD
                    if (((iBlockX + 1) * 8) <= iPlaneW && ((iBlockY + 1) * 8) <= iPlaneH)
                    {   /* Wholly inside: the vector loader. */
                        if (b < 4)
                        {   /* From luma. */
                            Jpegf_LoadBlockNeon(pPlaneY, iPlaneW, iBlockX, iBlockY, pBlock);
                        }
                        else if (b == 4)
                        {   /* From Cb. */
                            Jpegf_LoadBlockNeon(pChromaCb, iPlaneW, iBlockX, iBlockY, pBlock);
                        }
                        else
                        {   /* From Cr. */
                            Jpegf_LoadBlockNeon(pChromaCr, iPlaneW, iBlockX, iBlockY, pBlock);
                        }

                        /* Loaded: the scalar loader below is skipped. */
                        continue;
                    }
#endif

                    /* Otherwise -- a block at the plane's edge, or no vector   */
                    /* loader built -- the scalar loader, which repeats the     */
                    /* edge.                                                    */
                    if (b < 4)
                    {   /* From luma, edges repeated. */
                        Jpegf_LoadBlock(pPlaneY, iPlaneW, iPlaneH, iBlockX, iBlockY, pBlock);
                    }
                    else if (b == 4)
                    {   /* From Cb. */
                        Jpegf_LoadBlock(pChromaCb, iPlaneW, iPlaneH, iBlockX, iBlockY, pBlock);
                    }
                    else
                    {   /* From Cr. */
                        Jpegf_LoadBlock(pChromaCr, iPlaneW, iPlaneH, iBlockX, iBlockY, pBlock);
                    }
                }
            }

#if defined(DEBUG) && DEBUG
            if (DBGT_bJpegTiming)
            {   /* DEBUG, timing: the load's time. */
                DBGT_AddJpegStage(DBGT_JPEG_LOAD, &lMarkNs);
            }
#endif

            /* STAGE 4, DCT: every block of the row, in place. */
            for (i = 0; i < iBlocksNeeded; i++)
            {   /* One block per iteration. */
#if JPEGF_NEON_DCT
                Jpegf_ForwardDctNeon(pBlocks + ((size_t)i * JPEGF_BLOCK_SAMPLES));
#else
                Jpegf_ForwardDct(pBlocks + ((size_t)i * JPEGF_BLOCK_SAMPLES));
#endif
            }

#if defined(DEBUG) && DEBUG
            if (DBGT_bJpegTiming)
            {   /* DEBUG, timing: the DCTs' time. */
                DBGT_AddJpegStage(DBGT_JPEG_DCT, &lMarkNs);
            }
#endif

            /* STAGE 5, QUANTISER: every block into zig-zag order in place,   */
            /* luma's divisors for the first four of each six, chroma's for   */
            /* the last two, the masks beside them.                           */
            for (i = 0; i < iBlocksNeeded; i++)
            {   /* One block per iteration. */
                iTable = 0;

                if ((i % JPEGF_BLOCKS_PER_MCU) >= 4)
                {   /* A chroma block. */
                    iTable = 1;
                }

                /* Quantised in place -- the vector quantiser where it is   */
                /* built -- its two mask words beside it.                   */
#if JPEGF_NEON_QUANT
                Jpegf_QuantizeNeon(pBlocks + ((size_t)i * JPEGF_BLOCK_SAMPLES), pTables->JPEGF_arrRecip[iTable],
                                   pBlocks + ((size_t)i * JPEGF_BLOCK_SAMPLES), pMasks + (i * 2), pMasks + (i * 2) + 1);
#else
                Jpegf_Quantize(pBlocks + ((size_t)i * JPEGF_BLOCK_SAMPLES), pTables->JPEGF_arrRecip[iTable],
                               pBlocks + ((size_t)i * JPEGF_BLOCK_SAMPLES), pMasks + (i * 2), pMasks + (i * 2) + 1);
#endif
            }

#if defined(DEBUG) && DEBUG
            if (DBGT_bJpegTiming)
            {   /* DEBUG, timing: the quantiser's time. */
                DBGT_AddJpegStage(DBGT_JPEG_QUANTIZE, &lMarkNs);
            }
#endif

            /* STAGE 6, ENTROPY: the row's blocks coded in order, the three   */
            /* DC predictors starting at zero (the restart before this row    */
            /* reset them, or this is the first row), the bits padded to a    */
            /* whole byte at the end.                                         */
            aiPred[0] = 0;
            aiPred[1] = 0;
            aiPred[2] = 0;
            bits.Jpegf_uAccumulator = 0U;
            bits.Jpegf_iCount = 0;

            for (i = 0; i < iBlocksNeeded; i++)
            {   /* One block per iteration: its room checked, then coded. */
                if (pEnd - bits.Jpegf_pOut < JPEG_ENCODE_BLOCK_BOUND + JPEGF_ROW_TAIL_BOUND)
                {   /* Not room for this block's worst case and the row's end:   */
                    /* the output is too small for this frame.                   */
                    *pbOverflow = TRUE;
                    Jpegf_SetReason(sReason, IMG_REASON_BYTES, "JPEG fast: the output buffer is too small");
                    return(FALSE);
                }

                /* Its component: luma for the first four of each six, then   */
                /* Cb (component 1), then Cr (2); chroma's tables for both.   */
                iComponent = 0;

                if ((i % JPEGF_BLOCKS_PER_MCU) == 4)
                {   /* Cb. */
                    iComponent = 1;
                }
                else if ((i % JPEGF_BLOCKS_PER_MCU) == 5)
                {   /* Cr. */
                    iComponent = 2;
                }

                /* Its tables: luma's for luma, chroma's for either chroma. */
                iTable = 0;

                if (iComponent > 0)
                {   /* Either chroma component: the chroma tables. */
                    iTable = 1;
                }

                /* Coded, its DC against its own component's predictor. */
                Jpegf_CodeBlock(&bits, pBlocks + ((size_t)i * JPEGF_BLOCK_SAMPLES), pMasks[i * 2], pMasks[(i * 2) + 1],
                                &aiPred[iComponent], pTables, iTable);
            }

            /* The row ends on a byte boundary, padded with ones. */
            Jpegf_PadRow(&bits);

#if defined(DEBUG) && DEBUG
            if (DBGT_bJpegTiming)
            {   /* DEBUG, timing: the entropy coding's time, and the row's   */
                /* blocks counted.                                           */
                DBGT_AddJpegStage(DBGT_JPEG_ENTROPY, &lMarkNs);
                DBGT_lJpegBlocks = DBGT_lJpegBlocks + iBlocksNeeded;
            }
#endif
        }

        /* The row's length, its marker not included, for the next frame. */
        aiRowLength[r] = (int)(bits.Jpegf_pOut - pRowStart);

        if (r < iRows - 1)
        {   /* Not the last row: its restart marker, numbered 0..7 in turn.   */
            /* The room was checked with the row (JPEGF_ROW_TAIL_BOUND).      */
            *bits.Jpegf_pOut = 0xFF;
            bits.Jpegf_pOut++;
            *bits.Jpegf_pOut = (uint8_t)(JPEG_MARKER_RST0 + (r & 7));
            bits.Jpegf_pOut++;
        }
    }

    if (pEnd - bits.Jpegf_pOut < JPEGF_MARKER_BYTES)
    {   /* No room for EOI. */
        *pbOverflow = TRUE;
        Jpegf_SetReason(sReason, IMG_REASON_BYTES, "JPEG fast: the output buffer is too small");
        return(FALSE);
    }

    /* EOI ends the file. */
    *bits.Jpegf_pOut = 0xFF;
    bits.Jpegf_pOut++;
    *bits.Jpegf_pOut = JPEG_MARKER_EOI;
    bits.Jpegf_pOut++;

    /* A complete file: its length and how many rows were coded. */
    *piOutLength = (int)(bits.Jpegf_pOut - pOut);
    *piRowsCoded = iRowsCoded;
    return(TRUE);
}

/* The NEON self-check, DEBUG builds only: a test of a NEON build's vector   */
/* stages on the device, compiled into no release build.                     */
#if defined(DEBUG) && DEBUG

/*----------------------------------------------------------------------------*/
/* JPEGF_CheckNeon:                                                           */
/*                                                                            */
/* The vector load, DCT and quantiser against the scalar ones, on this        */
/* machine -- the screen helper's --neon-check runs it, so a NEON build is    */
/* proven on the device before it is used.  A pseudo-random plane's interior  */
/* blocks are loaded both ways; JPEGF_CHECK_BLOCKS pseudo-random blocks --    */
/* the extremes first -- are transformed both ways and then quantised both    */
/* ways at three qualities (1, 75 and 100, from the coarsest steps to the     */
/* finest), luma's and chroma's divisors in turn, block by block.  Any        */
/* difference in any value, quotient or mask counts its block once.  Built    */
/* in DEBUG builds only.                                                      */
/*                                                                            */
/* Arguments:                                                                 */
/*     None.                                                                  */
/*                                                                            */
/* Returns:                                                                   */
/*     int : the blocks that differed; -1 when no vector stage is built.      */
/*----------------------------------------------------------------------------*/
int JPEGF_CheckNeon(void)
{
#if JPEGF_NEON_LOAD || JPEGF_NEON_DCT || JPEGF_NEON_QUANT
    /* The test plane and the tables are static, kept off the stack   */
    /* (about 8 KB together), so the check is not re-entrant.         */
    static uint8_t arrPlane[64 * 64];
    static JPEGF_strctTables tables;
    int16_t arrScalar[JPEGF_BLOCK_SAMPLES];
    int16_t arrVector[JPEGF_BLOCK_SAMPLES];
    int16_t arrQuotScalar[JPEGF_BLOCK_SAMPLES];
    int16_t arrQuotVector[JPEGF_BLOCK_SAMPLES];
    uint32_t uState;
    uint32_t uLowS;
    uint32_t uHighS;
    uint32_t uLowV;
    uint32_t uHighV;
    int aiQualities[3];
    int iMismatches;
    int iBlock;
    int bDiffers;
    int q;
    int x;
    int y;
    int k;

    /* The generator's start, and the qualities the quantiser is tried at. */
    uState = JPEGF_CHECK_SEED;
    iMismatches = 0;
    aiQualities[0] = 1;
    aiQualities[1] = 75;
    aiQualities[2] = 100;

    /* THE LOADER: a plane of pseudo-random bytes, every interior block of   */
    /* it loaded both ways.                                                  */
    for (k = 0; k < (int)sizeof(arrPlane); k++)
    {   /* One byte per iteration, from a 32-bit linear congruential step. */
        uState = (uState * 1664525U) + 1013904223U;
        arrPlane[k] = (uint8_t)(uState >> 24);
    }

    for (y = 0; y < 8; y++)
    {   /* One block row per iteration. */
        for (x = 0; x < 8; x++)
        {   /* One block per iteration: scalar and vector loads compared. */
            Jpegf_LoadBlock(arrPlane, 64, 64, x, y, arrScalar);
#if JPEGF_NEON_LOAD
            Jpegf_LoadBlockNeon(arrPlane, 64, x, y, arrVector);
#else
            Jpegf_LoadBlock(arrPlane, 64, 64, x, y, arrVector);
#endif

            if (memcmp(arrScalar, arrVector, sizeof(arrScalar)) != 0)
            {   /* The loads differ. */
                iMismatches++;
            }
        }
    }

    for (q = 0; q < 3; q++)
    {   /* One quality per iteration: its tables, then the blocks. */
        JPEGF_PrepareTables(aiQualities[q], &tables);

        for (iBlock = 0; iBlock < JPEGF_CHECK_BLOCKS; iBlock++)
        {   /* One block per iteration: samples, both DCTs, both quantisers. */
            for (k = 0; k < JPEGF_BLOCK_SAMPLES; k++)
            {   /* One sample per iteration: the extremes for the first two   */
                /* blocks (all -128, all 127), pseudo-random after.           */
                uState = (uState * 1664525U) + 1013904223U;

                if (iBlock == 0)
                {   /* The darkest block. */
                    arrScalar[k] = (int16_t)(-JPEGF_LEVEL_SHIFT);
                }
                else if (iBlock == 1)
                {   /* The brightest. */
                    arrScalar[k] = (int16_t)(255 - JPEGF_LEVEL_SHIFT);
                }
                else
                {   /* Any value a sample can have. */
                    arrScalar[k] = (int16_t)((int)(uState >> 24) - JPEGF_LEVEL_SHIFT);
                }
            }

            /* The same block both ways through the DCT. */
            memcpy(arrVector, arrScalar, sizeof(arrScalar));
            Jpegf_ForwardDct(arrScalar);
#if JPEGF_NEON_DCT
            Jpegf_ForwardDctNeon(arrVector);
#else
            Jpegf_ForwardDct(arrVector);
#endif
            bDiffers = (memcmp(arrScalar, arrVector, sizeof(arrScalar)) != 0);

            /* The scalar DCT's output both ways through the quantiser. */
            Jpegf_Quantize(arrScalar, tables.JPEGF_arrRecip[iBlock & 1], arrQuotScalar, &uLowS, &uHighS);
#if JPEGF_NEON_QUANT
            Jpegf_QuantizeNeon(arrScalar, tables.JPEGF_arrRecip[iBlock & 1], arrQuotVector, &uLowV, &uHighV);
#else
            Jpegf_Quantize(arrScalar, tables.JPEGF_arrRecip[iBlock & 1], arrQuotVector, &uLowV, &uHighV);
#endif

            if (memcmp(arrQuotScalar, arrQuotVector, sizeof(arrQuotScalar)) != 0 || uLowS != uLowV || uHighS != uHighV)
            {   /* The quotients or the masks differ. */
                bDiffers = TRUE;
            }

            if (bDiffers)
            {   /* This block counted once, whichever stage differed. */
                iMismatches++;
            }
        }
    }

    /* The blocks that differed. */
    return(iMismatches);
#else
    /* No vector stage in this build: nothing to compare. */
    return(-1);
#endif
}

#endif
