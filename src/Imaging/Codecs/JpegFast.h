/*----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                           */
/* Copyright (c) 2026 B. C. Services                                          */
/*                                                                            */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for  */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.        */
/*----------------------------------------------------------------------------*/
/* JpegFast.h -- the screen camera's fast JPEG encoder: changed rows only.    */
/*----------------------------------------------------------------------------*/
/* WHAT IT IS.  A baseline JPEG encoder made for one job: a user interface's  */
/* screen, sent as MJPEG, again and again, where most of each new frame is    */
/* the same as the last.  It is SEPARATE from JpegCodec.c's encoder, which    */
/* stays the general one (the same bytes as the imaging library's) for every  */
/* other caller; nothing here changes what JpegCodec.c writes.                */
/*                                                                            */
/* HOW IT IS FAST, and what each choice gives up:                             */
/*   - CHANGED ROWS ONLY.  The file carries a restart marker after every row  */
/*     of MCUs (DRI = the MCUs in a row), which makes each row's entropy-     */
/*     coded bytes stand alone: no DC prediction or bit position crosses a    */
/*     marker.  So a row whose pixels did not change is not converted,        */
/*     transformed or coded at all -- its bytes are copied from the last      */
/*     frame's file.  The cost is two marker bytes a row, and one padding     */
/*     byte at most.                                                          */
/*   - THE FAST DCT.  The AAN (Arai, Agui, Nakajima) transform of IJG's       */
/*     jfdctfst.c, five multiplies an eight-point pass instead of twelve,     */
/*     its multiplies in Q15 so 16-bit lanes hold everything; its scale       */
/*     factors are folded into the quantiser's divisors.  Less accurate than  */
/*     JpegCodec.c's IJG "islow" transform -- invisible on a flat UI.         */
/*   - THE QUANTISER BY RECIPROCAL, UNCORRECTED.  Each coefficient times the  */
/*     divisor's float reciprocal, rounded half away from zero; no integer    */
/*     check afterwards, so a quotient may be one off where the product lands */
/*     within a rounding error of a half.  Reordered to zig-zag in the same   */
/*     loop, which also records which coefficients are not zero.              */
/*   - THE ENTROPY CODER WALKS THE NON-ZERO MASK.  Runs of zeros are skipped  */
/*     by finding the next set bit, not by testing each coefficient.          */
/*   - 4:2:0 color only, three components, 8-bit samples: what a screen       */
/*     camera sends.                                                          */
/*                                                                            */
/* NEON.  Where the compiler targets ARM NEON the block load, the DCT and the */
/* quantiser run vector code, and the color conversion and chroma reduction   */
/* use JpegNeon.c's.  Each is switched off by its own define, or all of them  */
/* by JPEG_NO_NEON; switched off, the scalar code below runs.  The vector     */
/* code computes the scalar code's exact results (the same Q15 multiplies,    */
/* the same float products), and JPEGF_CheckNeon compares the two on the      */
/* device in a DEBUG build (it is compiled into no release build).            */
/*                                                                            */
/* BUFFERS.  The caller owns every buffer, each the size JPEGF_TryEncodeSizes */
/* states or larger; an encode allocates nothing.                             */
/*----------------------------------------------------------------------------*/

/* Included once. */
#ifndef JPEGF_JPEGFAST_H
#define JPEGF_JPEGFAST_H

/* The fixed-width integer types of the declarations below, and the   */
/* memory buffer records a caller's buffers travel in.                */
#include <stdint.h>
#include "../Core/ImageBuffer.h"

/*----------------------------------------------------------------------------*/
/* The NEON switches -- documentation table.  JPEG_NO_NEON, defined on the    */
/* compiler's command line (-DJPEG_NO_NEON), turns every vector stage off,    */
/* JpegNeon.c's too.                                                          */
/*----------------------------------------------------------------------------*/
#if defined(__ARM_NEON) && !defined(JPEG_NO_NEON)
#define JPEGF_NEON (1)                       // the compiler targets NEON and the vector path is not switched off
#else
#define JPEGF_NEON (0)                       // no NEON: every stage of this encoder scalar
#endif

#if JPEGF_NEON && !defined(JPEG_NO_NEON_FASTLOAD)
#define JPEGF_NEON_LOAD (1)                  // an interior block is loaded into 16-bit lanes by vector code (edge blocks keep the scalar clamp)
#else
#define JPEGF_NEON_LOAD (0)                  // every block loaded by the scalar loader
#endif

#if JPEGF_NEON && !defined(JPEG_NO_NEON_FASTDCT)
#define JPEGF_NEON_DCT (1)                   // the fast DCT runs in 16-bit lanes, a block a call
#else
#define JPEGF_NEON_DCT (0)                   // the fast DCT runs the scalar passes
#endif

#if JPEGF_NEON && !defined(JPEG_NO_NEON_FASTQUANT)
#define JPEGF_NEON_QUANT (1)                 // the reciprocal quantiser runs in float lanes, then the scalar reorder
#else
#define JPEGF_NEON_QUANT (0)                 // the reciprocal quantiser runs one coefficient at a time
#endif

/*----------------------------------------------------------------------------*/
/* The encoder's shape -- documentation table.                                */
/*----------------------------------------------------------------------------*/
#define JPEGF_MCU_SIZE (16)                  // pixels across and down one MCU at 4:2:0: four luma blocks and one of each chroma
#define JPEGF_BLOCKS_PER_MCU (6)             // the blocks one MCU codes: Y0 Y1 Y2 Y3 Cb Cr, in that order
#define JPEGF_BLOCK_SAMPLES (64)             // samples (and coefficients) in one 8 x 8 block
#define JPEGF_TABLES (2)                     // quantisation and Huffman table sets: 0 luma, 1 chroma
#define JPEGF_BITS_RANGE (2048)              // values whose bit length the table holds: 0..2047, enough for a DC difference (11 bits); larger values are clamped first
#define JPEGF_MAX_SIDE (65535)               // the largest width or height a baseline frame header can carry

/*----------------------------------------------------------------------------*/
/* JPEGF_strctTables:                                                         */
/* Everything an encode needs that depends only on the quality: the two       */
/* quantisation tables as the file states them, the quantiser's reciprocals,  */
/* the four Huffman tables' codes, and a bit-length table.  Made once by      */
/* JPEGF_PrepareTables and only read by every encode after.                   */
/*----------------------------------------------------------------------------*/
typedef struct JPEGF_strctTables
{
    int JPEGF_iQuality;                                               // the quality the tables were made for, JPEG_QUALITY_MIN..JPEG_QUALITY_MAX
    uint8_t JPEGF_arrQuantZigzag[JPEGF_TABLES][JPEGF_BLOCK_SAMPLES];  // each table's 64 quantisation steps in zig-zag order, as the DQT segment writes them: the decoder's view
    float JPEGF_arrRecip[JPEGF_TABLES][JPEGF_BLOCK_SAMPLES];          // each coefficient's reciprocal divisor in NATURAL order: 1 / (step x the AAN scale of its row and column x 8, the fast DCT's gain)
    uint16_t JPEGF_arrDcCode[JPEGF_TABLES][16];                       // the DC Huffman code for each bit length 0..11 (12..15 unused), luma then chroma
    uint8_t JPEGF_arrDcSize[JPEGF_TABLES][16];                        // that code's length in bits
    uint16_t JPEGF_arrAcCode[JPEGF_TABLES][256];                      // the AC Huffman code for each run/size symbol (run in the high four bits)
    uint8_t JPEGF_arrAcSize[JPEGF_TABLES][256];                       // that code's length in bits; 0 for a symbol the standard table does not carry
    uint8_t JPEGF_arrBits[JPEGF_BITS_RANGE];                          // the bit length of 0..2047 (0 for 0): a value's JPEG "size" category by one look-up
} JPEGF_strctTables;

/*----------------------------------------------------------------------------*/
/* The functions -- documentation table.                                      */
/*----------------------------------------------------------------------------*/
int JPEGF_PrepareTables(int iQuality, JPEGF_strctTables *pTables);  // the tables for one quality; FALSE for a quality outside 1..100 or a null record
int JPEGF_TryEncodeSizes(int iWidth, int iHeight, int *piRows, int *piPlaneBytes, int *piChromaBytes,
    int *piBlockCount, int *piOutputBound, char sReason[]); // every buffer's size for a frame of this size, and the MCU rows
int JPEGF_TryEncodeRows(uint8_t *pRgb, int iWidth, int iHeight, const JPEGF_strctTables *pTables,
    const uint8_t *pbRowChanged, uint8_t *pPlaneY, uint8_t *pPlaneCb, uint8_t *pPlaneCr, int iPlaneBytes,
    uint8_t *pChromaCb, uint8_t *pChromaCr, int iChromaBytes, int16_t *pBlocks, uint32_t *pMasks,
    int iBlockCount, const uint8_t *pPrev, const int *aiPrevOffset, const int *aiPrevLength,
    IMG_strctBytes mbufOut, int *aiRowOffset, int *aiRowLength, int *piOutLength,
    int *piRowsCoded, int *pbOverflow, char sReason[]);  // one frame: changed rows coded, the rest copied from the last frame's file
/* The NEON self-check, DEBUG builds only. */
#if defined(DEBUG) && DEBUG
int JPEGF_CheckNeon(void);                               // the vector load, DCT and quantiser against the scalar ones: the blocks that differed, -1 with none built
#endif

#endif
