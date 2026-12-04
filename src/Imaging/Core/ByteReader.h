/*----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                           */
/* Copyright (c) 2026 B. C. Services                                          */
/*                                                                            */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for  */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.        */
/*----------------------------------------------------------------------------*/
/* ByteReader.h -- a non-owning cursor over a bounded byte window.            */
/*----------------------------------------------------------------------------*/

/* Include once: the guard keeps a second inclusion from declaring the   */
/* record and the operations twice.                                      */
#ifndef BYTER_BYTEREADER_H
#define BYTER_BYTEREADER_H

/* Bytes and 32-bit field values must have identical widths on both targets;   */
/* the bytes read travel in a memory buffer record.                            */
#include <stdint.h>
#include "ImageBuffer.h"

/*----------------------------------------------------------------------------*/
/* BYTER_strctReader:                                                         */
/* A cursor over a bounded window of a caller-owned byte array.               */
/* The bounds discipline is the entire contract; loosening it would           */
/* defeat every codec's error handling at once.                               */
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* The window and the cursor.  BYTER_iPos is an ABSOLUTE index into           */
/* BYTER_pData, not an offset from the window start -- the two                */
/* differ whenever the window does not begin at zero, and keeping the         */
/* absolute form means every read is one comparison against                   */
/* BYTER_iEnd rather than an addition and then a comparison.                  */
/*----------------------------------------------------------------------------*/

/* Treat these as implementation fields: use the operations below to preserve   */
/* the start <= position <= end rule.                                           */
typedef struct BYTER_strctReader
{
    const uint8_t *BYTER_pData;  // the caller's source bytes, never copied or freed here (an overlapping BYTER_TryReadInto destination can change them); null when unbound
    int BYTER_iStart;            // absolute index of the window's first byte
    int BYTER_iEnd;              // absolute index one past the window's last byte
    int BYTER_iPos;              // absolute index of the next byte to read
} BYTER_strctReader;

/*----------------------------------------------------------------------------*/
/* Public operations -- documentation table.  Every one but Init takes a      */
/* reader BYTER_Init bound, or a zeroed or released (unbound) one, which the  */
/* reads, seeks and skips refuse.  A read's output becomes zero on failure    */
/* when its pointer is not null, and a failed read, seek or skip leaves the   */
/* cursor unchanged.  The source memory stays the caller's; one reader is     */
/* used by one thread at a time.                                              */
/*----------------------------------------------------------------------------*/
int BYTER_Init(BYTER_strctReader *rdr, IMG_strctBytes mbufData,
                int iOffset, int iLength);                             // bind a validated window without allocating; a failed bind leaves the record released
int BYTER_Remaining(const BYTER_strctReader *rdr);                     // bytes remaining, or zero for a null/released reader
int BYTER_Position(const BYTER_strctReader *rdr);                      // position relative to the window start, or zero for a null/released reader
int BYTER_TrySeek(BYTER_strctReader *rdr, int iNewPos);                // move to an in-window relative position, including the exact end
int BYTER_TrySkip(BYTER_strctReader *rdr, int iCount);                 // advance by a nonnegative count only if all bytes remain
int BYTER_TryPeekU8(const BYTER_strctReader *rdr, int *piValueOut);    // report the next byte without consuming it
int BYTER_TryReadU8(BYTER_strctReader *rdr, int *piValueOut);          // consume a byte as an int in 0..255
int BYTER_TryReadU16BE(BYTER_strctReader *rdr, int *piValueOut);       // consume two bytes in big-endian order
int BYTER_TryReadU16LE(BYTER_strctReader *rdr, int *piValueOut);       // consume two bytes in little-endian order
int BYTER_TryReadU32BE(BYTER_strctReader *rdr, uint32_t *puValueOut);  // consume four bytes in big-endian order without signed shifts
int BYTER_TryReadU32LE(BYTER_strctReader *rdr, uint32_t *puValueOut);  // consume four bytes in little-endian order without signed shifts
int BYTER_TryReadBytes(BYTER_strctReader *rdr, int iCount,
                       uint8_t **ppValueOut);                                                           // a new array of the next iCount bytes (one byte allocated when iCount is 0), the caller frees it; null output and unchanged cursor on failure
int BYTER_TryReadInto(BYTER_strctReader *rdr, IMG_strctBytes mbufDestIo, int iDestOffset, int iCount);  // copy into a checked caller buffer, with overlap supported and no allocation
void BYTER_Release(BYTER_strctReader *rdr);                                                             // clear borrowed state; safe twice or before Init, and never frees the source

#endif
