/*----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                           */
/* Copyright (c) 2026 B. C. Services                                          */
/*                                                                            */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for  */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.        */
/*----------------------------------------------------------------------------*/
/* Crc32.h -- the PNG and record-log CRC-32/ISO-HDLC operations.              */
/*----------------------------------------------------------------------------*/

/* Include once: the guard keeps a second inclusion from declaring the   */
/* operations twice.                                                     */
#ifndef CRC32_CRC32_H
#define CRC32_CRC32_H

/* stdint.h: the fixed-width register and byte types, the same on every       */
/* target; ImageBuffer.h: the IMG_strctBytes memory buffer record the bytes   */
/* summed travel in.                                                          */
#include <stdint.h>
#include "ImageBuffer.h"

/*----------------------------------------------------------------------------*/
/* Public operations -- documentation table. Sources are borrowed and never   */
/* modified. Checked operations answer TRUE on success and FALSE on failure,  */
/* and leave the result destination unchanged on failure. Each running value  */
/* belongs to its caller, and the table is constant data, so every operation  */
/* is safe to call from several threads at once.                              */
/*----------------------------------------------------------------------------*/
uint32_t CRC32_Begin(void); // initial, unfinished register value
int CRC32_Update(uint32_t uRunning, IMG_strctBytes mbufData,
                 int iOffset, int iLength, uint32_t *puResult);  // fold a checked byte window, preserving the unfinished register representation
uint32_t CRC32_Finish(uint32_t uRunning);                        // invert exactly once to form the stored/wire checksum
int CRC32_Compute(IMG_strctBytes mbufData, int iOffset,
                  int iLength, uint32_t *puResult); // Begin, checked Update and Finish over one window

#endif
