/*-------------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                              */
/* Copyright (c) 2026 B. C. Services                                             */
/*                                                                               */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for     */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.           */
/*-------------------------------------------------------------------------------*/
/* ByteReader.c -- bounds-checked sequential reads over a window   (BYTER_)      */
/*-------------------------------------------------------------------------------*/
/* Every decoder in this library parses a byte stream, and every one of them     */
/* is fed damaged or truncated input as a matter of routine.  This module is     */
/* the single place where "is there another byte" is answered, so that the       */
/* codecs above it can be written as a sequence of reads that either all         */
/* succeed or stop cleanly at the first one that cannot.                         */
/*                                                                               */
/* WHY BOTH ENDIANNESSES.  It is not hedging -- the five formats genuinely       */
/* disagree, and a decoder that assumes one gets garbage from the others:        */
/*                                                                               */
/*     PNG    big-endian     chunk lengths, IHDR width and height, CRCs          */
/*     JPEG   big-endian     segment lengths, image dimensions in SOF0           */
/*     QOI    big-endian     width, height in the 14-byte header                 */
/*     GIF    LITTLE-endian  logical screen size, image descriptor fields        */
/*     BMP    LITTLE-endian  essentially everything, being a DOS-era format      */
/*                                                                               */
/* Each width and each order is its own function name rather than one function   */
/* with a flag, so that a grep for BYTER_TryReadU16LE returns exactly the GIF    */
/* and BMP call sites -- which is precisely the question worth asking when an    */
/* endianness bug is suspected.                                                  */
/*                                                                               */
/* NOTHING HERE FAILS HARD ON RUNNING OUT OF DATA.  A truncated file is data,    */
/* not an error condition -- that is the library's failure contract -- so every  */
/* read returns TRUE or FALSE and leaves the position untouched when it fails.   */
/* Every read, seek and skip also refuses a null or unbound reader and a null    */
/* output pointer with FALSE (BYTER_Remaining and BYTER_Position answer zero     */
/* for such a reader).                                                           */
/* THE UNTOUCHED POSITION IS THE PART THAT MATTERS: it means a caller that       */
/* probes and backtracks does not have to save and restore the position by       */
/* hand, and a caller that simply stops has a position pointing at the byte      */
/* it could not read, which is the useful place for it to point.                 */
/*                                                                               */
/* THE READER NEVER COPIES THE INPUT WHEN BINDING. It holds the caller's array   */
/* and a window into it, so decoding a thumbnail embedded in a multi-megabyte    */
/* gcode buffer costs nothing but the reader record. The caller therefore must   */
/* not mutate the array while a reader is live over it -- stated here because    */
/* nothing in the type can enforce it. Keep the source allocation alive as well. */
/* A BYTER_TryReadInto destination that overlaps the source is the exception,    */
/* and is allowed: it changes the bytes later reads see.                         */
/*                                                                               */
/* PORTABILITY: pure array indexing and integer arithmetic.  No host-endian      */
/* load (a memcpy of the bytes into a wider integer), whose byte order           */
/* follows the HOST and would silently do the wrong thing wherever the host's    */
/* order differs from the field's -- on a little-endian x86 or ARM for the       */
/* big-endian fields of PNG, JPEG and QOI, on a big-endian machine for the       */
/* little-endian fields of GIF and BMP -- so the shifts below are explicit for   */
/* that reason.                                                                  */
/*-------------------------------------------------------------------------------*/

/* ByteReader.h: the reader record and these functions' declarations, and,   */
/* through ImageBuffer.h, the IMG_strctBytes memory buffer they take;        */
/* ImagingDefs.h: TRUE and FALSE; stdlib.h: malloc for BYTER_TryReadBytes'   */
/* copy; string.h: memcpy for that copy and memmove for BYTER_TryReadInto.   */
#include "ByteReader.h"
#include "../ImagingDefs.h"
#include <stdlib.h>
#include <string.h>

/*----------------------------------------------------------------------------*/
/* BYTER_Init:                                                                */
/*                                                                            */
/* Opens a reader over a window of an existing array.  The window is          */
/* validated here, once, so that no individual read has to consider           */
/* the possibility of a nonsensical window -- they need only check            */
/* against BYTER_iEnd.                                                        */
/*                                                                            */
/* A bad window is a CALLER bug: the public decode entry points validate      */
/* the window with IMGDEC_TryValidateWindow and report it as bad data         */
/* before ever initializing a reader, so anything reaching here has           */
/* already passed that check and a failure means the codec is wrong.  It      */
/* is reported through FALSE.                                                 */
/*                                                                            */
/* Arguments:                                                                 */
/*     rdr      : The caller's record; no prior setup required.  A null       */
/*                pointer is refused.                                         */
/*     mbufData : Buffer to read from. Borrowed, not copied; keep alive.      */
/*                A null pointer or a negative length is refused.  Do not     */
/*                mutate it while in use, except for an                       */
/*                intentional overlapping BYTER_TryReadInto destination.      */
/*     iOffset  : Absolute index of the window's first byte.                  */
/*     iLength  : Number of bytes in the window.  Zero is legal and           */
/*                yields a reader that immediately reports empty.             */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE gives a reader positioned at the window's first byte.       */
/*           FALSE leaves it released. Source storage is never owned;         */
/*           a failed rebind does not retain the previous window.             */
/*----------------------------------------------------------------------------*/
int BYTER_Init(BYTER_strctReader *rdr, IMG_strctBytes mbufData,
                int iOffset, int iLength)
{
    uint8_t *pData;
    int iDataLength;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    if (rdr == 0)
    {   /* No state can be bound or cleared without a destination record. */
        return(FALSE);
    }

    /* No source is owned, so clearing even a never-initialized record needs   */
    /* only field writes. Invalid input cannot leave an older window active.   */
    BYTER_Release(rdr);

    if (pData == 0 || iDataLength < 0 || iOffset < 0 || iLength < 0)
    {   /* A missing source, or a negative source length, start or window       */
        /* length: a caller bug, not truncated data -- the entry points check   */
        /* these long before here -- and none of them can describe a window     */
        /* (a zero length is legal, a negative one is not).  Refused.           */
        return(FALSE);
    }

    /* Subtraction instead of an int sum: a large offset plus a large   */
    /* length can wrap to a small number and pass a bounds test that    */
    /* should have failed. Same reasoning as                            */
    /* IMGDEC_TryValidateWindow, and the same trap.                     */
    if (iOffset > iDataLength || iLength > iDataLength - iOffset)
    {   /* The window runs past the end of the array it claims to sit in. */
        return(FALSE);
    }

    /* The window as absolute indexes, the cursor at its first byte.    */
    /* The end cannot overflow an int: the test above bounded the sum   */
    /* by the readable source length.                                   */
    rdr->BYTER_pData = pData;
    rdr->BYTER_iStart = iOffset;
    rdr->BYTER_iEnd = iOffset + iLength;
    rdr->BYTER_iPos = iOffset;

    /* All future reads may reason about this single validated window. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* BYTER_Remaining:                                                           */
/*                                                                            */
/* How many bytes are left between the cursor and the end of the              */
/* window.  Used by codecs that need to know whether a whole                  */
/* structure will fit before starting to read it, which produces a            */
/* better diagnosis than discovering it halfway through.                      */
/*                                                                            */
/* Arguments:                                                                 */
/*     rdr : The reader.  A null or unbound (zeroed or released) one is       */
/*           accepted and has nothing left.                                   */
/*                                                                            */
/* Returns:                                                                   */
/*     int : Bytes remaining; zero when the window is exhausted, and for      */
/*           a null or unbound reader.                                        */
/*----------------------------------------------------------------------------*/
int BYTER_Remaining(const BYTER_strctReader *rdr)
{
    if (rdr == 0 || rdr->BYTER_pData == 0)
    {   /* No bound window can supply any bytes. */
        return(0);
    }

    /* The cursor never passes the end, so this is never negative. */
    return(rdr->BYTER_iEnd - rdr->BYTER_iPos);
}

/*----------------------------------------------------------------------------*/
/* BYTER_Position:                                                            */
/*                                                                            */
/* The cursor's offset from the START OF THE WINDOW, not from the             */
/* start of the underlying array.                                             */
/*                                                                            */
/* Window-relative on purpose: a codec reasons in terms of "42 bytes          */
/* into this PNG", and a chunk offset reported relative to a gcode            */
/* file that happened to contain the PNG would be meaningless in              */
/* every error message it appeared in.                                        */
/*                                                                            */
/* Arguments:                                                                 */
/*     rdr : The reader.  A null or unbound (zeroed or released) one is       */
/*           accepted.                                                        */
/*                                                                            */
/* Returns:                                                                   */
/*     int : Zero-based offset within the window; zero for a null or          */
/*           unbound reader.                                                  */
/*----------------------------------------------------------------------------*/
int BYTER_Position(const BYTER_strctReader *rdr)
{
    if (rdr == 0 || rdr->BYTER_pData == 0)
    {   /* An unbound reader has no meaningful offset beyond its empty start. */
        return(0);
    }

    /* Subtract the window start to give the caller its own frame. */
    return(rdr->BYTER_iPos - rdr->BYTER_iStart);
}

/*----------------------------------------------------------------------------*/
/* BYTER_TrySeek:                                                             */
/*                                                                            */
/* Moves the cursor to a window-relative offset.  Needed because a            */
/* format can carry explicit offsets: BMP's header points at its own          */
/* pixel data and palette, which is what BmpCodec.c, the only                 */
/* caller, uses this for.                                                     */
/*                                                                            */
/* Arguments:                                                                 */
/*     rdr      : The reader.  A null or unbound one is refused.              */
/*     iNewPos  : Window-relative offset to move to.  Seeking to              */
/*                exactly the window length is legal and leaves the           */
/*                reader empty; seeking past it is not.                       */
/*                                                                            */
/* Returns:                                                                   */
/*     int     : TRUE when the cursor moved; FALSE when the target            */
/*                is outside the window, in which case the cursor is          */
/*                unchanged.                                                  */
/*----------------------------------------------------------------------------*/
int BYTER_TrySeek(BYTER_strctReader *rdr, int iNewPos)
{
    if (rdr == 0 || rdr->BYTER_pData == 0 || iNewPos < 0)
    {   /* A null or unbound reader, or a target before the window start:   */
        /* refused, the cursor left alone.                                  */
        return(FALSE);
    }

    if (iNewPos > rdr->BYTER_iEnd - rdr->BYTER_iStart)
    {   /* Past the window end.  Equal to the length is allowed: that is "at the end". */
        return(FALSE);
    }

    /* Back to the absolute form the cursor is kept in. */
    rdr->BYTER_iPos = rdr->BYTER_iStart + iNewPos;

    /* The cursor is now at the requested window-relative offset. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* BYTER_TrySkip:                                                             */
/*                                                                            */
/* Advances the cursor without reading.  Formats are full of fields           */
/* this library does not use -- PNG ancillary chunks, JPEG APPn               */
/* segments, BMP color masks -- and skipping them is the common               */
/* case, so it gets its own name rather than a discarded read.                */
/*                                                                            */
/* Arguments:                                                                 */
/*     rdr     : The reader.  A null or unbound one is refused.               */
/*     iCount  : Bytes to advance by.  Must not be negative; use              */
/*               BYTER_TrySeek to go backwards, where the intent is           */
/*               visible at the call site.                                    */
/*                                                                            */
/* Returns:                                                                   */
/*     int    : TRUE when the cursor advanced; FALSE when there were          */
/*              fewer than iCount bytes left, cursor unchanged.               */
/*----------------------------------------------------------------------------*/
int BYTER_TrySkip(BYTER_strctReader *rdr, int iCount)
{
    if (rdr == 0 || rdr->BYTER_pData == 0 || iCount < 0)
    {   /* A null or unbound reader (it cannot skip even zero), or a    */
        /* negative count -- backwards movement goes through TrySeek,   */
        /* where it reads as deliberate: refused.                       */
        return(FALSE);
    }

    if (iCount > BYTER_Remaining(rdr))
    {   /* Not enough left; refuse rather than clamping to the end silently. */
        return(FALSE);
    }

    /* The test above kept this inside the window. */
    rdr->BYTER_iPos = rdr->BYTER_iPos + iCount;

    /* Advanced past iCount bytes without inspecting them. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* BYTER_TryPeekU8:                                                           */
/*                                                                            */
/* Reads the next byte WITHOUT advancing the cursor, for a format             */
/* that decides by a byte whether to consume it.  Part of the reader's        */
/* documented surface (the API reference's byte readers); none of this        */
/* library's own codecs needs to look ahead.                                  */
/*                                                                            */
/* Arguments:                                                                 */
/*     rdr         : The reader.  A null or unbound one is refused.           */
/*     piValueOut  : Receives the byte as 0..255, or 0 on failure.  A         */
/*                   null pointer is refused.                                 */
/*                                                                            */
/* Returns:                                                                   */
/*     int       : TRUE when a byte was available.                            */
/*----------------------------------------------------------------------------*/
int BYTER_TryPeekU8(const BYTER_strctReader *rdr, int *piValueOut)
{
    if (piValueOut == 0)
    {   /* A missing output cannot receive a read or its failure value. */
        return(FALSE);
    }

    /* Zero until a byte is there, so a failed read hands back a   */
    /* defined value.                                              */
    *piValueOut = 0;

    if (BYTER_Remaining(rdr) < 1)
    {   /* Window exhausted; nothing to look at. */
        return(FALSE);
    }

    /* The byte under the cursor. */
    *piValueOut = (int)rdr->BYTER_pData[rdr->BYTER_iPos];

    /* Read but deliberately did NOT advance the cursor. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* BYTER_TryReadU8:                                                           */
/*                                                                            */
/* Reads one byte and advances.                                               */
/*                                                                            */
/* Returns it as an int rather than a byte because essentially every          */
/* caller immediately does arithmetic on it -- shifts it, compares it         */
/* to a marker, uses it as a table index -- and C promotes it                 */
/* to int at each of those points anyway.  Returning int removes a            */
/* cast from every call site.                                                 */
/*                                                                            */
/* Arguments:                                                                 */
/*     rdr         : The reader.  A null or unbound one is refused.           */
/*     piValueOut  : Receives the byte as 0..255, or 0 on failure.  A         */
/*                   null pointer is refused.                                 */
/*                                                                            */
/* Returns:                                                                   */
/*     int       : TRUE when a byte was read and the cursor moved.            */
/*----------------------------------------------------------------------------*/
int BYTER_TryReadU8(BYTER_strctReader *rdr, int *piValueOut)
{
    if (piValueOut == 0)
    {   /* A read without a destination cannot report its value. */
        return(FALSE);
    }

    /* Zero until a byte is there, so a failed read hands back a   */
    /* defined value.                                              */
    *piValueOut = 0;

    if (BYTER_Remaining(rdr) < 1)
    {   /* Window exhausted; cursor stays where it is. */
        return(FALSE);
    }

    /* The byte, then the cursor past it. */
    *piValueOut = (int)rdr->BYTER_pData[rdr->BYTER_iPos];
    rdr->BYTER_iPos = rdr->BYTER_iPos + 1;

    /* One byte consumed. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* BYTER_TryReadU16BE:                                                        */
/*                                                                            */
/* Reads a sixteen-bit big-endian value -- most significant byte              */
/* first.  PNG, JPEG and QOI all use this order.                              */
/*                                                                            */
/* The shift is written out rather than a memcpy of the two bytes into a      */
/* uint16_t, whose value follows the HOST's byte order: for this big-endian   */
/* field it would come out byte-swapped on a little-endian x86 or ARM and     */
/* right only on a big-endian host, and the little-endian readers below       */
/* would fail the other way round.  Code that worked on its author's host     */
/* could then break on another, so the order is fixed by construction rather  */
/* than left to the host.                                                     */
/*                                                                            */
/* Arguments:                                                                 */
/*     rdr         : The reader.  A null or unbound one is refused.           */
/*     piValueOut  : Receives 0..65535, or 0 on failure.  A null pointer      */
/*                   is refused.                                              */
/*                                                                            */
/* Returns:                                                                   */
/*     int       : TRUE when two bytes were available and read.               */
/*----------------------------------------------------------------------------*/
int BYTER_TryReadU16BE(BYTER_strctReader *rdr, int *piValueOut)
{
    if (piValueOut == 0)
    {   /* No value or failure scalar can be handed back. */
        return(FALSE);
    }

    /* Zero until the value is whole, as in BYTER_TryReadU8. */
    *piValueOut = 0;

    if (BYTER_Remaining(rdr) < 2)
    {   /* Fewer than two bytes left; cursor unchanged so a caller can report position. */
        return(FALSE);
    }

    /* The first byte is the high one. */
    *piValueOut = ((int)rdr->BYTER_pData[rdr->BYTER_iPos] << 8)
                  | (int)rdr->BYTER_pData[rdr->BYTER_iPos + 1];
    /* Both bytes are spoken for. */
    rdr->BYTER_iPos = rdr->BYTER_iPos + 2;

    /* Two bytes consumed, high byte first. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* BYTER_TryReadU16LE:                                                        */
/*                                                                            */
/* Reads a sixteen-bit little-endian value -- least significant byte          */
/* first.  GIF and BMP use this order.                                        */
/*                                                                            */
/* Arguments:                                                                 */
/*     rdr         : The reader.  A null or unbound one is refused.           */
/*     piValueOut  : Receives 0..65535, or 0 on failure.  A null pointer      */
/*                   is refused.                                              */
/*                                                                            */
/* Returns:                                                                   */
/*     int       : TRUE when two bytes were available and read.               */
/*----------------------------------------------------------------------------*/
int BYTER_TryReadU16LE(BYTER_strctReader *rdr, int *piValueOut)
{
    if (piValueOut == 0)
    {   /* A read without a destination is refused before any state change. */
        return(FALSE);
    }

    /* Zero until the value is whole, as in BYTER_TryReadU8. */
    *piValueOut = 0;

    if (BYTER_Remaining(rdr) < 2)
    {   /* Fewer than two bytes left. */
        return(FALSE);
    }

    /* The first byte is the low one. */
    *piValueOut = ((int)rdr->BYTER_pData[rdr->BYTER_iPos + 1] << 8)
                  | (int)rdr->BYTER_pData[rdr->BYTER_iPos];
    /* Both bytes are spoken for. */
    rdr->BYTER_iPos = rdr->BYTER_iPos + 2;

    /* Two bytes consumed, low byte first. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* BYTER_TryReadU32BE:                                                        */
/*                                                                            */
/* Reads a thirty-two-bit big-endian value.  This is PNG's workhorse:         */
/* every chunk length, the IHDR width and height, and every chunk CRC         */
/* is one of these.                                                           */
/*                                                                            */
/* Returns uint32_t rather than int deliberately.  A PNG chunk length is      */
/* an unsigned 32-bit field, and a corrupt file can legitimately              */
/* contain 0xFFFFFFFF there.  Read into a signed int that can become          */
/* negative, and the obvious "if (length > remaining)" test PASSES, after     */
/* which the decoder allocates or indexes on a negative number.  Keeping      */
/* it unsigned forces the caller to range-check it explicitly, which is       */
/* what a decoder should be doing with a length field from a damaged file     */
/* anyway.                                                                    */
/*                                                                            */
/* Arguments:                                                                 */
/*     rdr         : The reader.  A null or unbound one is refused.           */
/*     puValueOut  : Receives the value, or 0 on failure.  A null pointer     */
/*                   is refused.                                              */
/*                                                                            */
/* Returns:                                                                   */
/*     int       : TRUE when four bytes were available and read.              */
/*----------------------------------------------------------------------------*/
int BYTER_TryReadU32BE(BYTER_strctReader *rdr, uint32_t *puValueOut)
{
    if (puValueOut == 0)
    {   /* No read can publish its value through a missing destination. */
        return(FALSE);
    }

    /* Zero until the value is whole, as in BYTER_TryReadU8. */
    *puValueOut = 0;

    if (BYTER_Remaining(rdr) < 4)
    {   /* Fewer than four bytes left. */
        return(FALSE);
    }

    /* The first byte is the highest.  Each is cast to uint32_t before   */
    /* its shift, so the top byte cannot touch an int's sign.            */
    *puValueOut = ((uint32_t)rdr->BYTER_pData[rdr->BYTER_iPos] << 24)
                  | ((uint32_t)rdr->BYTER_pData[rdr->BYTER_iPos + 1] << 16)
                  | ((uint32_t)rdr->BYTER_pData[rdr->BYTER_iPos + 2] << 8)
                  | (uint32_t)rdr->BYTER_pData[rdr->BYTER_iPos + 3];
    /* All four bytes are spoken for. */
    rdr->BYTER_iPos = rdr->BYTER_iPos + 4;

    /* Four bytes consumed, most significant first. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* BYTER_TryReadU32LE:                                                        */
/*                                                                            */
/* Reads a thirty-two-bit little-endian value.  BMP's header is built         */
/* almost entirely from these.                                                */
/*                                                                            */
/* Arguments:                                                                 */
/*     rdr         : The reader.  A null or unbound one is refused.           */
/*     puValueOut  : Receives the value, or 0 on failure.  A null pointer     */
/*                   is refused.                                              */
/*                                                                            */
/* Returns:                                                                   */
/*     int       : TRUE when four bytes were available and read.              */
/*----------------------------------------------------------------------------*/
int BYTER_TryReadU32LE(BYTER_strctReader *rdr, uint32_t *puValueOut)
{
    if (puValueOut == 0)
    {   /* There is no destination for this field. */
        return(FALSE);
    }

    /* Zero until the value is whole, as in BYTER_TryReadU8. */
    *puValueOut = 0;

    if (BYTER_Remaining(rdr) < 4)
    {   /* Fewer than four bytes left. */
        return(FALSE);
    }

    /* The first byte is the lowest; cast as BYTER_TryReadU32BE casts. */
    *puValueOut = ((uint32_t)rdr->BYTER_pData[rdr->BYTER_iPos + 3] << 24)
                  | ((uint32_t)rdr->BYTER_pData[rdr->BYTER_iPos + 2] << 16)
                  | ((uint32_t)rdr->BYTER_pData[rdr->BYTER_iPos + 1] << 8)
                  | (uint32_t)rdr->BYTER_pData[rdr->BYTER_iPos];
    /* All four bytes are spoken for. */
    rdr->BYTER_iPos = rdr->BYTER_iPos + 4;

    /* Four bytes consumed, least significant first. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* BYTER_TryReadBytes:                                                        */
/*                                                                            */
/* Reads a run of bytes into a NEW array.  Convenient where the run has a     */
/* lifetime of its own -- GIF's signature and application identifier,         */
/* JPEG's APP tags, this library's callers -- but it allocates, so a          */
/* decoder copying pixel data should use BYTER_TryReadInto instead.           */
/*                                                                            */
/* Arguments:                                                                 */
/*     rdr           : The reader.  A null or unbound one is refused.         */
/*     iCount        : Bytes to read.  Zero succeeds with an empty array:     */
/*                     a one-byte allocation holding no data, so that a       */
/*                     non-null result still means success.                   */
/*     ppValueOut    : Receives the new array, or null on failure.  A null    */
/*                     pointer is refused.                                    */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when iCount bytes were available and the allocation         */
/*           succeeded; the caller frees the returned array, whose length is  */
/*           iCount.  FALSE leaves a null output and the cursor unmoved -- an */
/*           allocation failure included.                                     */
/*----------------------------------------------------------------------------*/
int BYTER_TryReadBytes(BYTER_strctReader *rdr, int iCount, uint8_t **ppValueOut)
{
    uint8_t *pNew;
    size_t iAllocation;

    if (ppValueOut == 0)
    {   /* There is nowhere to hand the array back. */
        return(FALSE);
    }

    /* Null until the copy is whole, so a refusal hands nothing back. */
    *ppValueOut = 0;

    if (rdr == 0 || rdr->BYTER_pData == 0 || iCount < 0)
    {   /* A null or unbound reader cannot produce a run, and a negative   */
        /* count has no meaning.                                           */
        return(FALSE);
    }

    if (iCount > BYTER_Remaining(rdr))
    {   /* Not enough left; refuse rather than returning a short array. */
        return(FALSE);
    }

    /* The run in an array of its own, and the cursor past it.  The tests     */
    /* above bound the copy, so a count read from a damaged file cannot ask   */
    /* for more bytes than the window holds.  malloc(0) may return null, so   */
    /* an empty run takes a one-byte allocation instead: a non-null result    */
    /* with no data in it, telling an empty array from a failed read.         */
    iAllocation = (size_t)iCount;
    if (iCount == 0)
    {   /* An empty run: one byte allocated, none of it data. */
        iAllocation = 1;
    }

    /* The new array is this function's until the finished copy is handed   */
    /* to the caller.                                                       */
    pNew = malloc(iAllocation);
    if (pNew == 0)
    {   /* Out of memory: FALSE, the cursor unmoved. */
        return(FALSE);
    }

    if (iCount > 0)
    {   /* Copy the run's bytes; an empty run's one byte holds no data. */
        memcpy(pNew, rdr->BYTER_pData + rdr->BYTER_iPos, (size_t)iCount);
    }

    /* The cursor past the completed copy. */
    rdr->BYTER_iPos = rdr->BYTER_iPos + iCount;
    /* Handed over only now the copy is done. */
    *ppValueOut = pNew;

    /* The caller owns the returned array outright, frees it with free,   */
    /* and reads iCount bytes from it.                                    */
    return(TRUE);
}

/*-----------------------------------------------------------------------------*/
/* BYTER_TryReadInto:                                                          */
/*                                                                             */
/* Reads a run of bytes into a caller-supplied array, allocating               */
/* nothing.  This is the form a decoder uses inside a loop: pulling            */
/* scanline after scanline into one reused buffer rather than                  */
/* allocating and freeing a fresh array per row -- an image's worth            */
/* of allocation work per decode.                                              */
/*                                                                             */
/* Arguments:                                                                  */
/*     rdr          : The reader.  A null or unbound one is refused.           */
/*     mbufDestIo   : Destination buffer and its length, written in place; a   */
/*                    null pointer is refused, as is a run that would not      */
/*                    fit.  It may overlap the source.                         */
/*     iDestOffset  : Index in the destination to start writing at.            */
/*     iCount       : Bytes to read.                                           */
/*                                                                             */
/* Returns:                                                                    */
/*     int         : TRUE when iCount bytes were available in the              */
/*                    window AND fit in the destination; FALSE                 */
/*                    otherwise, with nothing written and the cursor           */
/*                    unchanged.                                               */
/*-----------------------------------------------------------------------------*/
int BYTER_TryReadInto(BYTER_strctReader *rdr, IMG_strctBytes mbufDestIo, int iDestOffset, int iCount)
{
    uint8_t *pDestIo;
    int iDestLength;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pDestIo = mbufDestIo.IMGBY_pData;
    iDestLength = mbufDestIo.IMGBY_iCount;

    if (rdr == 0 || rdr->BYTER_pData == 0 || pDestIo == 0
        || iDestLength < 0 || iDestOffset < 0 || iCount < 0)
    {   /* A missing reader, source or destination, or a negative length,   */
        /* offset or count: refused with nothing written and the cursor     */
        /* unchanged.                                                       */
        return(FALSE);
    }

    if (iCount > BYTER_Remaining(rdr))
    {   /* Not enough bytes left in the window. */
        return(FALSE);
    }

    /* Subtraction again, for the same overflow reason as the            */
    /* initialization: this bound is checked against a caller-supplied   */
    /* offset and count, either of which can be large.                   */
    if (iDestOffset > iDestLength || iCount > iDestLength - iDestOffset)
    {   /* Would run off the end of the destination. */
        return(FALSE);
    }

    if (iCount > 0)
    {   /* memmove, not memcpy: a destination overlapping the source is   */
        /* copied correctly, where memcpy's result would be undefined.    */
        memmove(pDestIo + iDestOffset, rdr->BYTER_pData + rdr->BYTER_iPos,
                (size_t)iCount);
    }

    /* Both ends were tested, so the copy stays within both buffers; then   */
    /* the cursor past the run.                                             */
    rdr->BYTER_iPos = rdr->BYTER_iPos + iCount;

    /* iCount bytes copied into the caller's buffer, nothing allocated. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* BYTER_Release:                                                             */
/*                                                                            */
/* Clears a reader's borrowed window, leaving it unbound.  It never frees     */
/* the source bytes or arrays BYTER_TryReadBytes returned, which belong to    */
/* their callers.                                                             */
/*                                                                            */
/* Arguments:                                                                 */
/*     rdr : The caller's record, possibly never initialized; a null          */
/*           pointer does nothing.                                            */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the record is released; repeated calls have the same effect.    */
/*----------------------------------------------------------------------------*/
void BYTER_Release(BYTER_strctReader *rdr)
{
    if (rdr == 0)
    {   /* There is no borrowed state to clear. */
        return;
    }

    /* Only writes are needed, so even a never-initialized record is safe. */
    rdr->BYTER_pData = 0;
    rdr->BYTER_iStart = 0;
    rdr->BYTER_iEnd = 0;
    rdr->BYTER_iPos = 0;
}
