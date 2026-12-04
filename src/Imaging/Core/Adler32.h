/*----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                           */
/* Copyright (c) 2026 B. C. Services                                          */
/*                                                                            */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for  */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.        */
/*----------------------------------------------------------------------------*/
/* Adler32.h -- incremental RFC 1950 checksums over borrowed byte windows.    */
/*----------------------------------------------------------------------------*/

/* Include once: the guard keeps a second inclusion from declaring the   */
/* operations twice.                                                     */
#ifndef ADLER_ADLER32_H
#define ADLER_ADLER32_H

/* stdint.h: the fixed-width checksum and byte types, the same on every        */
/* target; ImageBuffer.h: the IMG_strctBytes memory buffer record the source   */
/* bytes travel in.                                                            */
#include <stdint.h>
#include "ImageBuffer.h"

/*----------------------------------------------------------------------------*/
/* The public operations -- documentation table. A checked operation answers  */
/* TRUE on success and FALSE on failure, leaving its output untouched on      */
/* failure. The buffer's readable length travels in its record, apart from    */
/* the window selected by offset and length. No function takes ownership or   */
/* modifies source bytes.                                                     */
/*----------------------------------------------------------------------------*/
uint32_t ADLER_Begin(void); // the initial running checksum, also the empty checksum
int ADLER_Update(uint32_t uRunning, IMG_strctBytes mbufData,
                 int iOffset, int iLength, uint32_t *puResult); // extend a running checksum; reject null arguments or a positive window outside the buffer
int ADLER_Compute(IMG_strctBytes mbufData, int iOffset,
                  int iLength, uint32_t *puResult); // one-shot checksum through Begin and Update, with the same checked window contract

#endif
