/*----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                           */
/* Copyright (c) 2026 B. C. Services                                          */
/*                                                                            */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for  */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.        */
/*----------------------------------------------------------------------------*/
/* ByteWriter.h -- an encoder's output buffer: owned and growing, or fixed    */
/* over a caller's buffer.                                                    */
/*----------------------------------------------------------------------------*/

/* Include once: the guard keeps a second inclusion from declaring the   */
/* record and the operations twice.                                      */
#ifndef BYTEW_BYTEWRITER_H
#define BYTEW_BYTEWRITER_H

/* stdint.h: fixed-width bytes and 32-bit values, the same on every target;    */
/* ImageBuffer.h: the IMG_strctBytes memory buffer a caller's buffer travels   */
/* in.                                                                         */
#include <stdint.h>
#include "ImageBuffer.h"

/*----------------------------------------------------------------------------*/
/* BYTEW_strctWriter:                                                         */
/* An append-only byte buffer: self-growing, or -- made by BYTEW_OverBuffer   */
/* -- fixed over a caller's buffer, refusing a write past its end. The        */
/* length and capacity invariant is the whole contract; breaking it would     */
/* invalidate every encoder's writes.                                         */
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* The buffer and how much of it is live.  BYTEW_iCapacity is                 */
/* the CAPACITY; BYTEW_iCount is the LENGTH.  Everything at or past           */
/* BYTEW_iCount is stale or uninitialized and must never be handed out.       */
/*----------------------------------------------------------------------------*/

/* Writer state -- documentation table. Change it only through these        */
/* operations. The buffer belongs to this record until Release; copying a   */
/* live record by value would duplicate ownership and is not allowed.       */
typedef struct BYTEW_strctWriter
{
    uint8_t *BYTEW_pBuffer;  // grows by doubling, by half the gap left near the signed ceiling (never when BYTEW_bFixed); tail is stale/uninitialized; owned here (the caller's when BYTEW_bFixed), null after Release
    int BYTEW_iCapacity;     // allocated byte extent; never use this as output length
    int BYTEW_iCount;        // bytes actually written so far
    int BYTEW_bFixed;        // TRUE for a writer over a caller's buffer (BYTEW_OverBuffer): it never grows and Release never frees the buffer
    int BYTEW_bOverflow;     // TRUE once a fixed writer refused a write for want of room -- how a caller tells that refusal from any other
} BYTEW_strctWriter;

/*-----------------------------------------------------------------------------*/
/* Public operations -- documentation table. Check every write's result:       */
/* C reports failures instead of throwing. Init needs no prior field values,   */
/* but must not overwrite a live writer; Release it first. A never-initialized */
/* record must be zeroed before Release. One writer is used by one thread at   */
/* a time. Returned copies belong to the caller.                               */
/*-----------------------------------------------------------------------------*/
int BYTEW_Init(BYTEW_strctWriter *bw, int iInitialCapacity);             // allocate an empty writer, using the default for a nonpositive hint
int BYTEW_OverBuffer(BYTEW_strctWriter *bw, IMG_strctBytes mbufBuffer);  // an empty writer over the caller's buffer, which it never grows or frees
int BYTEW_Length(const BYTEW_strctWriter *bw);                           // live output length, or zero for a null/released record
uint8_t *BYTEW_Buffer(const BYTEW_strctWriter *bw);                      // borrowed live view; only Length bytes may be read; invalid after growth or Release
int BYTEW_ToArray(const BYTEW_strctWriter *bw, uint8_t **ppDataOut,
                  int *piLengthOut);                                                            // copy live bytes into caller-owned malloc memory, reporting exact logical length
int BYTEW_WriteU8(BYTEW_strctWriter *bw, int iValue);                                           // append the low byte, or write nothing on failure
int BYTEW_WriteU16BE(BYTEW_strctWriter *bw, int iValue);                                        // append the low sixteen bits, high byte first
int BYTEW_WriteU16LE(BYTEW_strctWriter *bw, int iValue);                                        // append the low sixteen bits, low byte first
int BYTEW_WriteU32BE(BYTEW_strctWriter *bw, uint32_t uValue);                                   // append a full unsigned field, high byte first
int BYTEW_WriteU32LE(BYTEW_strctWriter *bw, uint32_t uValue);                                   // append a full unsigned field, low byte first
int BYTEW_WriteBytes(BYTEW_strctWriter *bw, IMG_strctBytes mbufSrc, int iOffset, int iLength);  // append a checked source window, including overlap with the writer's own allocation
void BYTEW_Release(BYTEW_strctWriter *bw);                                                      // free owned storage and clear the record; safe twice and for a zeroed record

#endif
