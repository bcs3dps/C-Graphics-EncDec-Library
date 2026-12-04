/*----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                           */
/* Copyright (c) 2026 B. C. Services                                          */
/*                                                                            */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for  */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.        */
/*----------------------------------------------------------------------------*/
/* ZlibStreamCodec.h -- checked RFC 1950 framing around raw deflate.          */
/*----------------------------------------------------------------------------*/

/* Include once: the guard keeps a second inclusion from declaring the   */
/* stream record, its kind values and the operations twice.              */
#ifndef ZLIB_ZLIBSTREAMCODEC_H
#define ZLIB_ZLIBSTREAMCODEC_H

/* stdint.h: the fixed-width byte and integer types the declarations use;   */
/* ImageBuffer.h: the memory-buffer records every buffer travels in.        */
#include <stdint.h>
#include "ImageBuffer.h"

/*----------------------------------------------------------------------------*/
/* Public operations -- documentation table.  Source                          */
/* windows are borrowed.  The allocating covers, ZLIB_TryDeflate and          */
/* ZLIB_TryInflate, hand back independent malloc-family allocations freed by  */
/* the caller; supply non-null output slots (whatever they hold is            */
/* overwritten), and with valid slots failure sets buffer/length to null/0.   */
/* The caller-buffer operations, the Into forms, borrow an input window and   */
/* an output window that must not overlap: nothing is allocated for the       */
/* output and nothing changes owner, zlib's working state being the call's    */
/* own.  FALSE sets *piWritten to 0 and leaves the output's bytes undefined.  */
/* Each buffer's length is its real length, not merely the bytes wanted from  */
/* it.  Reasons use optional bounded caller-owned NUL-terminated text         */
/* storage.  Callers supply truthful readable extents and keep borrowed input */
/* unchanged through the call; the length checks trust the stated lengths,    */
/* as C cannot see an allocation.                                             */
/*----------------------------------------------------------------------------*/
int64_t ZLIB_DeflateBound(int iLength);                                                                                                                                                 // Whole-stream bound; negative input counts as empty, may exceed INT_MAX.
int ZLIB_TryDeflate(IMG_strctBytes mbufData, int iOffset,
                    int iLength, int iLevel, uint8_t **ppDataOut,
                    int *piLengthOut, char sReason[]);                                                                                                                             // allocating cover: a ZLIB_DeflateBound buffer, ZLIB_TryDeflateInto, shrunk to the stream
int ZLIB_TryDeflateInto(IMG_strctBytes mbufData, int iOffset, int iLength, int iLevel, IMG_strctBytes mbufOut, int iOutOffset, int iOutCapacity, int *piWritten, char sReason[]);  // a whole RFC 1950 stream into the caller's window; FALSE: *piWritten 0
int ZLIB_TryInflate(IMG_strctBytes mbufData, int iOffset,
                    int iLength, int iMaxOutput, uint8_t **ppDataOut,
                    int *piLengthOut, char sReason[]);                                                                                                                                  // allocating cover: ZLIB_TryInflateInto into a buffer doubled up to the cap while it overflows
int ZLIB_TryInflateInto(IMG_strctBytes mbufData, int iOffset, int iLength, IMG_strctBytes mbufOut, int iOutOffset, int iOutCapacity, int *piWritten, int *pbOverflow, char sReason[]);  // an RFC 1950 stream decoded into the caller's window; a one-byte probe past it tells an overflow

/* A reusable stream over the caller's arena -- documentation table.  The     */
/* caller sizes one arena with ZLIB_StreamSizes, opens the stream over it     */
/* once, runs any number of With calls (each resets the stream first, so no   */
/* allocation and no set-up is repeated), and closes it.  zlib's working      */
/* state, the z_stream included, lives in the arena: zlib allocates from it   */
/* through a bump allocator and frees nothing.  The record and the arena      */
/* must stay where they are while the stream is open (zlib keeps their        */
/* addresses).  One stream serves one direction.                              */
typedef struct ZLIB_strctStream
{
    uint8_t *ZLIBS_pArena;        // the caller's arena; borrowed, never freed here
    int      ZLIBS_iArenaLength;  // its length in bytes
    int      ZLIBS_iArenaUsed;    // bytes handed out so far, the z_stream's included
    void    *ZLIBS_pStream;       // the z_stream, at the arena's start; null when not open
    int      ZLIBS_iKind;         // ZLIB_STREAM_NONE, _DEFLATE or _INFLATE
} ZLIB_strctStream;

#define ZLIB_STREAM_NONE    0     // not open
#define ZLIB_STREAM_DEFLATE 1     // opened by ZLIB_TryOpenDeflater
#define ZLIB_STREAM_INFLATE 2     // opened by ZLIB_TryOpenInflater

int ZLIB_StreamSizes(int iKind);                                                                                                                                                                                  // the arena bytes a stream of that kind needs; 0 for an unknown kind
int ZLIB_TryOpenDeflater(ZLIB_strctStream *strmOut, IMG_strctBytes mbufArena, char sReason[]);                                                                                                                    // open a deflate stream over the arena, once
int ZLIB_TryDeflateWith(ZLIB_strctStream *strmIo, IMG_strctBytes mbufData, int iOffset, int iLength, int iLevel, IMG_strctBytes mbufOut, int iOutOffset, int iOutCapacity, int *piWritten, char sReason[]);       // ZLIB_TryDeflateInto's stream, byte for byte, on the open stream
int ZLIB_TryOpenInflater(ZLIB_strctStream *strmOut, IMG_strctBytes mbufArena, char sReason[]);                                                                                                                    // open an inflate stream over the arena, once
int ZLIB_TryInflateWith(ZLIB_strctStream *strmIo, IMG_strctBytes mbufData, int iOffset, int iLength, IMG_strctBytes mbufOut, int iOutOffset, int iOutCapacity, int *piWritten, int *pbOverflow, char sReason[]);  // ZLIB_TryInflateInto's answer on the open stream
void ZLIB_CloseStream(ZLIB_strctStream *strmIo);                                                                                                                                                                  // end the stream; safe on one never opened or already closed

#endif
