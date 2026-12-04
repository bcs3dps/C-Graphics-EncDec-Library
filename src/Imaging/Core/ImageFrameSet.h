/*----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                           */
/* Copyright (c) 2026 B. C. Services                                          */
/*                                                                            */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for  */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.        */
/*----------------------------------------------------------------------------*/
/* ImageFrameSet.h -- complete animation frames, delays and play count.       */
/*----------------------------------------------------------------------------*/

/* Include once: the guard keeps a second inclusion from declaring the   */
/* record and the operations twice.                                      */
#ifndef FRM_IMAGEFRAMESET_H
#define FRM_IMAGEFRAMESET_H

/* ImageBuffer.h: the IMG_strctBuffer image record each of the public   */
/* record's frame pointers points at.                                   */
#include "ImageBuffer.h"

/*----------------------------------------------------------------------------*/
/* FRM_strctFrameSet:                                                         */
/* A decoded animation -- the composited frames, how long each one stays,     */
/* and how many times the whole thing should play.  The "all frames are the   */
/* same size" and "the two arrays are the same length" invariants are         */
/* checked by FRM_TryValidate; a caller must preserve them when filling the   */
/* record.                                                                    */
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* Loop-count sentinel.  The NETSCAPE2.0 application extension, a             */
/* convention the GIF89a text itself does not hold, encodes "forever"         */
/* as a literal zero, so this constant is that value rather than one          */
/* this library invented -- which is why it is 0 and not something            */
/* more obviously special.                                                    */
/*----------------------------------------------------------------------------*/
#define FRM_LOOP_FOREVER 0    // play endlessly; GIF's own encoding

/*----------------------------------------------------------------------------*/
/* A ceiling on frame count, for the same reason IMG_strctBuffer caps         */
/* its dimensions: a corrupt or malformed file must fail fast rather          */
/* than make the decoder allocate until the process dies.  It bounds          */
/* the count alone: each frame is a whole canvas, so what a set can           */
/* hold is this times the canvas, which nothing here bounds.                  */
/*----------------------------------------------------------------------------*/
#define FRM_MAX_FRAMES 20000  // refuse anything claiming more

/*----------------------------------------------------------------------------*/
/* The animation itself.  Plain public fields, FRM_ group prefix and          */
/* a Hungarian type tag on each, so every name is globally unique and         */
/* greps to exactly one definition.                                           */
/*----------------------------------------------------------------------------*/

/* Frame-set state -- documentation table. Arrays have explicit independent     */
/* lengths so validation can reject mismatches. Borrowed sets may repeat an     */
/* image reference; owned image entries must each own a distinct image. Call    */
/* Init before filling fields, and do not copy an owning record by value.       */
/* Callers guarantee actual readable array/image extents and valid ownership;   */
/* TryValidate checks declared counts and image structure, not allocations.     */
typedef struct FRM_strctFrameSet
{
    IMG_strctBuffer **FRM_ppFrames;  // fully composited frames, all identical in size
    int *FRM_piDelaysMs;             // how long frame i stays, in milliseconds: GIF89a's Delay Time, whose clock starts once the graphic is rendered
    int FRM_iFrameCount;             // initialized/readable frame-pointer entries
    int FRM_iDelayCount;             // initialized/readable delay entries
    int FRM_iLoopCount;              // FRM_LOOP_FOREVER, or a positive play count
    int FRM_bOwnsImages;             // TRUE: Release frees each distinct image entry
    int FRM_bOwnsFrames;             // TRUE: Release frees the frame-pointer array
    int FRM_bOwnsDelays;             // TRUE: Release frees the delay array
    int FRM_bOwnsRecord;             // TRUE: Release also frees this record
} FRM_strctFrameSet;

/*----------------------------------------------------------------------------*/
/* Public operations -- documentation table. Reasons use optional bounded     */
/* caller-owned text storage, as the image validator does. A partial owned    */
/* set must contain only initialized or null slots within FrameCount.         */
/*----------------------------------------------------------------------------*/
void FRM_Init(FRM_strctFrameSet *frm);                                // clear a fresh record; a live owning set must be released before reuse
int FRM_TryValidate(const FRM_strctFrameSet *frmIn, char sReason[]);  // verify frame/delay arrays, each image, matching shape and nonnegative loop count
int FRM_FrameCount(const FRM_strctFrameSet *frmIn);                   // frame-array count from a validated set, or zero for a null/absent frame array
void FRM_Release(FRM_strctFrameSet **ppFrm);                          // release flagged images/arrays/record and null the slot; safe twice or with a null slot

#endif
