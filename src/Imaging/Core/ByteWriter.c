/*--------------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                               */
/* Copyright (c) 2026 B. C. Services                                              */
/*                                                                                */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for      */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.            */
/*--------------------------------------------------------------------------------*/
/* ByteWriter.c -- a growable output buffer for encoders           (BYTEW_)       */
/*--------------------------------------------------------------------------------*/
/* The mirror of BYTER_strctReader, and every encoder's output sink.  The write   */
/* functions pair one for one with the reader's reads, so an encoder and its      */
/* decoder read as reflections of each other and a mismatched endianness          */
/* between the two shows up as a visible asymmetry in the source rather than      */
/* as a corrupt file.                                                             */
/*                                                                                */
/* WHY NAMED BYTE-ORDER WRITES.  A plain growable byte buffer has no notion of    */
/* byte order, so every encoder would spell out the shifts at each call site --   */
/* which is exactly where an endianness bug hides, and exactly what naming        */
/* BYTEW_WriteU32BE prevents.                                                     */
/*                                                                                */
/* GROWTH IS BY DOUBLING, which keeps the total copying done over the life of a   */
/* buffer proportional to its final size rather than to its size squared.  Near   */
/* the signed length ceiling a doubling no longer fits, and growth halves the     */
/* gap to that ceiling instead; each such growth copies the whole buffer, so the  */
/* bound holds only below about a gigabyte.  An encoder that knows how big its    */
/* output will be should say so at initialization: an upper bound avoids the      */
/* regrowth entirely, a rough figure most of it.                                  */
/*                                                                                */
/* TWO KINDS OF WRITER.  BYTEW_Init makes one that owns and grows its buffer;     */
/* BYTEW_OverBuffer one fixed over a caller's buffer, which refuses a write past  */
/* its end and sets BYTEW_bOverflow.  A window of a caller's buffer needs no      */
/* form of its own, since a pointer can already start inside a buffer.  Every     */
/* write here answers TRUE or FALSE, refusing a null or unbound writer.           */
/*                                                                                */
/* PORTABILITY: pure array handling and integer arithmetic.  No memcpy of a       */
/* wider integer into the bytes, whose byte order follows the host; the shifts    */
/* below are explicit.                                                            */
/*--------------------------------------------------------------------------------*/

/* ByteWriter.h: the writer record and these functions' declarations, and the    */
/* IMG_strctBytes memory buffer they take; ImagingDefs.h: TRUE and FALSE;        */
/* limits.h: INT_MAX, the signed length ceiling; stdlib.h: malloc and free for   */
/* a growing writer's buffer and BYTEW_ToArray's copy; string.h: memcpy for      */
/* those copies and memmove for BYTEW_WriteBytes.                                */
#include "ByteWriter.h"
#include "../ImagingDefs.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/*----------------------------------------------------------------------------*/
/* Used when the caller gives no useful hint.  256 bytes is enough            */
/* for a PNG header plus its first chunks, or a whole QOI header, so          */
/* the common small cases never regrow at all.                                */
/*----------------------------------------------------------------------------*/
#define BYTEW_DEFAULT_CAPACITY 256 // bytes, before the first growth

/* Private functions -- documentation table. */
static int Bytew_Reserve(BYTEW_strctWriter *bw, int iExtra,
                         uint8_t **ppOldBuffer); // grow for a whole write; optionally transfer the old allocation until a bulk source copy finishes

/*------------------------------------------------------------------------------*/
/* BYTEW_Init:                                                                  */
/*                                                                              */
/* Creates an empty writer.  One initializer only, taking a capacity            */
/* hint, because a parameterless sibling would be a second callable             */
/* sharing this name -- so a caller with no useful estimate passes 0            */
/* and gets the default.                                                        */
/*                                                                              */
/* The hint is worth giving where it is known.  An encoder that has             */
/* already computed its output size, as QOI's worst case and BMP's              */
/* exact size both can be, avoids every growth allocation and prefix copy       */
/* by passing it here; BYTEW_ToArray still makes its one final copy.            */
/*                                                                              */
/* Supply a fresh or released record: a live growing writer is released first,  */
/* or Init would abandon its allocation.  Out of memory leaves the record       */
/* released.                                                                    */
/*                                                                              */
/* Arguments:                                                                   */
/*     bw                : The caller's record; no prior setup needed.  A null  */
/*                         pointer is refused.                                  */
/*     iInitialCapacity  : Expected output size in bytes.  Zero or              */
/*                         negative means "no estimate", and the                */
/*                         default is used. A wrong hint does not change the    */
/*                         written bytes; it can cost growth or unused storage, */
/*                         and allocation can fail.                             */
/*                                                                              */
/* Returns:                                                                     */
/*     int : TRUE gives an empty writer; FALSE means a null record or no        */
/*           memory for the buffer.                                             */
/*------------------------------------------------------------------------------*/
int BYTEW_Init(BYTEW_strctWriter *bw, int iInitialCapacity)
{
    int iCapacity;
    uint8_t *pBuffer;

    if (bw == 0)
    {   /* There is no destination for the owned state. */
        return(FALSE);
    }

    /* Establish the cleanup state with writes only, before allocating: a   */
    /* growing writer that owns its buffer, nothing refused yet.            */
    bw->BYTEW_pBuffer = 0;
    bw->BYTEW_iCapacity = 0;
    bw->BYTEW_iCount = 0;
    bw->BYTEW_bFixed = FALSE;
    bw->BYTEW_bOverflow = FALSE;

    if (iInitialCapacity > 0)
    {   /* Caller supplied a real estimate; trust it. */
        iCapacity = iInitialCapacity;
    }
    else
    {   /* No estimate, or a nonsensical one; fall back to the default. */
        iCapacity = BYTEW_DEFAULT_CAPACITY;
    }

    /* A capacity of at least one, which Bytew_Reserve's doubling         */
    /* relies on to terminate, and nothing written yet.                   */
    /* pBuffer is locally owned until committed to the caller's writer.   */
    pBuffer = malloc((size_t)iCapacity);
    if (pBuffer == 0)
    {   /* Out of memory: FALSE, the record left released. */
        return(FALSE);
    }

    /* Ownership moves into the record. No bytes are live until written. */
    bw->BYTEW_pBuffer = pBuffer;
    bw->BYTEW_iCapacity = iCapacity;

    /* Every later write may now use the same reserve path. */
    return(TRUE);
}

/*------------------------------------------------------------------------------*/
/* BYTEW_OverBuffer:                                                            */
/*                                                                              */
/* Makes an empty writer whose bytes go into the CALLER's buffer, from index 0, */
/* and which never grows: a write that would pass iCapacity is refused before   */
/* any byte of it is placed, and BYTEW_bOverflow is set so the caller can tell  */
/* that refusal from any other.  The buffer forms use it so an encode           */
/* allocates no output of its own; the caller sizes the buffer from the form's  */
/* sizing function, whose figure the output cannot pass, or passes a smaller    */
/* one and is told when the output does not fit.  The buffer stays the          */
/* caller's: BYTEW_Release clears the record and never frees it.                */
/*                                                                              */
/* A window of a larger buffer needs no separate form: the caller passes the    */
/* window's own start and capacity, IMG_Bytes(pOut + iOutOffset,                */
/* iOutCapacity), which is how the encoders' Into forms take their output       */
/* window.                                                                      */
/*                                                                              */
/* Arguments:                                                                   */
/*     bw         : The caller's record; no prior setup needed, but not a live  */
/*                  growing writer (Release that first).  A null pointer is     */
/*                  refused.                                                    */
/*     mbufBuffer : The caller's buffer and its capacity, written from index 0; */
/*                  a null pointer or a capacity below 1 is refused.            */
/*                                                                              */
/* Returns:                                                                     */
/*     int : TRUE gives an empty fixed writer; FALSE means an invalid argument, */
/*           with the record left released.                                     */
/*------------------------------------------------------------------------------*/
int BYTEW_OverBuffer(BYTEW_strctWriter *bw, IMG_strctBytes mbufBuffer)
{
    uint8_t *pBuffer;
    int iCapacity;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pBuffer = mbufBuffer.IMGBY_pData;
    iCapacity = mbufBuffer.IMGBY_iCount;

    if (bw == 0)
    {   /* There is no record to set up. */
        return(FALSE);
    }

    /* The released state first, so a refusal below leaves a record that   */
    /* Release and Length both handle.                                     */
    bw->BYTEW_pBuffer = 0;
    bw->BYTEW_iCapacity = 0;
    bw->BYTEW_iCount = 0;
    bw->BYTEW_bFixed = FALSE;
    bw->BYTEW_bOverflow = FALSE;

    if (pBuffer == 0 || iCapacity < 1)
    {   /* No buffer, or none to write into: a caller bug, refused. */
        return(FALSE);
    }

    /* The caller's buffer, borrowed, with growth switched off. */
    bw->BYTEW_pBuffer = pBuffer;
    bw->BYTEW_iCapacity = iCapacity;
    bw->BYTEW_bFixed = TRUE;

    /* An empty writer over the caller's buffer. */
    return(TRUE);
}

/*--------------------------------------------------------------------------------*/
/* BYTEW_Length:                                                                  */
/*                                                                                */
/* Bytes written so far.  Note this is the LENGTH, not the capacity;              */
/* the underlying array is usually larger and its tail is stale or uninitialized. */
/*                                                                                */
/* Arguments:                                                                     */
/*     bw : The writer.  A null or unbound (zeroed or released) one is accepted.  */
/*                                                                                */
/* Returns:                                                                       */
/*     int : Count of live bytes, from index 0; zero for a null or unbound        */
/*           writer.                                                              */
/*--------------------------------------------------------------------------------*/
int BYTEW_Length(const BYTEW_strctWriter *bw)
{
    if (bw == 0 || bw->BYTEW_pBuffer == 0)
    {   /* No allocation contains a live output prefix. */
        return(0);
    }

    /* The write cursor, which is also the live length. */
    return(bw->BYTEW_iCount);
}

/*----------------------------------------------------------------------------*/
/* BYTEW_Buffer:                                                              */
/*                                                                            */
/* Exposes the LIVE internal array, without copying.                          */
/*                                                                            */
/* *** CAPACITY IS NOT THE DATA LENGTH. *** Only the first                    */
/* BYTEW_Length() bytes are meaningful; everything after them is              */
/* stale or uninitialized, and a caller that uses BYTEW_iCapacity instead of  */
/* BYTEW_Length will read rubbish.  The reference is also invalidated         */
/* by the next write that triggers a growth.  For a fixed writer              */
/* (BYTEW_OverBuffer) it is the caller's own buffer, which never moves.       */
/*                                                                            */
/* It exists so an encoder can CRC the chunk bytes it has just written        */
/* without BYTEW_ToArray copying the entire output once per chunk.  Part of   */
/* the writer's documented surface (the API reference's byte writers); the    */
/* PNG encoder writes each chunk straight into its output buffer              */
/* (Png_WriteChunkInto) and takes the CRC there, so nothing in this library   */
/* calls it.  For anything else, use BYTEW_ToArray.                           */
/*                                                                            */
/* Arguments:                                                                 */
/*     bw : The writer.  A null one answers null.                             */
/*                                                                            */
/* Returns:                                                                   */
/*     uint8_t * : The live buffer, or null if unbound.                       */
/*               Valid only up to BYTEW_Length(),                             */
/*               and only until the next write that grows it or Release.      */
/*----------------------------------------------------------------------------*/
uint8_t *BYTEW_Buffer(const BYTEW_strctWriter *bw)
{
    if (bw == 0)
    {   /* There is no view to borrow. */
        return(0);
    }

    /* Deliberately the live array, with the caveats above. */
    return(bw->BYTEW_pBuffer);
}

/*----------------------------------------------------------------------------*/
/* BYTEW_ToArray:                                                             */
/*                                                                            */
/* Produces a new array holding exactly the bytes written, trimmed to         */
/* the live length.  This is what an encoder hands back to its caller         */
/* as the finished file.                                                      */
/*                                                                            */
/* Always copies, and always should: handing out the internal buffer          */
/* as a result would give the caller writer-owned storage that a later        */
/* write could still mutate. Growth or Release could free it; the             */
/* returned count excludes unused capacity.                                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     bw          : The writer.  A null or unbound one is refused.           */
/*     ppDataOut   : Receives the new array, which the caller frees with      */
/*                   free, apart from the writer; null on failure.  A null    */
/*                   pointer is refused.                                      */
/*     piLengthOut : Receives the array's length; zero on failure.  A null    */
/*                   pointer is refused.                                      */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE hands back exactly the BYTEW_Length() bytes written, in an  */
/*           array the caller owns outright; FALSE hands back nothing -- out  */
/*           of memory included.                                              */
/*----------------------------------------------------------------------------*/
int BYTEW_ToArray(const BYTEW_strctWriter *bw, uint8_t **ppDataOut,
                  int *piLengthOut)
{
    uint8_t *pExact;
    size_t iAllocation;

    if (ppDataOut == 0 || piLengthOut == 0)
    {   /* Both ownership and logical length must be handed back together. */
        return(FALSE);
    }

    /* Absence is reported until the whole copy is ready for transfer. */
    *ppDataOut = 0;
    *piLengthOut = 0;

    if (bw == 0 || bw->BYTEW_pBuffer == 0)
    {   /* An unbound record has no output allocation to copy. */
        return(FALSE);
    }

    /* An empty result still needs a non-null array, and malloc(0) may    */
    /* return null, so an empty writer's copy takes one byte holding no   */
    /* data, its length reported as zero.                                 */
    iAllocation = (size_t)bw->BYTEW_iCount;
    if (iAllocation == 0)
    {   /* Nothing written: one byte allocated, none of it data. */
        iAllocation = 1;
    }

    /* Storage for exactly the bytes written, and those bytes in it; the      */
    /* new array is this function's until the finished copy is handed back.   */
    pExact = malloc(iAllocation);
    if (pExact == 0)
    {   /* Leave both outputs absent and all writer state untouched. */
        return(FALSE);
    }

    if (bw->BYTEW_iCount > 0)
    {   /* Only the live prefix belongs in the result, never the spare tail. */
        memcpy(pExact, bw->BYTEW_pBuffer, (size_t)bw->BYTEW_iCount);
    }

    /* Exactly the live bytes, in an array the caller owns. */
    *ppDataOut = pExact;
    *piLengthOut = bw->BYTEW_iCount;

    /* The caller may release the writer and retain this result. */
    return(TRUE);
}

/*-----------------------------------------------------------------------------*/
/* Bytew_Reserve:                                                              */
/*                                                                             */
/* Ensures the buffer can hold iExtra more bytes, growing it if not.           */
/* Private: every nonempty public write calls it first, so no encoder ever has */
/* to think about capacity.                                                    */
/*                                                                             */
/* Growth doubles until the requirement fits, and once a doubling would pass   */
/* the signed length ceiling it goes halfway from the size reached to that     */
/* ceiling instead, never less than what is needed. Growing exactly would      */
/* make an encoder that appends one byte at a time reallocate and copy on      */
/* EVERY byte, turning a linear encode into a quadratic one -- and an exact    */
/* fit near the ceiling would do just that where the copies are largest;       */
/* halving the gap leaves room every time without asking for the whole         */
/* limit at once.                                                              */
/*                                                                             */
/* Arguments:                                                                  */
/*     bw : A bound writer, growing or fixed.                                  */
/*     iExtra  : Additional bytes about to be written.                         */
/*     ppOldBuffer : Optional output retaining a replaced allocation until     */
/*                   a bulk source copy finishes; the caller then frees it.    */
/*                   Without this output, Reserve frees replaced storage.      */
/*                                                                             */
/* Returns:                                                                    */
/*     int : TRUE means the buffer is large enough; FALSE means invalid        */
/*           state, a request past the signed ceiling, a full fixed writer     */
/*           (BYTEW_bOverflow set) or no memory -- the written bytes           */
/*           unchanged.                                                        */
/*-----------------------------------------------------------------------------*/
static int Bytew_Reserve(BYTEW_strctWriter *bw, int iExtra,
                         uint8_t **ppOldBuffer)
{
    uint8_t *pGrown;
    uint8_t *pOld;
    int64_t lNeeded;
    int64_t lCapacity;

    if (ppOldBuffer != 0)
    {   /* A caller retaining old storage receives ownership only on growth. */
        *ppOldBuffer = 0;
    }

    if (bw == 0 || bw->BYTEW_pBuffer == 0 || iExtra < 0)
    {   /* Reserving requires a live writer and a nonnegative request. */
        return(FALSE);
    }

    /* In int64_t, so the sum cannot wrap past int and pass as small. */
    lNeeded = (int64_t)bw->BYTEW_iCount + (int64_t)iExtra;

    if (lNeeded <= (int64_t)bw->BYTEW_iCapacity)
    {   /* Already big enough -- the overwhelmingly common case, and it allocates nothing. */
        return(TRUE);
    }

    if (bw->BYTEW_bFixed)
    {   /* A writer over a caller's buffer (BYTEW_OverBuffer) never grows: the   */
        /* write would pass the buffer's end, so it is refused here, before a    */
        /* byte is placed, and marked as an overflow so a buffer form can        */
        /* answer that the caller's output buffer is too small.                  */
        bw->BYTEW_bOverflow = TRUE;
        return(FALSE);
    }

    if (lNeeded > (int64_t)INT_MAX)
    {   /* Beyond the signed length limit: this output cannot be represented.   */
        /* The writer sees byte counts, not image validity; report failure.     */
        return(FALSE);
    }

    /* Doubled from the present size while a doubling stays within an   */
    /* int, which is every growth an ordinary encode makes.             */
    lCapacity = (int64_t)bw->BYTEW_iCapacity;

    while (lCapacity < lNeeded && (lCapacity * 2) <= (int64_t)INT_MAX)
    {   /* One doubling per iteration, until it fits.  The loop,      */
        /* rather than a single doubling, covers a write far larger   */
        /* than the current capacity -- a whole scanline into a       */
        /* fresh writer, say.                                         */
        lCapacity = lCapacity * 2;
    }

    if (lCapacity < lNeeded)
    {   /* The next doubling would pass the limit: halfway to it   */
        /* instead, leaving room for the writes that follow.       */
        lCapacity = lCapacity + (((int64_t)INT_MAX - lCapacity) / 2);

        if (lCapacity < lNeeded)
        {   /* The need lies nearer the limit than halfway: exactly   */
            /* that, as nothing smaller holds it.                     */
            lCapacity = lNeeded;
        }
    }

    /* Only the live bytes move, and the old array goes: any pointer into       */
    /* the old storage is stale after successful growth.  A separate            */
    /* allocation rather than realloc, because a bulk write whose source lies   */
    /* inside the old storage must keep it alive through its copy (the          */
    /* ppOldBuffer hand-over below); pGrown is local until committed.           */
    pGrown = malloc((size_t)lCapacity);
    if (pGrown == 0)
    {   /* The old live allocation remains owned and usable by the writer. */
        return(FALSE);
    }

    if (bw->BYTEW_iCount > 0)
    {   /* Transfer only live bytes; unused capacity has no defined data. */
        memcpy(pGrown, bw->BYTEW_pBuffer, (size_t)bw->BYTEW_iCount);
    }

    /* Commit the new allocation only after it contains the live prefix. */
    pOld = bw->BYTEW_pBuffer;
    bw->BYTEW_pBuffer = pGrown;
    bw->BYTEW_iCapacity = (int)lCapacity;

    if (ppOldBuffer != 0)
    {   /* Ownership moves to the bulk writer until its source is consumed. */
        *ppOldBuffer = pOld;
    }
    else
    {   /* Scalar writes have no source view to retain in the old allocation. */
        free(pOld);
    }

    /* Count is unchanged; the caller still commits its complete new field. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* BYTEW_WriteU8:                                                             */
/*                                                                            */
/* Appends one byte.  Takes an int for symmetry with                          */
/* BYTER_TryReadU8 and because callers almost always have an int in           */
/* hand; only the low eight bits are used, and higher bits are                */
/* discarded silently.                                                        */
/*                                                                            */
/* Silently rather than by refusing, because masking to eight bits is         */
/* what every caller wants at these sites -- a computed pixel value,          */
/* a packed bitfield -- and a check would turn ordinary arithmetic            */
/* into an error path with no benefit.                                        */
/*                                                                            */
/* Arguments:                                                                 */
/*     bw      : The writer.  A null or unbound one is refused.               */
/*     iValue  : Value whose low eight bits are appended.                     */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE appends the whole field; FALSE writes nothing -- an invalid */
/*           writer, a full fixed writer (BYTEW_bOverflow set) or no memory.  */
/*----------------------------------------------------------------------------*/
int BYTEW_WriteU8(BYTEW_strctWriter *bw, int iValue)
{
    /* Room first: Bytew_Reserve may replace the array written below. */
    if (!Bytew_Reserve(bw, 1, 0))
    {   /* No byte may be written until capacity for the whole field exists. */
        return(FALSE);
    }

    /* The low eight bits at the write position, and the position on. */
    bw->BYTEW_pBuffer[bw->BYTEW_iCount] = (uint8_t)((uint32_t)iValue & UINT32_C(0xFF));
    bw->BYTEW_iCount = bw->BYTEW_iCount + 1;

    /* The newly appended byte is now part of the live prefix. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* BYTEW_WriteU16BE:                                                          */
/*                                                                            */
/* Appends a sixteen-bit value most significant byte first, the order a       */
/* JPEG marker segment's length and its frame header's dimensions use (the    */
/* JPEG encoder is its caller).                                               */
/*                                                                            */
/* Arguments:                                                                 */
/*     bw      : The writer.  A null or unbound one is refused.               */
/*     iValue  : Value whose low sixteen bits are appended.                   */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE appends the whole field; FALSE writes nothing -- an invalid */
/*           writer, a full fixed writer (BYTEW_bOverflow set) or no memory.  */
/*----------------------------------------------------------------------------*/
int BYTEW_WriteU16BE(BYTEW_strctWriter *bw, int iValue)
{
    /* Room first, as in BYTEW_WriteU8. */
    if (!Bytew_Reserve(bw, 2, 0))
    {   /* A failed allocation must not leave half a field in the output. */
        return(FALSE);
    }

    /* The high byte first, then the position on past both.                   */
    /* Use an unsigned representation so negative right shifts are defined.   */
    bw->BYTEW_pBuffer[bw->BYTEW_iCount] = (uint8_t)((uint32_t)iValue >> 8);
    bw->BYTEW_pBuffer[bw->BYTEW_iCount + 1] = (uint8_t)iValue;
    bw->BYTEW_iCount = bw->BYTEW_iCount + 2;

    /* Both high-first bytes are now live. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* BYTEW_WriteU16LE:                                                          */
/*                                                                            */
/* Appends a sixteen-bit value least significant byte first, the              */
/* order GIF and BMP use.                                                     */
/*                                                                            */
/* Arguments:                                                                 */
/*     bw      : The writer.  A null or unbound one is refused.               */
/*     iValue  : Value whose low sixteen bits are appended.                   */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE appends the whole field; FALSE writes nothing -- an invalid */
/*           writer, a full fixed writer (BYTEW_bOverflow set) or no memory.  */
/*----------------------------------------------------------------------------*/
int BYTEW_WriteU16LE(BYTEW_strctWriter *bw, int iValue)
{
    /* Room first, as in BYTEW_WriteU8. */
    if (!Bytew_Reserve(bw, 2, 0))
    {   /* Reserve both bytes before touching the output prefix. */
        return(FALSE);
    }

    /* The low byte first, then the position on past both.                    */
    /* Use an unsigned representation so negative right shifts are defined.   */
    bw->BYTEW_pBuffer[bw->BYTEW_iCount] = (uint8_t)iValue;
    bw->BYTEW_pBuffer[bw->BYTEW_iCount + 1] = (uint8_t)((uint32_t)iValue >> 8);
    bw->BYTEW_iCount = bw->BYTEW_iCount + 2;

    /* Both low-first bytes are now live. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* BYTEW_WriteU32BE:                                                          */
/*                                                                            */
/* Appends a thirty-two-bit value most significant byte first.  Every         */
/* PNG chunk length and every PNG CRC goes out through this function, as do   */
/* QOI's header width and height.                                             */
/*                                                                            */
/* Arguments:                                                                 */
/*     bw      : The writer.  A null or unbound one is refused.               */
/*     uValue  : The value to append.                                         */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE appends the whole field; FALSE writes nothing -- an invalid */
/*           writer, a full fixed writer (BYTEW_bOverflow set) or no memory.  */
/*----------------------------------------------------------------------------*/
int BYTEW_WriteU32BE(BYTEW_strctWriter *bw, uint32_t uValue)
{
    /* Room first, as in BYTEW_WriteU8. */
    if (!Bytew_Reserve(bw, 4, 0))
    {   /* No partial field may be published when growth fails. */
        return(FALSE);
    }

    /* The highest byte first, then the position on past all four. */
    bw->BYTEW_pBuffer[bw->BYTEW_iCount] = (uint8_t)(uValue >> 24);
    bw->BYTEW_pBuffer[bw->BYTEW_iCount + 1] = (uint8_t)(uValue >> 16);
    bw->BYTEW_pBuffer[bw->BYTEW_iCount + 2] = (uint8_t)(uValue >> 8);
    bw->BYTEW_pBuffer[bw->BYTEW_iCount + 3] = (uint8_t)uValue;
    bw->BYTEW_iCount = bw->BYTEW_iCount + 4;

    /* The complete high-byte-first field belongs to the live prefix. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* BYTEW_WriteU32LE:                                                          */
/*                                                                            */
/* Appends a thirty-two-bit value least significant byte first, the           */
/* order BMP's header fields use.                                             */
/*                                                                            */
/* Arguments:                                                                 */
/*     bw      : The writer.  A null or unbound one is refused.               */
/*     uValue  : The value to append.                                         */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE appends the whole field; FALSE writes nothing -- an invalid */
/*           writer, a full fixed writer (BYTEW_bOverflow set) or no memory.  */
/*----------------------------------------------------------------------------*/
int BYTEW_WriteU32LE(BYTEW_strctWriter *bw, uint32_t uValue)
{
    /* Room first, as in BYTEW_WriteU8. */
    if (!Bytew_Reserve(bw, 4, 0))
    {   /* Leave output untouched until capacity for the complete field exists. */
        return(FALSE);
    }

    /* The lowest byte first, then the position on past all four. */
    bw->BYTEW_pBuffer[bw->BYTEW_iCount] = (uint8_t)uValue;
    bw->BYTEW_pBuffer[bw->BYTEW_iCount + 1] = (uint8_t)(uValue >> 8);
    bw->BYTEW_pBuffer[bw->BYTEW_iCount + 2] = (uint8_t)(uValue >> 16);
    bw->BYTEW_pBuffer[bw->BYTEW_iCount + 3] = (uint8_t)(uValue >> 24);
    bw->BYTEW_iCount = bw->BYTEW_iCount + 4;

    /* All low-byte-first bytes are committed together. */
    return(TRUE);
}

/*------------------------------------------------------------------------------*/
/* BYTEW_WriteBytes:                                                            */
/*                                                                              */
/* Appends a run of bytes from a source array.  The bulk path: pixel            */
/* data, compressed chunk payloads, palettes.                                   */
/*                                                                              */
/* The source remains borrowed and may overlap the writer's allocation,         */
/* including across growth.                                                     */
/*                                                                              */
/* Arguments:                                                                   */
/*     bw      : The writer.  A null or unbound one is refused.                 */
/*     mbufSrc : The source buffer and its length, borrowed and not modified;   */
/*               a null pointer or a negative length is refused.  A source      */
/*               inside the writer's own buffer is copied correctly, but the    */
/*               caller's pointer to it is stale once a write has grown it.     */
/*     iOffset : Index of the first byte to copy; refused when negative or      */
/*               past the source's end.                                         */
/*     iLength : Count of bytes to copy; refused when negative or running past  */
/*               the source's end.  Zero is legal and does nothing.             */
/*                                                                              */
/* Returns:                                                                     */
/*     int : TRUE appends the whole run; FALSE writes nothing -- an invalid     */
/*           writer or run, a full fixed writer (BYTEW_bOverflow set) or no     */
/*           memory.                                                            */
/*------------------------------------------------------------------------------*/
int BYTEW_WriteBytes(BYTEW_strctWriter *bw, IMG_strctBytes mbufSrc, int iOffset, int iLength)
{
    uint8_t *pSrc;
    int iSrcLength;
    uint8_t *pOld;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pSrc = mbufSrc.IMGBY_pData;
    iSrcLength = mbufSrc.IMGBY_iCount;

    if (bw == 0 || bw->BYTEW_pBuffer == 0 || pSrc == 0
        || iSrcLength < 0 || iOffset < 0 || iLength < 0)
    {   /* Caller bug: this is the encoder's own data, not file input.     */
        /* Negative index or count is a programming error, not bad data.   */
        return(FALSE);
    }

    /* Subtraction, same overflow reasoning as everywhere else a   */
    /* caller-supplied offset and length are added together.       */
    if (iOffset > iSrcLength || iLength > iSrcLength - iOffset)
    {   /* The requested run runs off the end of the source. */
        return(FALSE);
    }

    if (iLength == 0)
    {   /* Nothing to do; avoid a pointless Reserve and memmove. */
        return(TRUE);
    }

    /* Room first, as in BYTEW_WriteU8. */
    if (!Bytew_Reserve(bw, iLength, &pOld))
    {   /* The original writer and source allocation remain usable on failure. */
        return(FALSE);
    }

    /* The run at the write position, and the position on past it.                */
    /* Reserve kept old storage alive when it grew. This preserves a source       */
    /* pointing into that storage; memmove also handles overlap without growth.   */
    memmove(bw->BYTEW_pBuffer + bw->BYTEW_iCount, pSrc + iOffset,
            (size_t)iLength);
    bw->BYTEW_iCount = bw->BYTEW_iCount + iLength;

    /* The source copy is complete, so the replaced allocation is no longer   */
    /* needed. free also accepts null when no growth occurred.                */
    free(pOld);

    /* The writer again owns just one allocation, with the whole run live. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* BYTEW_Release:                                                             */
/*                                                                            */
/* Frees a growing writer's own buffer and clears the record, leaving it      */
/* unbound.  Arrays BYTEW_ToArray returned belong to their callers and are    */
/* never freed here, and neither is a fixed writer's buffer, which was the    */
/* caller's throughout.                                                       */
/*                                                                            */
/* Arguments:                                                                 */
/*     bw : The writer, bound or not, or null (which does nothing).           */
/*                                                                            */
/* Returns:                                                                   */
/*     void : no buffer remains owned; repeated calls are safe.               */
/*----------------------------------------------------------------------------*/
void BYTEW_Release(BYTEW_strctWriter *bw)
{
    if (bw == 0)
    {   /* No owned state exists at a missing record. */
        return;
    }

    if (!bw->BYTEW_bFixed)
    {   /* A growing writer owns its buffer: freed before the sole owning   */
        /* pointer is cleared.  A zeroed or already released record has a   */
        /* null pointer and needs no separate case.                         */
        free(bw->BYTEW_pBuffer);
    }

    /* The record cleared either way; a fixed writer's buffer is left to its   */
    /* owner, the caller.                                                      */
    bw->BYTEW_pBuffer = 0;
    bw->BYTEW_iCapacity = 0;
    bw->BYTEW_iCount = 0;
    bw->BYTEW_bFixed = FALSE;
    bw->BYTEW_bOverflow = FALSE;
}
