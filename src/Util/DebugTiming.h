/*----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                           */
/* Copyright (c) 2026 B. C. Services                                          */
/*                                                                            */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for  */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.        */
/*----------------------------------------------------------------------------*/
/* DebugTiming.h -- DEBUG builds only: the screen encoder's per-stage times,  */
/* switched on by the screen helper's --timing and read out by it.            */
/*----------------------------------------------------------------------------*/
/* WHAT IT IS FOR.  The helper's --timing reports one figure for a frame's    */
/* whole encode.  Where inside the encode that time goes -- the color         */
/* conversion, the chroma reduction, loading the 8 x 8 blocks, the DCT, the   */
/* quantiser, the entropy coding, the copying of unchanged rows -- decides    */
/* which part is worth making faster, so the encoder (JpegFast.c) adds each   */
/* stage's time to a counter here while the switch is on, and the helper      */
/* prints the counters beside its own figure.                                 */
/*                                                                            */
/* WHY THESE ARE GLOBALS, AND HERE.  A value that exists only to debug is     */
/* the one kind of global this library keeps: it lives in a DEBUG-only file   */
/* of its own -- not in the module that uses it, not in the program's start   */
/* -- and is set and read directly, every line that touches it inside a       */
/* DEBUG test.  So the encoder's interface carries no timing argument, and a  */
/* release build carries none of this: neither the counters nor a single      */
/* clock read in the encoder.                                                 */
/*                                                                            */
/* EACH STAGE TIMED OVER A WHOLE ROW, NEVER ONE BLOCK AT A TIME.  The         */
/* encoder runs each stage over every block of an MCU row before the next     */
/* stage starts, so a stage is timed once a row: about two hundred blocks     */
/* between two clock reads on a screen about 530 pixels wide.  Timing each    */
/* block, or a sample of blocks, does not work on the printer, whose clock    */
/* read is a system call costing more than a block's DCT -- the reads would   */
/* swamp what they measure.  Every block is in a figure,                      */
/* nothing is scaled up, and each stage counts its own reads so their cost    */
/* comes off exactly (DBGT_EstimateJpegStageNs).                              */
/*                                                                            */
/* ONE THREAD.  Only the screen helper sets the switch, and the helper is     */
/* one thread, so the counters take no lock.  In the main program the switch  */
/* stays off and nothing here is touched.                                     */
/*----------------------------------------------------------------------------*/

/* The header's once-only guard. */
#ifndef DBGT_DEBUGTIMING_H
#define DBGT_DEBUGTIMING_H

#if defined(DEBUG) && DEBUG

/* The fixed-width integers the counters are kept in. */
#include <stdint.h>

/*----------------------------------------------------------------------------*/
/* The encoder's timed stages -- documentation table.  Each is an index into  */
/* DBGT_arrJpegStageNs and DBGT_arrJpegStageReads.                            */
/*----------------------------------------------------------------------------*/
#define DBGT_JPEG_COLOR (0)                  // RGB to the Y, Cb and Cr planes, a changed row's sixteen pixel rows at a time
#define DBGT_JPEG_DOWNSAMPLE (1)             // the chroma planes reduced 2 x 2 (4:2:0), a changed row at a time
#define DBGT_JPEG_LOAD (2)                   // a changed row's blocks loaded from their planes, level-shifted
#define DBGT_JPEG_DCT (3)                    // their forward DCTs
#define DBGT_JPEG_QUANTIZE (4)               // their quantisation into zig-zag order, the non-zero mask with it
#define DBGT_JPEG_ENTROPY (5)                // their Huffman coding, the row's padding included (its restart marker, written after, is in no stage)
#define DBGT_JPEG_COPY (6)                   // an unchanged row's bytes copied from the last frame's file (its marker, written after, is in no stage)
#define DBGT_JPEG_STAGES (7)                 // how many stages there are: the length of the two stage arrays

/*----------------------------------------------------------------------------*/
/* The shared DEBUG globals -- documentation table.  True shared globals,     */
/* defined once in DebugTiming.c.                                             */
/*----------------------------------------------------------------------------*/
extern int DBGT_bJpegTiming;                              // TRUE while the encoder times its stages: set by the screen helper's --timing, never by the programs
extern int64_t DBGT_arrJpegStageNs[DBGT_JPEG_STAGES];     // the raw nanoseconds timed in each stage since DBGT_ClearJpeg, by DBGT_JPEG_ index
extern int64_t DBGT_arrJpegStageReads[DBGT_JPEG_STAGES];  // the times each stage was timed (one clock read each) since DBGT_ClearJpeg: its raw figure holds that many reads' cost
extern int64_t DBGT_lClockReads;                          // every clock read DBGT_NowNs has made since DBGT_ClearJpeg: the timing's whole cost is this times DBGT_ClockReadNs
extern int64_t DBGT_lJpegBlocks;                          // the 8 x 8 blocks the encoder has coded since DBGT_ClearJpeg (copied rows' blocks not counted)

/* The module's functions -- documentation table. */
int64_t DBGT_NowNs(void);                                       // the monotonic clock in nanoseconds, the read counted
void DBGT_AddJpegStage(int iStage, int64_t *plMarkNs);          // the time since the mark added to a stage, the mark moved to now
void DBGT_ClearJpeg(void);                                      // every stage counter, the block count and the read counts back to zero
int64_t DBGT_ClockReadNs(void);                                 // what one clock read costs, measured now, in nanoseconds
int64_t DBGT_EstimateJpegStageNs(int iStage, int64_t lClockNs); // a stage's time since the clear, its own reads' cost taken off

#endif

#endif
