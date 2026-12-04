/*----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                           */
/* Copyright (c) 2026 B. C. Services                                          */
/*                                                                            */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for  */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.        */
/*----------------------------------------------------------------------------*/
/* Transcoded from lodepng.cpp (lvandeve/lodepng, version 20260119, commit    */
/* ed6fe582), its update_adler32 and adler32 functions.  Structure and        */
/* variable roles are kept -- the s1 and s2 accumulators, the 5552-byte       */
/* blocking, the deferred modulo -- so this file can be diffed against its    */
/* source when it misbehaves.  lodepng is under the zlib licence, which       */
/* permits its use under this file's MIT OR GPL-2.0-or-later.                 */
/*----------------------------------------------------------------------------*/
/* Adler32.c -- the RFC 1950 checksum that terminates a zlib stream (ADLER_)  */
/*----------------------------------------------------------------------------*/
/* WHAT IT IS.  Two running sums, defined in RFC 1950 section 2.2, its        */
/* sample code in section 9:                                                  */
/*                                                                            */
/*     s1 = 1 + b1 + b2 + ... + bn            (mod 65521)                     */
/*     s2 = (1 + b1) + (1 + b1 + b2) + ...    (mod 65521)                     */
/*                                                                            */
/* and the checksum is s2 in the high sixteen bits, s1 in the low sixteen.    */
/* s1 starts at 1, not 0, so the checksum of an EMPTY input is 1 rather than  */
/* 0; section 8.2 gives the reason, which is that the length of the input     */
/* then counts in s2, so a run of zeroes does not checksum to nothing.        */
/*                                                                            */
/* WHY 65521, AND WHY TWO SUMS.  The second sum is what senses byte ORDER --  */
/* swap two different bytes and s1 is unchanged but s2 moves by their         */
/* distance times their difference, mod 65521, so the swap goes unseen only   */
/* when the two positions are a multiple of 65521 apart.  65521 is the        */
/* largest prime below 2^16, and section 8.2 has it prime to avoid a large    */
/* class of two-byte errors that would leave the check unchanged.             */
/*                                                                            */
/* WHY 5552, WHICH IS THE ONLY NON-OBVIOUS NUMBER HERE.  Taking the modulo    */
/* after every byte would cost two divisions per byte, and divisions are the  */
/* slowest integer operation on most processors.  Instead the sums are        */
/* allowed to run unreduced for as long as they provably cannot overflow a    */
/* 32-bit unsigned, and reduced once per block.  5552 is the largest n for    */
/* which the worst case -- every byte 0xFF -- keeps s2 inside 32 bits:        */
/*                                                                            */
/*     n * (n + 1) / 2 * 255 + (n + 1) * 65520  <  2^32                       */
/*                                                                            */
/* holds at n = 5552 and fails at 5553.  It is not a round number and it is   */
/* not arbitrary; RFC 1950 section 8.2 gives it, and lodepng uses it.         */
/*                                                                            */
/* THE ROLLOVER IS WORTH A TEST OF ITS OWN.  An input of at most 5552 bytes   */
/* is folded in one pass of the blocking loop and never reaches a second      */
/* block, so an implementation that got the block boundary wrong would pass   */
/* every small test and fail only on longer inputs, such as real image data;  */
/* a test of this has to use an input longer than one block.                  */
/*                                                                            */
/* PORTABILITY: pure integer arithmetic, no platform surface at all.          */
/*----------------------------------------------------------------------------*/

/* Our public declarations bring the fixed-width types and the memory        */
/* buffer record; the common definitions bring the library's TRUE / FALSE.   */
#include "Adler32.h"
#include "../ImagingDefs.h"

/*----------------------------------------------------------------------------*/
/* ADLER module:                                                              */
/* Stateless -- a running checksum is carried in a plain                      */
/* uint32_t by the caller, exactly as with CRC32, so there is no              */
/* object to own and no thread affinity to reason about.                      */
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* The algorithm's fixed parameters, named rather than written as             */
/* bare literals, so the values explained in the header above and the         */
/* code below cannot drift apart.                                             */
/*----------------------------------------------------------------------------*/
#define ADLER_MODULUS UINT32_C(65521) // largest prime below 2^16
#define ADLER_INITIAL UINT32_C(1)     // s1 starts at 1, s2 at 0
#define ADLER_BLOCK_MAX 5552          // most bytes that can run unreduced

/*----------------------------------------------------------------------------*/
/* ADLER_Begin:                                                               */
/*                                                                            */
/* Returns the starting value of a running Adler-32.  Named rather            */
/* than having callers write 1, because a seed of 0 here produces a           */
/* checksum that looks entirely reasonable and is wrong for every             */
/* input -- the worst kind of mistake to leave available.                     */
/*                                                                            */
/* Arguments:                                                                 */
/*     None.                                                                  */
/*                                                                            */
/* Returns:                                                                   */
/*     uint32_t : The initial running value, which is also the correct        */
/*                checksum of a zero-byte input.                              */
/*----------------------------------------------------------------------------*/
uint32_t ADLER_Begin(void)
{
    /* s1 = 1, s2 = 0, packed the same way as any other running value. */
    return(ADLER_INITIAL);
}

/*----------------------------------------------------------------------------*/
/* ADLER_Update:                                                              */
/*                                                                            */
/* Folds a window of bytes into a running Adler-32 and hands back the         */
/* new running value through puResult.                                        */
/*                                                                            */
/* Unlike CRC-32 there is no separate finish step, because Adler-32           */
/* has no final inversion -- the running value IS the checksum at             */
/* every point.  That asymmetry between the two primitives is real            */
/* and is not an oversight here; adding a no-op ADLER_Finish for              */
/* symmetry would suggest a transformation that does not exist.               */
/*                                                                            */
/* Arguments:                                                                 */
/*     uRunning  : The value from ADLER_Begin, or from the previous           */
/*                 ADLER_Update.                                              */
/*     mbufData  : The bytes and their readable length; a null pointer or a   */
/*                 negative length is refused.                                */
/*     iOffset   : Index of the first byte to fold in.                        */
/*     iLength   : Count of bytes to fold in, starting at iOffset; zero or    */
/*                 less folds in nothing and needs no valid offset.  A        */
/*                 positive window past the readable length is refused.       */
/*     puResult  : Receives the new running value; untouched on failure.  A   */
/*                 null pointer is refused.                                   */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE hands back the new running value, which is also a valid     */
/*           checksum of everything folded in so far. FALSE means invalid     */
/*           arguments or bounds, and nothing is handed back.                 */
/*----------------------------------------------------------------------------*/
int ADLER_Update(uint32_t uRunning, IMG_strctBytes mbufData,
                 int iOffset, int iLength, uint32_t *puResult)
{
    uint8_t *pData;
    int iDataLength;
    uint32_t uS1;
    uint32_t uS2;
    int iRemaining;
    int iBlock;
    int iPos;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    if (pData == 0 || puResult == 0 || iDataLength < 0)
    {   /* A missing buffer or result, or a negative readable length:          */
        /* refused before the source is read or the caller's previous result   */
        /* is touched.  A null buffer is refused even for an empty window.     */
        return(FALSE);
    }

    if (iLength > 0)
    {   /* Only a positive count reads bytes. Check by subtraction after    */
        /* validating the offset so offset+length cannot overflow an int.   */
        if (iOffset < 0 || iOffset > iDataLength)
        {   /* No valid start exists inside the supplied readable extent. */
            return(FALSE);
        }

        if (iLength > iDataLength - iOffset)
        {   /* The requested end passes the readable extent. No partial        */
            /* checksum escapes, so the caller may report this as a failure.   */
            return(FALSE);
        }
    }

    /* Unpack the two accumulators out of the caller's running value. */
    uS1 = uRunning & UINT32_C(0xFFFF);
    uS2 = (uRunning >> 16) & UINT32_C(0xFFFF);

    /* The window, walked from its first byte; a length of zero or      */
    /* less folds in nothing, and the running value comes back as is.   */
    iRemaining = iLength;
    iPos = iOffset;

    while (iRemaining > 0)
    {   /* One block per iteration: at most ADLER_BLOCK_MAX bytes        */
        /* before reducing, so the inner loop pays no division at all.   */
        if (iRemaining > ADLER_BLOCK_MAX)
        {   /* More than a block left: take a full block this time round. */
            iBlock = ADLER_BLOCK_MAX;
        }
        else
        {   /* Final, short block: take whatever remains. */
            iBlock = iRemaining;
        }

        /* This block is spoken for. */
        iRemaining = iRemaining - iBlock;

        for (i = 0; i < iBlock; i++)
        {   /* One byte per iteration.  s1 accumulates the bytes; s2   */
            /* accumulates s1, which is what makes the result          */
            /* order-sensitive.  Neither can overflow within a block   */
            /* -- that is what ADLER_BLOCK_MAX buys.                   */
            uS1 = uS1 + pData[iPos];
            uS2 = uS2 + uS1;
            iPos = iPos + 1;
        }

        /* Two divisions per BLOCK rather than per byte. */
        uS1 = uS1 % ADLER_MODULUS;
        uS2 = uS2 % ADLER_MODULUS;
    }

    /* Repack: s2 high, s1 low, exactly as it goes on the wire. */
    *puResult = (uS2 << 16) | uS1;

    /* The output is now valid for another Update or a stream trailer. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* ADLER_Compute:                                                             */
/*                                                                            */
/* Computes an Adler-32 over one window in a single call.  Exactly            */
/* Begin then Update, written out as such rather than reimplemented,          */
/* so the one-shot and incremental paths cannot diverge.                      */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData : The bytes to checksum and their readable length.  Not       */
/*                modified; a null pointer or a negative length is refused.   */
/*     iOffset  : Index of the first byte covered.                            */
/*     iLength  : Count of bytes covered, starting at iOffset; zero or less   */
/*                covers nothing.  A positive window past the readable        */
/*                length is refused, as for ADLER_Update.                     */
/*     puResult : Receives the checksum; untouched on failure.  A null        */
/*                pointer is refused.                                         */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE hands back the Adler-32, ready to be written big-endian     */
/*           as a zlib stream's four-byte trailer. FALSE means invalid        */
/*           arguments or bounds, and nothing is handed back.                 */
/*----------------------------------------------------------------------------*/
int ADLER_Compute(IMG_strctBytes mbufData, int iOffset,
                  int iLength, uint32_t *puResult)
{
    uint8_t *pData;
    int iDataLength;
    uint32_t uRunning;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    /* The same seed the incremental form starts from. */
    uRunning = ADLER_Begin();

    /* No finish step exists for Adler-32; the running value is the       */
    /* checksum, so this is the answer as it stands.                      */
    /* The checked fold's answer is passed straight up: the checksum is   */
    /* handed back only when it succeeds.                                 */
    return(ADLER_Update(uRunning, IMG_Bytes(pData, iDataLength), iOffset,
                        iLength, puResult));
}
