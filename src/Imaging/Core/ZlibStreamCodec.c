/*----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                           */
/* Copyright (c) 2026 B. C. Services                                          */
/*                                                                            */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for  */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.        */
/*----------------------------------------------------------------------------*/
/* ZlibStreamCodec.c -- RFC 1950 framing over raw deflate         (ZLIB_)     */
/*----------------------------------------------------------------------------*/
/* PNG does not store raw deflate data.  Its IDAT chunks hold a ZLIB STREAM,  */
/* which is raw deflate wrapped in a two-byte header and a four-byte Adler-32 */
/* trailer (RFC 1950).  zlib 1.3.1, vendored, supplies the raw deflate both   */
/* ways -- each stream opened in raw mode, deliberately with no header of its */
/* own -- so this file is the wrapper that turns it into what PNG actually    */
/* needs.                                                                     */
/*                                                                            */
/* WHY NOT GZIP, WHICH ALSO HAS A HEADER. Because it is the WRONG             */
/* header: gzip (RFC 1952) uses a header of at least ten bytes (optional      */
/* fields can follow), a CRC-32 trailer and a length field. zlib (RFC 1950)   */
/* uses two bytes and an Adler-32. They wrap the same deflate payload and     */
/* are not interchangeable, and reaching for gzip because it "adds the        */
/* header" produces a file no PNG decoder will read.                          */
/*                                                                            */
/* THE STREAM LAYOUT:                                                         */
/*                                                                            */
/*     byte 0        CMF   low nibble  CM = 8, meaning deflate                */
/*                         high nibble CINFO = log2(window) - 8, 7 for 32 KiB */
/*     byte 1        FLG   bits 0-4    FCHECK, chosen so that                 */
/*                                     (CMF * 256 + FLG) is a multiple of 31  */
/*                         bit  5      FDICT, a preset dictionary follows     */
/*                         bits 6-7    FLEVEL, a hint about effort spent      */
/*     bytes 2..n-5        the raw deflate payload                            */
/*     last 4 bytes        Adler-32 of the UNCOMPRESSED data, big-endian      */
/*                                                                            */
/* THE MULTIPLE-OF-31 CHECK is the header's one check value (the method and   */
/* window fields are tested too, below), and it is weak -- roughly one        */
/* random byte pair in 31 passes it. It is still worth applying, because it   */
/* catches the common real failure of handing this function something that    */
/* is not a zlib stream at all.                                               */
/*                                                                            */
/* THE ADLER TRAILER IS VERIFIED ON INFLATE, and that is not optional         */
/* politeness: RFC 1950 section 2.3 has a compliant decompressor check it.    */
/* ZLIB_TryInflateInto -- and ZLIB_TryInflate, its allocating cover -- keeps  */
/* Mono 6.8's input-exhaustion end rule (its zlib-helper.c ReadZStream ends a */
/* read short when input runs out, with no fault), so                         */
/* an unfinished payload is not by itself a refusal: the output so far is     */
/* taken as the whole, and the checksum is what stands between a damaged IDAT */
/* and an image that decodes to plausible garbage.                            */
/*                                                                            */
/* THE OUTPUT CAP IS NOT TIDINESS.  Deflate compresses a megabyte of zeroes   */
/* into about a kilobyte -- near its limit of roughly a thousand to one --    */
/* so a few megabytes of damaged or malformed IDAT can claim gigabytes of     */
/* output, more than a printer's memory holds. Every inflate here takes a     */
/* maximum and stops its output there: ZLIB_TryInflate's iMaxOutput, which    */
/* bounds the inflated bytes and the one buffer it holds at a time, and in    */
/* ZLIB_TryInflateInto the caller's buffer, past which nothing is ever        */
/* written.  A PNG decoder knows exactly how many bytes its IDAT must         */
/* produce, from the dimensions in IHDR, and passes or sizes that.            */
/*                                                                            */
/* THE CALLER'S BUFFERS. ZLIB_TryDeflateInto and ZLIB_TryInflateInto work     */
/* in a buffer the caller passes in and allocate no output of their own, so   */
/* a caller that runs many operations -- a thumbnail render, one image after  */
/* another -- can make its buffers once and reuse them. ZLIB_DeflateBound     */
/* tells a caller how large the deflate buffer must be. ZLIB_TryDeflate and   */
/* ZLIB_TryInflate are the allocating covers over them: each makes a buffer,  */
/* calls its Into form, and hands the output to the caller.                   */
/*                                                                            */
/* A REUSABLE STREAM.  The Into forms still let zlib                          */
/* make its working state for each call.  A caller that wants none of that    */
/* sizes one arena (ZLIB_StreamSizes), opens a stream over it once            */
/* (ZLIB_TryOpenDeflater or ZLIB_TryOpenInflater), runs any number of With    */
/* calls on it, and closes it (ZLIB_CloseStream); zlib allocates from the     */
/* arena and nothing else.                                                    */
/*                                                                            */
/* PORTABILITY: the pinned zlib 1.3.1 is built from source with the library,  */
/* so raw deflate is the same code on every target and no system zlib is      */
/* assumed.  Level 0's stored blocks are written by this file                 */
/* (Zlib_TryStoreBlocksInto); positive levels use Zlib_MapLevel's two zlib    */
/* effort bands.                                                              */
/*----------------------------------------------------------------------------*/

/* Keep borrowed input pointers const in the pinned library's stream ABI. */
#ifndef ZLIB_CONST
#define ZLIB_CONST
#endif

/* This module's declarations; ADLER_Compute for the trailer; TRUE, FALSE and      */
/* IMG_REASON_BYTES; the vendored zlib's raw deflate and inflate; then the C       */
/* library: PRId64 / PRIX32 for the reasons, INT_MAX, va_list and vsnprintf,       */
/* malloc / realloc / free for the allocating covers, memmove for stored blocks.   */
#include "ZlibStreamCodec.h"
#include "Adler32.h"
#include "../ImagingDefs.h"
#include "../vendor/zlib-1.3.1/zlib.h"
#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A different header version must be a deliberate dependency change. */
#if ZLIB_VERNUM != 0x1310
#error This module requires the pinned zlib 1.3.1 headers
#endif

/*----------------------------------------------------------------------------*/
/* ZLIB module:                                                               */
/* Wraps and unwraps RFC 1950 framing around zlib's raw deflate.              */
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* Header field values and structural constants.                              */
/*----------------------------------------------------------------------------*/
#define ZLIB_CM_DEFLATE 8                           // the only compression method RFC 1950 defines
#define ZLIB_CINFO_32K 7                            // log2(32768) - 8; the window this encoder declares, and the largest the decoder accepts (RFC 1950 2.2)
#define ZLIB_HEADER_BYTES 2                         // CMF and FLG
#define ZLIB_ADLER_BYTES 4                          // big-endian Adler-32 trailer
#define ZLIB_CHECK_MODULUS 31                       // (CMF * 256 + FLG) must be a multiple of this
#define ZLIB_FDICT_BIT 0x20                         // FLG bit 5: a preset dictionary follows

/* zlib's raw-mode parameters and the arena's sizes -- documentation table. */
#define ZLIB_RAW_WINDOW_BITS (ZLIB_CINFO_32K + 8)   // raw backend window matching the emitted header
#define ZLIB_MEMORY_LEVEL 8                         // zlib's documented default memory level
#define ZLIB_ARENA_ALIGN 16                         // bytes; every arena block starts on this boundary
#define ZLIB_ARENA_STATE_BYTES 8192                 // bytes allowed for zlib's state record (deflate's ~5.9 KB, inflate's ~7.1 KB in 1.3.1)
#define ZLIB_ARENA_SLACK (8 * ZLIB_ARENA_ALIGN)     // bytes for the arena's first-byte skip and every block's rounding

/*----------------------------------------------------------------------------*/
/* A stored deflate block (RFC 1951 section 3.2.4), the form level 0          */
/* writes -- documentation table.                                             */
/*----------------------------------------------------------------------------*/
#define ZLIB_STORED_MAX 65535                       // largest LEN a stored block's 16-bit field holds, in bytes
#define ZLIB_STORED_HEADER_BYTES 5                  // the BFINAL / BTYPE byte, LEN and NLEN, before each block's data
#define ZLIB_STORED_FINAL 0x01                      // header byte of the last block: BFINAL 1, BTYPE 00 (stored), padding 0
#define ZLIB_STORED_MORE 0x00                       // header byte of a block with more after it: BFINAL 0, BTYPE 00, padding 0

/*----------------------------------------------------------------------------*/
/* FLEVEL, the two-bit effort hint in the top of FLG, which RFC 1950          */
/* section 2.2 says is not needed for decompressing.                          */
/*----------------------------------------------------------------------------*/
#define ZLIB_FLEVEL_FASTEST 0                       // fastest algorithm
#define ZLIB_FLEVEL_FAST 1                          // fast
#define ZLIB_FLEVEL_DEFAULT 2                       // default effort
#define ZLIB_FLEVEL_MAXIMUM 3                       // maximum compression, slowest

/*----------------------------------------------------------------------------*/
/* Default ceiling on ZLIB_TryInflate's output, used when the caller passes   */
/* no estimate, set far above what a thumbnail's IDAT inflates to.  It        */
/* bounds the inflated bytes: the cover holds one buffer at a time, this      */
/* size at worst, plus zlib's working state.  A caller that knows the real    */
/* figure should pass it and get a much tighter bound.                        */
/*----------------------------------------------------------------------------*/
#define ZLIB_DEFAULT_MAX_OUTPUT (64 * 1024 * 1024)  // fallback logical inflate limit, bytes

/*----------------------------------------------------------------------------*/
/* ZLIB_TryInflate's first buffer: at least this many bytes, or four          */
/* times the compressed input when that is more.  Big enough that a           */
/* typical stream inflates on the first try, since every doubling             */
/* after it inflates the whole stream again.                                  */
/*----------------------------------------------------------------------------*/
#define ZLIB_INFLATE_START_BYTES (64 * 1024)        // bytes; never more than the cap

/*----------------------------------------------------------------------------*/
/* How much the deflate bound adds beyond zlib's own compressBound            */
/* figure.  zlib finishes the stream in one call, inside its own figure;      */
/* the margin is extra room beyond it.  A stream that still outgrows the      */
/* buffer is refused, never cut short.                                        */
/*----------------------------------------------------------------------------*/
#define ZLIB_BOUND_MARGIN 64 // bytes added to the bound

/* Private functions -- documentation table. */
static int Zlib_TryStoreBlocksInto(const uint8_t arrData[], int iOffset, int iLength, uint8_t arrOut[], int iOutOffset, int iOutCapacity, int *piWritten, char sReason[]); // level 0's RFC 1951 stored blocks, straight into an already checked window
static int Zlib_TryValidateHeader(const uint8_t arrData[], int iOffset,
                                  char sReason[]);      // check CM, CINFO, FCHECK and unsupported dictionary flag
static int Zlib_ComputeFcheck(int iCmf, int iFlgBase);  // find the low bits satisfying the header divisibility rule
static int Zlib_MapLevel(int iLevel);                   // zlib's level for a requested effort: the fast band or the default
static int Zlib_MapFlevel(int iLevel);                  // preserve the independent informational header hint
static int Zlib_TryValidateRange(IMG_strctBytes mbufData,
                                 int iOffset, int iLength, char sReason[]); // checked source window including valid empty input
static void Zlib_InitStream(z_stream *stream, const uint8_t arrData[],
                             int iOffset, int iLength); // initialize all public stream fields without discarding const input
static int Zlib_TryDeflateOn(ZLIB_strctStream *strmIo, IMG_strctBytes mbufData, int iOffset, int iLength, int iLevel,
                             IMG_strctBytes mbufOut, int iOutOffset, int iOutCapacity, int *piWritten, char sReason[]); // the deflate body, on its own stream (null) or the caller's open one
static int Zlib_TryInflateOn(ZLIB_strctStream *strmIo, IMG_strctBytes mbufData, int iOffset, int iLength, IMG_strctBytes mbufOut,
                             int iOutOffset, int iOutCapacity, int *piWritten, int *pbOverflow, char sReason[]);  // the inflate body, on its own stream (null) or the caller's open one
static voidpf Zlib_ArenaAlloc(voidpf opaque, uInt uItems, uInt uSize);                                            // zlib's allocator over a stream's arena: the next aligned bytes, or null when full
static void Zlib_ArenaFree(voidpf opaque, voidpf address);                                                        // zlib's free over an arena: nothing, the arena is the caller's
static void Zlib_BackendReason(char sReason[], int iReasonSize,
                                const char *sAction, int iCode,
                                const z_stream *stream); // zlib's error code, and its message when it gave one, into the reason
static void Zlib_SetReason(char sReason[], int iReasonSize,
                            const char *sFormat, ...); // bounded diagnostics without error-path allocation
static void Zlib_PrefixReason(char sReason[], int iReasonSize,
                              const char *sPrefix); // a reason already set, put behind a prefix that names its buffer

/*---------------------------------------------------------------------------------*/
/* ZLIB_DeflateBound:                                                              */
/*                                                                                 */
/* The largest complete zlib stream ZLIB_TryDeflateInto can make from              */
/* an input of the given length, so a caller can size the buffer it                */
/* passes in once and know the stream always fits.  It is the larger               */
/* of two figures -- zlib's own compressBound, which bounds zlib's                 */
/* compressor, and the exact size of level 0's stored blocks, which this           */
/* file writes itself -- plus ZLIB_BOUND_MARGIN.                                   */
/*                                                                                 */
/* Arguments:                                                                      */
/*     iLength : the input's byte count; a negative one is bounded as empty.       */
/*                                                                                 */
/* Returns:                                                                        */
/*     int64_t : the whole stream's bound, which can pass what an int states,      */
/*               so a caller checks it before making a buffer of it.               */
/*---------------------------------------------------------------------------------*/
int64_t ZLIB_DeflateBound(int iLength)
{
    int64_t lLength;
    int64_t lBlocks;
    int64_t lStored;
    int64_t lBound;

    /* The count as int64, since a length near int's limit plus its   */
    /* overhead would wrap; a negative one is read as nothing.        */
    lLength = (int64_t)iLength;

    if (lLength < 0)
    {   /* No such input: bounded as the empty one. */
        lLength = 0;
    }

    /* zlib's compressBound: the input, a fraction of it for the    */
    /* block structure, and 13 bytes covering the framing and the   */
    /* final block -- the most zlib's deflate makes of any input.   */
    lBound = lLength + (lLength >> 12) + (lLength >> 14) + (lLength >> 25) + INT64_C(13);

    /* Level 0's stored blocks: one per ZLIB_STORED_MAX bytes, and   */
    /* one for an empty input, each behind its header, all inside    */
    /* the stream's header and trailer. For a large input this is    */
    /* below compressBound, but it is counted rather than assumed.   */
    lBlocks = (lLength + ZLIB_STORED_MAX - INT64_C(1)) / ZLIB_STORED_MAX;

    if (lBlocks == 0)
    {   /* Empty input: its one empty final block. */
        lBlocks = 1;
    }

    /* The stored form's whole size: the input, one header per block, and   */
    /* the stream's header and trailer.  The input is at most INT_MAX, so   */
    /* this sum and compressBound's both fit an int64.                      */
    lStored = lLength + lBlocks * ZLIB_STORED_HEADER_BYTES + ZLIB_HEADER_BYTES + ZLIB_ADLER_BYTES;

    if (lStored > lBound)
    {   /* The stored form is the larger: it decides the size. */
        lBound = lStored;
    }

    /* The larger figure, plus ZLIB_BOUND_MARGIN. */
    return(lBound + ZLIB_BOUND_MARGIN);
}

/*--------------------------------------------------------------------------------*/
/* ZLIB_TryDeflate:                                                               */
/*                                                                                */
/* Compresses a window of bytes into a complete zlib stream -- header,            */
/* deflate payload, Adler-32 trailer -- handed back as a new allocation of        */
/* the stream's size.  This is the allocating form, kept for every                */
/* existing caller: it makes a buffer of the size ZLIB_DeflateBound says          */
/* always holds the stream, has ZLIB_TryDeflateInto write the stream              */
/* there, and shrinks the buffer to the stream.  A caller that compresses         */
/* again and again should call ZLIB_TryDeflateInto with a buffer of its           */
/* own instead, which allocates no output.  The stream's bytes, its               */
/* checksum and its refusals are ZLIB_TryDeflateInto's.                           */
/*                                                                                */
/* On success the bytes are the caller's, malloc memory freed when done; a        */
/* null ppDataOut or piLengthOut is refused.                                      */
/*                                                                                */
/* Arguments:                                                                     */
/*     mbufData    : Bytes to compress; a null pointer is refused.                */
/*     iOffset     : Index of the first byte.                                     */
/*     iLength     : Count of bytes.  Zero is legal and produces a valid          */
/*                   empty stream.                                                */
/*     iLevel      : Requested effort, 0 to 9.  Nonpositive values store          */
/*                   without compressing; 1 and 2 use Z_BEST_SPEED; 3 and         */
/*                   above use Z_DEFAULT_COMPRESSION (Zlib_MapLevel).  The        */
/*                   header's FLEVEL hint follows the level asked for.            */
/*     ppDataOut   : Receives the complete zlib stream; null on failure.          */
/*     piLengthOut : Receives its length; zero on failure.                        */
/*     sReason     : Receives "" on success, or the cause of failure.             */
/*                                                                                */
/* Returns:                                                                       */
/*     int : TRUE when ppDataOut holds a complete zlib stream.  FALSE when        */
/*           the window is refused, the stream could pass an int's length, no     */
/*           memory is left, or zlib itself fails; sReason says which.            */
/*--------------------------------------------------------------------------------*/
int ZLIB_TryDeflate(IMG_strctBytes mbufData, int iOffset,
                    int iLength, int iLevel, uint8_t **ppDataOut,
                    int *piLengthOut, char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    uint8_t *pBuffer;
    uint8_t *pShrunk;
    int64_t lBound;
    int iWritten;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    /* Keep all failure outputs defined before validating the source. */
    Zlib_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (ppDataOut == 0 || piLengthOut == 0)
    {   /* Ownership and logical length must have destinations together. */
        Zlib_SetReason(sReason, IMG_REASON_BYTES, "%s", "deflate output is null");
        return(FALSE);
    }

    /* Neither a partial payload nor an incomplete frame is handed back. */
    *ppDataOut = 0;
    *piLengthOut = 0;

    if (!Zlib_TryValidateRange(IMG_Bytes(pData, iDataLength), iOffset, iLength,
                                sReason))
    {   /* The window does not lie inside the array; the check names why. */
        return(FALSE);
    }

    /* The largest the stream can be, which must fit one allocation whose   */
    /* length the signed public output count can state.                     */
    lBound = ZLIB_DeflateBound(iLength);

    if (lBound > (int64_t)INT_MAX)
    {   /* No buffer of an int's length is sure to hold the stream: refused   */
        /* before anything is allocated.                                      */
        Zlib_SetReason(sReason, IMG_REASON_BYTES,
                       "deflate: a stream made from %d bytes could pass the largest array", iLength);
        return(FALSE);
    }

    /* The working buffer, the bound's size.  This cover owns it until it   */
    /* is handed over below, or freed on a refusal.                         */
    pBuffer = malloc((size_t)lBound);

    if (pBuffer == 0)
    {   /* No memory for the buffer: refused, saying how large. */
        Zlib_SetReason(sReason, IMG_REASON_BYTES,
                       "deflate: no memory for a %" PRId64 "-byte buffer", lBound);
        return(FALSE);
    }

    /* The one implementation, writing the stream into that buffer.  A        */
    /* buffer of the bound's size always holds the stream, so a refusal       */
    /* here is bad input or the backend's own failure, its reason as it is.   */
    if (!ZLIB_TryDeflateInto(IMG_Bytes(pData, iDataLength), iOffset, iLength, iLevel,
                             IMG_Bytes(pBuffer, (int)lBound), 0, (int)lBound, &iWritten,
                             sReason))
    {   /* Nothing escapes: the buffer is released and the reason stands. */
        free(pBuffer);
        return(FALSE);
    }

    /* The buffer shrunk to the stream's length, so the caller is not left   */
    /* holding the bound's slack.  A shrink that fails leaves the original   */
    /* allocation valid and whole, so it is handed over as it is: the        */
    /* reported length is what the caller reads either way.                  */
    pShrunk = realloc(pBuffer, (size_t)iWritten);

    if (pShrunk != 0)
    {   /* The allocator gave back the trimmed block. */
        pBuffer = pShrunk;
    }

    /* Handed over only now that the stream is complete. */
    *ppDataOut = pBuffer;
    *piLengthOut = iWritten;

    /* A complete RFC 1950 stream: header, payload, checksum. */
    return(TRUE);
}

/*-------------------------------------------------------------------------------*/
/* Zlib_TryDeflateOn:                                                            */
/*                                                                               */
/* The body of ZLIB_TryDeflateInto and ZLIB_TryDeflateWith: on a stream of its   */
/* own (strmIo null, opened and ended here on zlib's allocator) or on the        */
/* caller's open deflater (reset first, never ended here) -- the same stream,    */
/* byte for byte, either way.  What follows is the public contract both keep.    */
/*                                                                               */
/* Compresses a window of bytes into a complete zlib stream --                   */
/* header, deflate payload, Adler-32 trailer -- written into a buffer            */
/* the caller passes in.  It allocates no output: a caller that                  */
/* compresses image after image makes its buffer once and passes it              */
/* each time.  A buffer of ZLIB_DeflateBound's size always holds the             */
/* stream; a smaller one may, and when it does not the call is                   */
/* refused, never cut short.  On a stream of its own, zlib still makes           */
/* its working state while it runs; ZLIB_TryDeflateWith's caller supplies        */
/* even that, in its arena.                                                      */
/*                                                                               */
/* The Adler-32 is computed over the INPUT -- after the payload is               */
/* made, but over the original bytes -- which is what RFC 1950                   */
/* specifies: it checksums the data the decoder should end up with,              */
/* not the compressed form.  Computing it over the wrong one produces            */
/* a stream that every decoder checking the sum rejects (stb_image's,            */
/* which reads no trailer, would not notice), and is an easy mistake             */
/* to make because both arrays are in hand here.                                 */
/*                                                                               */
/* Arguments:                                                                    */
/*     strmIo       : the caller's open deflater, or null for a stream of the    */
/*                    call's own.                                                */
/*     mbufData     : the input, borrowed; it must not overlap the output        */
/*                    window.  A null pointer is refused.                        */
/*     iOffset      : the input's first byte.                                    */
/*     iLength      : the input's length, zero allowed.                          */
/*     iLevel       : nonpositive: stored blocks, exactly; positive: compressed  */
/*                    at Zlib_MapLevel's effort.                                 */
/*     mbufOut      : the caller's output buffer, the caller's whatever the      */
/*                    verdict.  A null pointer, or a window outside it, is       */
/*                    refused.                                                   */
/*     iOutOffset   : where in it the stream starts.                             */
/*     iOutCapacity : how many bytes from there the stream may take.             */
/*     piWritten    : receives the stream's length; zero until it is complete.   */
/*                    A null pointer is refused.                                 */
/*     sReason      : optional refusal text.                                     */
/*                                                                               */
/* Returns:                                                                      */
/*     int : TRUE when a complete RFC 1950 stream is in the window; FALSE leaves */
/*           its bytes undefined and *piWritten 0.                               */
/*-------------------------------------------------------------------------------*/
static int Zlib_TryDeflateOn(ZLIB_strctStream *strmIo, IMG_strctBytes mbufData, int iOffset, int iLength, int iLevel, IMG_strctBytes mbufOut, int iOutOffset, int iOutCapacity, int *piWritten, char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    uint8_t *pOut;
    int iOutLength;
    z_stream stream;
    z_stream *pStrm;
    uint32_t uAdler;
    uInt uBeforeIn;
    uInt uBeforeOut;
    int iCode;
    int iPayload;
    int iRoom;
    int iTrailer;
    int iCmf;
    int iFlg;
    int bInitialized;
    int bOk;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;
    pOut = mbufOut.IMGBY_pData;
    iOutLength = mbufOut.IMGBY_iCount;

    /* Fail closed: outputs are defined before any source/output range is used. */
    Zlib_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (piWritten == NULL)
    {   /* No output count exists for a complete caller-buffer result. */
        Zlib_SetReason(sReason, IMG_REASON_BYTES, "%s", "deflate output count is missing");
        return(FALSE);
    }

    /* The caller keeps all output bytes; FALSE hands back only a zero written   */
    /* count.                                                                    */
    *piWritten = 0;

    /* Nothing is owned and nothing is complete yet: the exit below ends a       */
    /* zlib stream only once this call has opened one, and answers FALSE until   */
    /* the whole stream is in place.                                             */
    bInitialized = FALSE;
    bOk = FALSE;
    iPayload = 0;

    if (!Zlib_TryValidateRange(IMG_Bytes(pData, iDataLength), iOffset, iLength, sReason))
    {   /* The input window does not lie inside its supplied readable extent. */
        return(FALSE);
    }

    if (!Zlib_TryValidateRange(IMG_Bytes(pOut, iOutLength), iOutOffset, iOutCapacity, sReason))
    {   /* The output window does not lie wholly inside the caller's   */
        /* buffer; the check names why, behind a prefix that says it   */
        /* is the output.                                              */
        Zlib_PrefixReason(sReason, IMG_REASON_BYTES, "deflate output: ");
        return(FALSE);
    }

    if (iOutCapacity < ZLIB_HEADER_BYTES + ZLIB_ADLER_BYTES)
    {   /* Not even room for the framing, whatever the input. */
        Zlib_SetReason(sReason, IMG_REASON_BYTES,
            "deflate: a %d-byte buffer cannot hold a stream's six bytes of framing", iOutCapacity);
        return(FALSE);
    }

    /* The payload's room: the caller's window, less the header in   */
    /* front of it and the trailer behind it.                        */
    iRoom = iOutCapacity - ZLIB_HEADER_BYTES - ZLIB_ADLER_BYTES;

    if (iLevel <= 0)
    {   /* Level 0: stored blocks, written exactly by this file, whatever   */
        /* zlib's effort bands would make of a level.                       */
        if (!Zlib_TryStoreBlocksInto(pData, iOffset, iLength, pOut,
            iOutOffset + ZLIB_HEADER_BYTES, iRoom, &iPayload, sReason))
        {   /* The stored payload does not fit the room: refused before   */
            /* any framing is written.                                    */
            return(FALSE);
        }
    }
    else
    {   /* Positive levels at Zlib_MapLevel's effort; the requested level's   */
        /* FLEVEL stays the independent informational header hint below.      */
        if (strmIo == NULL)
        {   /* No stream given: one of this call's own, on zlib's allocator,   */
            /* opened here and ended below.                                    */
            pStrm = &stream;
            Zlib_InitStream(pStrm, pData, iOffset, iLength);
            iCode = deflateInit2(pStrm, Zlib_MapLevel(iLevel), Z_DEFLATED,
                -ZLIB_RAW_WINDOW_BITS, ZLIB_MEMORY_LEVEL, Z_DEFAULT_STRATEGY);
        }
        else
        {   /* The caller's open stream, reset, set to this call's level and   */
            /* pointed at this call's input.  It is never ended here.          */

            /* Back to a fresh stream's state, its arena allocations kept. */
            pStrm = (z_stream *)strmIo->ZLIBS_pStream;
            iCode = deflateReset(pStrm);

            if (iCode == Z_OK)
            {   /* Reset: the level is this call's.  After a reset no input   */
                /* is pending, so deflateParams has nothing to flush.         */
                iCode = deflateParams(pStrm, Zlib_MapLevel(iLevel), Z_DEFAULT_STRATEGY);
            }

            /* This call's input, from the window's first byte. */
            pStrm->next_in = pData + iOffset;
            pStrm->avail_in = (uInt)iLength;
        }

        if (iCode != Z_OK)
        {   /* zlib refused the start, the reset or the level.  A failed     */
            /* start frees what it had begun itself (deflateInit2 ends the   */
            /* stream on its way out), and a reset or a level change         */
            /* allocates nothing, so there is nothing here to release.       */
            Zlib_BackendReason(sReason, IMG_REASON_BYTES, "deflate", iCode, pStrm);
            return(FALSE);
        }

        /* Only zlib's working state is owned here, and only on the   */
        /* own-stream path; the output is the caller's buffer.        */
        bInitialized = (strmIo == NULL);

        /* The payload goes straight to its place after the header, the   */
        /* room the hard limit.                                           */
        pStrm->next_out = pOut + iOutOffset + ZLIB_HEADER_BYTES;
        pStrm->avail_out = (uInt)iRoom;

        do
        {   /* One finish step per iteration, within the room the   */
            /* caller's window has left.                            */
            uBeforeIn = pStrm->avail_in;
            uBeforeOut = pStrm->avail_out;
            iCode = deflate(pStrm, Z_FINISH);

            if (iCode != Z_OK && iCode != Z_STREAM_END && iCode != Z_BUF_ERROR)
            {   /* No backend failure becomes a cut-short successful payload. */
                Zlib_BackendReason(sReason, IMG_REASON_BYTES, "deflate", iCode, pStrm);
                goto Zlib_TryDeflateOn_release_failed_stream;
            }

            if (iCode != Z_STREAM_END && pStrm->avail_out == 0)
            {   /* More output is needed than the window has room for: the   */
                /* stream is refused, never cut short.                       */
                Zlib_SetReason(sReason, IMG_REASON_BYTES,
                    "deflate: the compressed stream outgrew the %d-byte buffer", iOutCapacity);
                goto Zlib_TryDeflateOn_release_failed_stream;
            }

            if (iCode != Z_STREAM_END && uBeforeIn == pStrm->avail_in
                && uBeforeOut == pStrm->avail_out)
            {   /* Neither input taken nor output made: another step could   */
                /* only spin, so the compressor is refused as stuck.         */
                Zlib_SetReason(sReason, IMG_REASON_BYTES, "%s", "deflate failed: compressor made no progress");
                goto Zlib_TryDeflateOn_release_failed_stream;
            }
        }
        while (iCode != Z_STREAM_END);

        /* The payload is complete: the loop leaves only on Z_STREAM_END,   */
        /* so its length is the room used.                                  */
        iPayload = iRoom - (int)pStrm->avail_out;

        if (strmIo == NULL)
        {   /* This call's own stream ends here, and is no longer the exit's   */
            /* to end; a caller's stays open.                                  */
            iCode = deflateEnd(pStrm);
            bInitialized = FALSE;

            if (iCode != Z_OK)
            {   /* zlib refused its own end: no framing is written after it. */
                Zlib_BackendReason(sReason, IMG_REASON_BYTES, "deflate", iCode, pStrm);
                goto Zlib_TryDeflateOn_release_failed_stream;
            }
        }
    }

    /* Adler-32 over the UNCOMPRESSED input, per RFC 1950. */
    if (!ADLER_Compute(IMG_Bytes(pData, iDataLength), iOffset, iLength, &uAdler))
    {   /* The checksum refused the input's window: no trailer can be   */
        /* written, so no stream is.                                    */
        Zlib_SetReason(sReason, IMG_REASON_BYTES, "%s", "deflate failed: input checksum window is invalid");
        goto Zlib_TryDeflateOn_release_failed_stream;
    }

    /* Build the two header bytes.  CMF is fixed for our purposes;   */
    /* FLG carries the effort hint and then the check bits.          */
    iCmf = (ZLIB_CINFO_32K << 4) | ZLIB_CM_DEFLATE;
    iFlg = Zlib_MapFlevel(iLevel) << 6;
    iFlg |= Zlib_ComputeFcheck(iCmf, iFlg);

    /* The header in front of the payload already written there. */
    pOut[iOutOffset] = (uint8_t)iCmf;
    pOut[iOutOffset + 1] = (uint8_t)iFlg;

    /* The trailer straight after the payload, most significant byte   */
    /* first (RFC 1950 section 2.1). The room left for it is sure:     */
    /* the payload was held to the window less the framing.            */
    iTrailer = iOutOffset + ZLIB_HEADER_BYTES + iPayload;
    pOut[iTrailer] = (uint8_t)(uAdler >> 24);
    pOut[iTrailer + 1] = (uint8_t)(uAdler >> 16);
    pOut[iTrailer + 2] = (uint8_t)(uAdler >> 8);
    pOut[iTrailer + 3] = (uint8_t)uAdler;

    /* The whole stream's length, reported only now that the    */
    /* payload, the framing and the checksum are all written.   */
    *piWritten = ZLIB_HEADER_BYTES + iPayload + ZLIB_ADLER_BYTES;
    bOk = TRUE;

Zlib_TryDeflateOn_release_failed_stream:
    /* Only errors jump here; a complete stream falls through with its own   */
    /* zlib stream already ended.                                            */
    if (bInitialized)
    {   /* A refusal on the call's own stream: zlib's end frees its working   */
        /* state; the caller's buffer is not touched.                         */
        deflateEnd(&stream);
    }

    /* FALSE leaves the window's bytes undefined and *piWritten 0;   */
    /* nothing was allocated for the output.                         */
    return(bOk);
}

/*------------------------------------------------------------------------------*/
/* ZLIB_TryDeflateInto:                                                         */
/*                                                                              */
/* Compresses a window of the caller's bytes into one complete RFC 1950 stream  */
/* in a window of the caller's output, on a stream of this call's own -- zlib's */
/* allocator, opened and ended within the call.  A caller compressing often     */
/* opens a deflater once and calls ZLIB_TryDeflateWith instead, which makes the */
/* same bytes with no allocation.  Zlib_TryDeflateOn's box is the contract.     */
/*                                                                              */
/* Arguments:                                                                   */
/*     mbufData     : the input, disjoint from the output window.               */
/*     iOffset      : the input's first byte.                                   */
/*     iLength      : the input's length, zero allowed.                         */
/*     iLevel       : nonpositive: stored blocks; positive: compressed.         */
/*     mbufOut      : the output buffer the window lies in.                     */
/*     iOutOffset   : where in it the stream starts.                            */
/*     iOutCapacity : how many bytes from there it may take.                    */
/*     piWritten    : receives the stream's length; zero on failure.            */
/*     sReason      : optional refusal text.                                    */
/*                                                                              */
/* Returns:                                                                     */
/*     int : TRUE when the whole stream is in the window; FALSE otherwise.      */
/*------------------------------------------------------------------------------*/
int ZLIB_TryDeflateInto(IMG_strctBytes mbufData, int iOffset, int iLength, int iLevel, IMG_strctBytes mbufOut, int iOutOffset, int iOutCapacity, int *piWritten, char sReason[])
{
    /* No stream given: the body opens and ends one of its own. */
    return(Zlib_TryDeflateOn(NULL, mbufData, iOffset, iLength, iLevel, mbufOut, iOutOffset, iOutCapacity, piWritten, sReason));
}

/*------------------------------------------------------------------------------*/
/* ZLIB_TryDeflateWith:                                                         */
/*                                                                              */
/* ZLIB_TryDeflateInto on the caller's open deflater: the stream is reset, set  */
/* to this call's level and run, so its working state -- made once, in the      */
/* caller's arena -- is reused and nothing is allocated.  The bytes are         */
/* ZLIB_TryDeflateInto's, byte for byte.  A record that is not an open deflater */
/* is refused before any work.                                                  */
/*                                                                              */
/* Arguments:                                                                   */
/*     strmIo       : the open deflater (ZLIB_TryOpenDeflater).                 */
/*     mbufData     : the input, disjoint from the output window.               */
/*     iOffset      : the input's first byte.                                   */
/*     iLength      : the input's length, zero allowed.                         */
/*     iLevel       : nonpositive: stored blocks; positive: compressed.         */
/*     mbufOut      : the output buffer the window lies in.                     */
/*     iOutOffset   : where in it the stream starts.                            */
/*     iOutCapacity : how many bytes from there it may take.                    */
/*     piWritten    : receives the stream's length; zero on failure.            */
/*     sReason      : optional refusal text.                                    */
/*                                                                              */
/* Returns:                                                                     */
/*     int : TRUE when the whole stream is in the window; FALSE otherwise, the  */
/*           deflater still open and usable.                                    */
/*------------------------------------------------------------------------------*/
int ZLIB_TryDeflateWith(ZLIB_strctStream *strmIo, IMG_strctBytes mbufData, int iOffset, int iLength, int iLevel, IMG_strctBytes mbufOut, int iOutOffset, int iOutCapacity, int *piWritten, char sReason[])
{
    if (strmIo == NULL || strmIo->ZLIBS_iKind != ZLIB_STREAM_DEFLATE || strmIo->ZLIBS_pStream == NULL)
    {   /* Not an open deflater: refused, with nothing written. */
        if (piWritten != NULL)
        {   /* The count says nothing was written. */
            *piWritten = 0;
        }

        /* The reason names the record, not the data. */
        Zlib_SetReason(sReason, IMG_REASON_BYTES, "%s", "deflate: the stream given is not an open deflater");
        return(FALSE);
    }

    /* The body, on the caller's stream. */
    return(Zlib_TryDeflateOn(strmIo, mbufData, iOffset, iLength, iLevel, mbufOut, iOutOffset, iOutCapacity, piWritten, sReason));
}

/*------------------------------------------------------------------------------*/
/* ZLIB_StreamSizes:                                                            */
/*                                                                              */
/* The arena a stream of one kind needs: zlib's documented working memory for   */
/* the window and memory level this wrapper uses -- deflate                     */
/* 2^(windowBits+2) + 2^(memLevel+9) plus its state, inflate 2^windowBits plus  */
/* its state -- with the z_stream, a state allowance and the alignment slack on */
/* top, so an arena of this size always opens.                                  */
/*                                                                              */
/* Arguments:                                                                   */
/*     iKind : ZLIB_STREAM_DEFLATE or ZLIB_STREAM_INFLATE.                      */
/*                                                                              */
/* Returns:                                                                     */
/*     int : the arena's bytes; 0 for any other kind.                           */
/*------------------------------------------------------------------------------*/
int ZLIB_StreamSizes(int iKind)
{
    int iCommon;

    /* What every stream holds besides zlib's buffers: the z_stream itself,   */
    /* zlib's state record and the rounding of each block to the alignment.   */
    iCommon = (int)sizeof(z_stream) + ZLIB_ARENA_STATE_BYTES + ZLIB_ARENA_SLACK;

    if (iKind == ZLIB_STREAM_DEFLATE)
    {   /* The window, the hash chains and the pending buffer. */
        return(iCommon + (1 << (ZLIB_RAW_WINDOW_BITS + 2)) + (1 << (ZLIB_MEMORY_LEVEL + 9)));
    }

    if (iKind == ZLIB_STREAM_INFLATE)
    {   /* The window alone. */
        return(iCommon + (1 << ZLIB_RAW_WINDOW_BITS));
    }

    /* No such kind. */
    return(0);
}

/*------------------------------------------------------------------------------*/
/* ZLIB_TryOpenDeflater:                                                        */
/*                                                                              */
/* Opens a deflate stream over the caller's arena, once: the z_stream is placed */
/* at the arena's first aligned byte and zlib's allocator pointed at the rest,  */
/* so deflateInit2 makes its working state there and nothing on the heap.  The  */
/* record and the arena must not move while the stream is open.                 */
/*                                                                              */
/* Arguments:                                                                   */
/*     strmOut   : the caller's record, filled here.  A null record, or an      */
/*                 arena with a null pointer, is refused.                       */
/*     mbufArena : ZLIB_StreamSizes(ZLIB_STREAM_DEFLATE) bytes or more.         */
/*     sReason   : optional refusal text.                                       */
/*                                                                              */
/* Returns:                                                                     */
/*     int : TRUE when the deflater is open; FALSE leaves the record closed.    */
/*------------------------------------------------------------------------------*/
int ZLIB_TryOpenDeflater(ZLIB_strctStream *strmOut, IMG_strctBytes mbufArena, char sReason[])
{
    uint8_t *pArena;
    int iArenaLength;
    int iSkip;
    int iNeeded;
    z_stream *pStrm;
    int iCode;

    /* The memory buffer unpacked into the pointer and length the body uses. */
    pArena = mbufArena.IMGBY_pData;
    iArenaLength = mbufArena.IMGBY_iCount;

    /* No reason until something is refused. */
    Zlib_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (strmOut == NULL || pArena == NULL)
    {   /* Nothing to open over. */
        Zlib_SetReason(sReason, IMG_REASON_BYTES, "%s", "deflate: a stream record and an arena must be given");
        return(FALSE);
    }

    /* Closed until zlib accepts the stream. */
    strmOut->ZLIBS_pArena = NULL;
    strmOut->ZLIBS_iArenaLength = 0;
    strmOut->ZLIBS_iArenaUsed = 0;
    strmOut->ZLIBS_pStream = NULL;
    strmOut->ZLIBS_iKind = ZLIB_STREAM_NONE;

    /* The size that always opens, which the arena must reach. */
    iNeeded = ZLIB_StreamSizes(ZLIB_STREAM_DEFLATE);

    if (iArenaLength < iNeeded)
    {   /* Too small to be sure every allocation fits. */
        Zlib_SetReason(sReason, IMG_REASON_BYTES, "deflate: the arena needs %d bytes", iNeeded);
        return(FALSE);
    }

    /* The arena from its first aligned byte (the slack in the size pays for   */
    /* the skip), the z_stream at its start, rounded up to the alignment.      */
    iSkip = (int)((ZLIB_ARENA_ALIGN - ((uintptr_t)pArena % ZLIB_ARENA_ALIGN)) % ZLIB_ARENA_ALIGN);
    strmOut->ZLIBS_pArena = pArena + iSkip;
    strmOut->ZLIBS_iArenaLength = iArenaLength - iSkip;
    strmOut->ZLIBS_iArenaUsed = ((int)sizeof(z_stream) + ZLIB_ARENA_ALIGN - 1) & ~(ZLIB_ARENA_ALIGN - 1);
    pStrm = (z_stream *)(void *)strmOut->ZLIBS_pArena;

    /* A fresh stream with no input, its allocator the arena's. */
    Zlib_InitStream(pStrm, strmOut->ZLIBS_pArena, 0, 0);
    pStrm->zalloc = Zlib_ArenaAlloc;
    pStrm->zfree = Zlib_ArenaFree;
    pStrm->opaque = strmOut;

    /* The same parameters ZLIB_TryDeflateInto opens with; each With call   */
    /* sets its own level.                                                  */
    iCode = deflateInit2(pStrm, Z_DEFAULT_COMPRESSION, Z_DEFLATED,
        -ZLIB_RAW_WINDOW_BITS, ZLIB_MEMORY_LEVEL, Z_DEFAULT_STRATEGY);

    if (iCode != Z_OK)
    {   /* zlib refused; nothing of it is kept.  What it took came from the   */
        /* arena, whose frees are no-ops, so the record is only emptied.      */
        Zlib_BackendReason(sReason, IMG_REASON_BYTES, "deflate", iCode, pStrm);
        strmOut->ZLIBS_pArena = NULL;
        strmOut->ZLIBS_iArenaLength = 0;
        strmOut->ZLIBS_iArenaUsed = 0;
        return(FALSE);
    }

    /* Open: the record names the stream and its kind, which every With   */
    /* call and ZLIB_CloseStream check first.                             */
    strmOut->ZLIBS_pStream = pStrm;
    strmOut->ZLIBS_iKind = ZLIB_STREAM_DEFLATE;
    return(TRUE);
}

/*------------------------------------------------------------------------------*/
/* ZLIB_CloseStream:                                                            */
/*                                                                              */
/* Ends an open stream -- zlib's end, whose frees are the arena's no-ops -- and */
/* marks the record closed; the arena stays the caller's.  Safe on a record     */
/* never opened or already closed.                                              */
/*                                                                              */
/* Arguments:                                                                   */
/*     strmIo : the record, or null.                                            */
/*                                                                              */
/* Returns:                                                                     */
/*     void : the record is closed.                                             */
/*------------------------------------------------------------------------------*/
void ZLIB_CloseStream(ZLIB_strctStream *strmIo)
{
    if (strmIo == NULL)
    {   /* Nothing to close. */
        return;
    }

    if (strmIo->ZLIBS_pStream != NULL && strmIo->ZLIBS_iKind == ZLIB_STREAM_DEFLATE)
    {   /* An open deflater: zlib's end. */
        deflateEnd((z_stream *)strmIo->ZLIBS_pStream);
    }
    else if (strmIo->ZLIBS_pStream != NULL && strmIo->ZLIBS_iKind == ZLIB_STREAM_INFLATE)
    {   /* An open inflater: zlib's end. */
        inflateEnd((z_stream *)strmIo->ZLIBS_pStream);
    }

    /* Closed: the record emptied, so a second close does nothing and a   */
    /* With call on it is refused as not open.                            */
    strmIo->ZLIBS_pArena = NULL;
    strmIo->ZLIBS_iArenaLength = 0;
    strmIo->ZLIBS_iArenaUsed = 0;
    strmIo->ZLIBS_pStream = NULL;
    strmIo->ZLIBS_iKind = ZLIB_STREAM_NONE;
}

/*----------------------------------------------------------------------------*/
/* ZLIB_TryInflate:                                                           */
/*                                                                            */
/* Decompresses a complete zlib stream, validating the header, the            */
/* output size and the Adler-32 trailer, and hands the output back as a       */
/* new allocation.  This is the allocating form, kept for every existing      */
/* caller.  It does not know the output's size beforehand, so it gives        */
/* ZLIB_TryInflateInto a buffer and, while the stream overflows it,           */
/* doubles the buffer -- never past the cap -- and inflates again; the        */
/* result is then shrunk to its length in place.  Each buffer is freed        */
/* before the next is made, so at most one, the cap's size at worst, is       */
/* held at a time.  A stream that needs several doublings is                  */
/* inflated that many times, so a caller that knows the output's size, or     */
/* inflates repeatedly, should call ZLIB_TryInflateInto with a buffer of      */
/* its own.  The validations and their refusals are ZLIB_TryInflateInto's.    */
/*                                                                            */
/* All three validations matter and none is redundant.  The header            */
/* catches "this is not a zlib stream"; the cap stops a damaged stream's      */
/* output at a set size; the trailer catches a payload that inflated          */
/* without complaint but produced the wrong bytes.  Skipping any one of       */
/* them leaves a real failure mode undetected.                                */
/*                                                                            */
/* Successful bytes are caller-owned malloc memory; free them when done.  A   */
/* null ppDataOut or piLengthOut is refused; whatever they held is            */
/* overwritten, so a caller frees an earlier result first.                    */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData    : The zlib stream; a null pointer is refused.              */
/*     iOffset     : Index of the first byte of the stream.                   */
/*     iLength     : Byte count of the whole stream, header and trailer       */
/*                   included.                                                */
/*     iMaxOutput  : Largest acceptable decompressed size.  Zero or           */
/*                   negative uses ZLIB_DEFAULT_MAX_OUTPUT.  A caller that    */
/*                   knows the exact expected size -- as a PNG decoder does,  */
/*                   from IHDR -- should pass it, turning the cap from a      */
/*                   backstop into a real check.                              */
/*     ppDataOut   : Receives the decompressed bytes; null on failure.        */
/*     piLengthOut : Receives their length; zero on failure.                  */
/*     sReason     : Receives "" on success, or the cause.                    */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the stream inflated and its checksum matched; FALSE    */
/*           leaves no result.                                                */
/*----------------------------------------------------------------------------*/
int ZLIB_TryInflate(IMG_strctBytes mbufData, int iOffset,
                    int iLength, int iMaxOutput, uint8_t **ppDataOut,
                    int *piLengthOut, char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    uint8_t *pBuffer;
    uint8_t *pShrunk;
    int64_t lSize;
    int iCap;
    int iWritten;
    int bOverflow;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    /* Fail closed before the range check or any allocation. */
    Zlib_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (ppDataOut == 0 || piLengthOut == 0)
    {   /* Neither owned bytes nor their extent can be reported alone. */
        Zlib_SetReason(sReason, IMG_REASON_BYTES, "%s", "inflate output is null");
        return(FALSE);
    }

    /* No partially inflated data is returned on any later refusal. */
    *ppDataOut = 0;
    *piLengthOut = 0;

    if (!Zlib_TryValidateRange(IMG_Bytes(pData, iDataLength), iOffset, iLength,
                                sReason))
    {   /* The window does not lie inside the array. */
        return(FALSE);
    }

    if (iMaxOutput > 0)
    {   /* Caller supplied a real expectation; use it as the ceiling. */
        iCap = iMaxOutput;
    }
    else
    {   /* No expectation given; fall back to the generous default. */
        iCap = ZLIB_DEFAULT_MAX_OUTPUT;
    }

    /* The first buffer: four times the compressed input, at least         */
    /* ZLIB_INFLATE_START_BYTES, never more than the cap.  Counted in an   */
    /* int64_t, since four times a large input would pass an int.          */
    lSize = 4 * (int64_t)iLength;

    if (lSize < (int64_t)ZLIB_INFLATE_START_BYTES)
    {   /* A small stream: the floor, so most inflate on the first try. */
        lSize = (int64_t)ZLIB_INFLATE_START_BYTES;
    }

    if (lSize > (int64_t)iCap)
    {   /* Never a buffer larger than the output may be. */
        lSize = (int64_t)iCap;
    }

    for (;;)
    {   /* One inflate per iteration, into a fresh buffer of lSize bytes,   */
        /* which this cover owns until it is handed over or freed.          */
        pBuffer = malloc((size_t)lSize);

        if (pBuffer == 0)
        {   /* No memory for the buffer: refused, saying how large. */
            Zlib_SetReason(sReason, IMG_REASON_BYTES,
                           "inflate: no memory for a %" PRId64 "-byte buffer", lSize);
            return(FALSE);
        }

        if (ZLIB_TryInflateInto(IMG_Bytes(pData, iDataLength), iOffset, iLength,
                                IMG_Bytes(pBuffer, (int)lSize), 0, (int)lSize, &iWritten,
                                &bOverflow, sReason))
        {   /* Inflated and checked.  The buffer is shrunk to the output's   */
            /* length where the allocator allows it; a failed shrink         */
            /* leaves the original block valid and whole, and an empty       */
            /* output keeps it, so the caller always frees one allocation.   */
            if (iWritten > 0 && (int64_t)iWritten < lSize)
            {   /* Shorter than the buffer: the slack given back. */
                pShrunk = realloc(pBuffer, (size_t)iWritten);

                if (pShrunk != 0)
                {   /* The allocator gave back the trimmed block. */
                    pBuffer = pShrunk;
                }
            }

            /* Handed over only now that every check has passed. */
            *ppDataOut = pBuffer;
            *piLengthOut = iWritten;

            /* Header valid, size within the cap, checksum matched. */
            return(TRUE);
        }

        /* This buffer's attempt is over either way. */
        free(pBuffer);

        if (!bOverflow)
        {   /* A real failure -- not zlib, bad data, a wrong sum: its   */
            /* reason stands, and a larger buffer would not help.       */
            return(FALSE);
        }

        if (lSize >= (int64_t)iCap)
        {   /* The output overflowed a buffer the size of the cap: it       */
            /* expands past the limit, the damaged stream the cap is here   */
            /* to stop.  Its words are the ones existing callers match.     */
            Zlib_SetReason(sReason, IMG_REASON_BYTES,
                           "zlib stream expands to more than the %d byte limit, refusing as a decompression bomb",
                           iCap);
            return(FALSE);
        }

        /* Overflowed a buffer below the cap: twice as large, never past   */
        /* the cap, and the stream inflated again from the start.          */
        lSize = lSize * 2;

        if (lSize > (int64_t)iCap)
        {   /* The last doubling stops at the cap itself. */
            lSize = (int64_t)iCap;
        }
    }
}

/*------------------------------------------------------------------------------*/
/* ZLIB_TryInflateInto:                                                         */
/*                                                                              */
/* Decodes one complete RFC 1950 stream into a window of the caller's output on */
/* a stream of this call's own -- zlib's allocator, opened and ended within the */
/* call.  A caller decoding often opens an inflater once and calls              */
/* ZLIB_TryInflateWith instead.  Zlib_TryInflateOn's box is the contract.       */
/*                                                                              */
/* Arguments:                                                                   */
/*     mbufData     : the stream's buffer.                                      */
/*     iOffset      : the stream's first byte.                                  */
/*     iLength      : the stream's length.                                      */
/*     mbufOut      : the output buffer the window lies in.                     */
/*     iOutOffset   : where in it the data starts.                              */
/*     iOutCapacity : how many bytes from there it may take.                    */
/*     piWritten    : receives the data's length; zero on failure.              */
/*     pbOverflow   : receives TRUE when the window was too small.              */
/*     sReason      : optional refusal text.                                    */
/*                                                                              */
/* Returns:                                                                     */
/*     int : TRUE when the whole stream decoded and checked; FALSE otherwise.   */
/*------------------------------------------------------------------------------*/
int ZLIB_TryInflateInto(IMG_strctBytes mbufData, int iOffset, int iLength, IMG_strctBytes mbufOut, int iOutOffset, int iOutCapacity, int *piWritten, int *pbOverflow, char sReason[])
{
    /* No stream given: the body opens and ends one of its own. */
    return(Zlib_TryInflateOn(NULL, mbufData, iOffset, iLength, mbufOut, iOutOffset, iOutCapacity, piWritten, pbOverflow, sReason));
}

/*-----------------------------------------------------------------------------*/
/* ZLIB_TryInflateWith:                                                        */
/*                                                                             */
/* ZLIB_TryInflateInto on the caller's open inflater: the stream is reset and  */
/* run, so its working state and window -- made once, in the caller's arena -- */
/* are reused and nothing is allocated.  The answer is ZLIB_TryInflateInto's.  */
/* A record that is not an open inflater is refused before any work.           */
/*                                                                             */
/* Arguments:                                                                  */
/*     strmIo       : the open inflater (ZLIB_TryOpenInflater).                */
/*     mbufData     : the stream's buffer.                                     */
/*     iOffset      : the stream's first byte.                                 */
/*     iLength      : the stream's length.                                     */
/*     mbufOut      : the output buffer the window lies in.                    */
/*     iOutOffset   : where in it the data starts.                             */
/*     iOutCapacity : how many bytes from there it may take.                   */
/*     piWritten    : receives the data's length; zero on failure.             */
/*     pbOverflow   : receives TRUE when the window was too small.             */
/*     sReason      : optional refusal text.                                   */
/*                                                                             */
/* Returns:                                                                    */
/*     int : TRUE when the whole stream decoded and checked; FALSE otherwise,  */
/*           the inflater still open and usable.                               */
/*-----------------------------------------------------------------------------*/
int ZLIB_TryInflateWith(ZLIB_strctStream *strmIo, IMG_strctBytes mbufData, int iOffset, int iLength, IMG_strctBytes mbufOut, int iOutOffset, int iOutCapacity, int *piWritten, int *pbOverflow, char sReason[])
{
    if (strmIo == NULL || strmIo->ZLIBS_iKind != ZLIB_STREAM_INFLATE || strmIo->ZLIBS_pStream == NULL)
    {   /* Not an open inflater: refused, with nothing written. */
        if (piWritten != NULL)
        {   /* The count says nothing was written. */
            *piWritten = 0;
        }

        if (pbOverflow != NULL)
        {   /* Not an overflow: a larger window would not help. */
            *pbOverflow = FALSE;
        }

        /* The reason names the record, not the data. */
        Zlib_SetReason(sReason, IMG_REASON_BYTES, "%s", "inflate: the stream given is not an open inflater");
        return(FALSE);
    }

    /* The body, on the caller's stream. */
    return(Zlib_TryInflateOn(strmIo, mbufData, iOffset, iLength, mbufOut, iOutOffset, iOutCapacity, piWritten, pbOverflow, sReason));
}

/*----------------------------------------------------------------------------*/
/* ZLIB_TryOpenInflater:                                                      */
/*                                                                            */
/* Opens an inflate stream over the caller's arena, once, as                  */
/* ZLIB_TryOpenDeflater opens a deflater: the z_stream at the arena's first   */
/* aligned byte, zlib's allocator the arena's.  zlib makes its window at the  */
/* first decode, from the same arena.  The record and the arena must not move */
/* while the stream is open.                                                  */
/*                                                                            */
/* Arguments:                                                                 */
/*     strmOut   : the caller's record, filled here.  A null record, or an    */
/*                 arena with a null pointer, is refused.                     */
/*     mbufArena : ZLIB_StreamSizes(ZLIB_STREAM_INFLATE) bytes or more.       */
/*     sReason   : optional refusal text.                                     */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the inflater is open; FALSE leaves the record closed.  */
/*----------------------------------------------------------------------------*/
int ZLIB_TryOpenInflater(ZLIB_strctStream *strmOut, IMG_strctBytes mbufArena, char sReason[])
{
    uint8_t *pArena;
    int iArenaLength;
    int iSkip;
    int iNeeded;
    z_stream *pStrm;
    int iCode;

    /* The memory buffer unpacked into the pointer and length the body uses. */
    pArena = mbufArena.IMGBY_pData;
    iArenaLength = mbufArena.IMGBY_iCount;

    /* No reason until something is refused. */
    Zlib_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (strmOut == NULL || pArena == NULL)
    {   /* Nothing to open over. */
        Zlib_SetReason(sReason, IMG_REASON_BYTES, "%s", "inflate: a stream record and an arena must be given");
        return(FALSE);
    }

    /* Closed until zlib accepts the stream. */
    strmOut->ZLIBS_pArena = NULL;
    strmOut->ZLIBS_iArenaLength = 0;
    strmOut->ZLIBS_iArenaUsed = 0;
    strmOut->ZLIBS_pStream = NULL;
    strmOut->ZLIBS_iKind = ZLIB_STREAM_NONE;

    /* The size that always opens, which the arena must reach. */
    iNeeded = ZLIB_StreamSizes(ZLIB_STREAM_INFLATE);

    if (iArenaLength < iNeeded)
    {   /* Too small to be sure every allocation fits. */
        Zlib_SetReason(sReason, IMG_REASON_BYTES, "inflate: the arena needs %d bytes", iNeeded);
        return(FALSE);
    }

    /* The arena from its first aligned byte (the slack in the size pays for   */
    /* the skip), the z_stream at its start, rounded up to the alignment.      */
    iSkip = (int)((ZLIB_ARENA_ALIGN - ((uintptr_t)pArena % ZLIB_ARENA_ALIGN)) % ZLIB_ARENA_ALIGN);
    strmOut->ZLIBS_pArena = pArena + iSkip;
    strmOut->ZLIBS_iArenaLength = iArenaLength - iSkip;
    strmOut->ZLIBS_iArenaUsed = ((int)sizeof(z_stream) + ZLIB_ARENA_ALIGN - 1) & ~(ZLIB_ARENA_ALIGN - 1);
    pStrm = (z_stream *)(void *)strmOut->ZLIBS_pArena;

    /* A fresh stream with no input, its allocator the arena's. */
    Zlib_InitStream(pStrm, strmOut->ZLIBS_pArena, 0, 0);
    pStrm->zalloc = Zlib_ArenaAlloc;
    pStrm->zfree = Zlib_ArenaFree;
    pStrm->opaque = strmOut;

    /* The raw window ZLIB_TryInflateInto opens with. */
    iCode = inflateInit2(pStrm, -ZLIB_RAW_WINDOW_BITS);

    if (iCode != Z_OK)
    {   /* zlib refused; nothing of it is kept.  What it took came from the   */
        /* arena, whose frees are no-ops, so the record is only emptied.      */
        Zlib_BackendReason(sReason, IMG_REASON_BYTES, "inflate", iCode, pStrm);
        strmOut->ZLIBS_pArena = NULL;
        strmOut->ZLIBS_iArenaLength = 0;
        strmOut->ZLIBS_iArenaUsed = 0;
        return(FALSE);
    }

    /* Open: the record names the stream and its kind, which every With   */
    /* call and ZLIB_CloseStream check first.                             */
    strmOut->ZLIBS_pStream = pStrm;
    strmOut->ZLIBS_iKind = ZLIB_STREAM_INFLATE;
    return(TRUE);
}

/*------------------------------------------------------------------------------*/
/* Zlib_ArenaAlloc:                                                             */
/*                                                                              */
/* zlib's allocator for a stream opened over an arena: the next block of the    */
/* arena, rounded up to the alignment, or Z_NULL when it is full -- which zlib  */
/* reports as Z_MEM_ERROR.  ZLIB_StreamSizes sizes the arena so a stream of its */
/* kind never fills it.                                                         */
/*                                                                              */
/* Arguments:                                                                   */
/*     opaque : the stream's record.                                            */
/*     uItems : how many items zlib asks for.                                   */
/*     uSize  : each one's size.                                                */
/*                                                                              */
/* Returns:                                                                     */
/*     voidpf : the block, or Z_NULL.                                           */
/*------------------------------------------------------------------------------*/
static voidpf Zlib_ArenaAlloc(voidpf opaque, uInt uItems, uInt uSize)
{
    ZLIB_strctStream *strm;
    size_t uBytes;
    voidpf pBlock;

    /* The record zlib was handed as opaque, and the block's rounded size. */
    strm = (ZLIB_strctStream *)opaque;
    uBytes = (size_t)uItems * (size_t)uSize;
    uBytes = (uBytes + (size_t)(ZLIB_ARENA_ALIGN - 1)) & ~(size_t)(ZLIB_ARENA_ALIGN - 1);

    if (uBytes > (size_t)(strm->ZLIBS_iArenaLength - strm->ZLIBS_iArenaUsed))
    {   /* The arena is full: zlib turns this into its out-of-memory answer. */
        return(Z_NULL);
    }

    /* The next block, zlib's until the stream closes; the arena's used   */
    /* count moves past it, so blocks are never handed out twice.         */
    pBlock = strm->ZLIBS_pArena + strm->ZLIBS_iArenaUsed;
    strm->ZLIBS_iArenaUsed = strm->ZLIBS_iArenaUsed + (int)uBytes;

    /* The block's start, inside the arena. */
    return(pBlock);
}

/*-----------------------------------------------------------------------------*/
/* Zlib_ArenaFree:                                                             */
/*                                                                             */
/* zlib's free for a stream over an arena: nothing is released -- the arena is */
/* the caller's, and its blocks are given back all at once when the stream is  */
/* closed and the caller reuses or drops the arena.                            */
/*                                                                             */
/* Arguments:                                                                  */
/*     opaque  : the stream's record.                                          */
/*     address : the block zlib is done with.                                  */
/*                                                                             */
/* Returns:                                                                    */
/*     void : nothing changes.                                                 */
/*-----------------------------------------------------------------------------*/
static void Zlib_ArenaFree(voidpf opaque, voidpf address)
{
    if (opaque == Z_NULL || address == Z_NULL)
    {   /* The test reads both parameters, which zlib's free signature    */
        /* requires and this free has no use for; either way nothing is   */
        /* released.                                                      */
        return;
    }

    /* A block of the arena: it stays where it is until the arena is reused. */
}

/*-------------------------------------------------------------------------------*/
/* Zlib_TryInflateOn:                                                            */
/*                                                                               */
/* The body of ZLIB_TryInflateInto and ZLIB_TryInflateWith: on a stream of its   */
/* own (strmIo null, opened and ended here on zlib's allocator) or on the        */
/* caller's open inflater (reset first, never ended here) -- the same answer     */
/* either way.  strmIo, the first argument, is that choice; the rest of this     */
/* box is the public contract both keep.                                         */
/*                                                                               */
/* Decompresses a complete zlib stream into a buffer the caller                  */
/* passes in, validating the header, the output size and the Adler-32            */
/* trailer.  It allocates no output: a caller that knows how large               */
/* the output is -- a PNG decoder does, from IHDR -- or inflates                 */
/* again and again, makes its buffer once.  The buffer is also the               */
/* cap: a stream that would write past it is refused, so a damaged stream        */
/* claiming far more output stops at the buffer's end.  On a stream of its       */
/* own, zlib still makes its working state while it runs; the caller of          */
/* ZLIB_TryInflateWith supplies even that, in its arena.                         */
/*                                                                               */
/* A payload that ends early is not refused for that alone: when the input runs  */
/* out with no further progress possible, the output so far is taken as the      */
/* whole -- Mono 6.8's input-exhaustion end rule (the file header names it) --   */
/* and the Adler-32 sum, over every byte that                                    */
/* came out, then decides.  zlib's own message is the reason for data that is    */
/* not valid deflate.                                                            */
/*                                                                               */
/* Arguments:                                                                    */
/*     strmIo       : the caller's open inflater, or null for a stream of the    */
/*                    call's own.                                                */
/*     mbufData     : the whole stream, borrowed; it must not overlap the        */
/*                    output window.  A null pointer is refused.                 */
/*     iOffset      : the stream's first byte.                                   */
/*     iLength      : the stream's length, header and trailer included.          */
/*     mbufOut      : the caller's output buffer, never allocated or released    */
/*                    here.  A null pointer, or a window outside it, is refused. */
/*     iOutOffset   : where in it the data starts.                               */
/*     iOutCapacity : how many bytes from there the data may take, zero allowed. */
/*     piWritten    : receives the data's length; zero until every check         */
/*                    passes.  A null pointer is refused, as for pbOverflow.     */
/*     pbOverflow   : receives TRUE only when a larger window might succeed.     */
/*     sReason      : optional refusal text.                                     */
/*                                                                               */
/* Returns:                                                                      */
/*     int : TRUE when the whole data is in the window and its checksum          */
/*           matched; FALSE leaves its bytes undefined and *piWritten 0.         */
/*-------------------------------------------------------------------------------*/
static int Zlib_TryInflateOn(ZLIB_strctStream *strmIo, IMG_strctBytes mbufData, int iOffset, int iLength, IMG_strctBytes mbufOut, int iOutOffset, int iOutCapacity, int *piWritten, int *pbOverflow, char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    uint8_t *pOut;
    int iOutLength;
    z_stream stream;
    z_stream *pStrm;
    uint8_t cProbe;
    uint32_t uStoredAdler;
    uint32_t uActualAdler;
    uInt uBeforeIn;
    uInt uBeforeOut;
    int iCode;
    int iPayloadStart;
    int iPayloadLength;
    int iCount;
    int bInitialized;
    int bProbing;
    int bOk;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;
    pOut = mbufOut.IMGBY_pData;
    iOutLength = mbufOut.IMGBY_iCount;

    /* Fail closed: every output is defined before any source window is inspected. */
    Zlib_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (piWritten == NULL || pbOverflow == NULL)
    {   /* Source validity and capacity overflow require distinct output slots. */
        Zlib_SetReason(sReason, IMG_REASON_BYTES, "%s", "inflate result outputs are missing");
        return(FALSE);
    }

    /* No failed operation reports an output length, or an overflow guessed   */
    /* from corruption.                                                       */
    *piWritten = 0;
    *pbOverflow = FALSE;

    /* Nothing is owned, inflated or probed yet: the exit below ends a zlib   */
    /* stream only once this call has opened one, and answers FALSE until     */
    /* every check has passed.                                                */
    bInitialized = FALSE;
    bOk = FALSE;
    bProbing = FALSE;
    iCount = 0;

    if (!Zlib_TryValidateRange(IMG_Bytes(pData, iDataLength), iOffset, iLength, sReason))
    {   /* The complete stream window must lie inside its readable source extent. */
        return(FALSE);
    }

    if (!Zlib_TryValidateRange(IMG_Bytes(pOut, iOutLength), iOutOffset, iOutCapacity, sReason))
    {   /* The output window does not lie wholly inside the caller's   */
        /* buffer; the check names why, behind a prefix that says it   */
        /* is the output.                                              */
        Zlib_PrefixReason(sReason, IMG_REASON_BYTES, "inflate output: ");
        return(FALSE);
    }

    if (iLength < ZLIB_HEADER_BYTES + ZLIB_ADLER_BYTES)
    {   /* Too short to hold even an empty payload's framing. */
        Zlib_SetReason(sReason, IMG_REASON_BYTES,
            "zlib stream is %d bytes, too short for a 2-byte header and 4-byte trailer", iLength);
        return(FALSE);
    }

    if (!Zlib_TryValidateHeader(pData, iOffset, sReason))
    {   /* Not a usable zlib header; the field that failed names the   */
        /* refusal.                                                    */
        return(FALSE);
    }

    /* The deflate payload sits between the header and the trailer. */
    iPayloadStart = iOffset + ZLIB_HEADER_BYTES;
    iPayloadLength = iLength - ZLIB_HEADER_BYTES - ZLIB_ADLER_BYTES;

    if (strmIo == NULL)
    {   /* No stream given: one of this call's own, on zlib's allocator,   */
        /* opened here and ended below.                                    */
        pStrm = &stream;
        Zlib_InitStream(pStrm, pData, iPayloadStart, iPayloadLength);
        iCode = inflateInit2(pStrm, -ZLIB_RAW_WINDOW_BITS);
    }
    else
    {   /* The caller's open inflater, reset and pointed at this call's   */
        /* payload.  It is never ended here.                              */

        /* Back to a fresh stream's state, its arena allocations (the    */
        /* window included) kept; the code is tested after the branch.   */
        pStrm = (z_stream *)strmIo->ZLIBS_pStream;
        iCode = inflateReset(pStrm);

        /* This call's payload, from just after the header. */
        pStrm->next_in = pData + iPayloadStart;
        pStrm->avail_in = (uInt)iPayloadLength;
    }

    if (iCode != Z_OK)
    {   /* zlib refused the start or the reset; a failed start frees what   */
        /* it had begun itself, so there is nothing here to release.        */
        Zlib_BackendReason(sReason, IMG_REASON_BYTES, "inflate", iCode, pStrm);
        return(FALSE);
    }

    /* The output is borrowed throughout; only zlib's working state is   */
    /* owned here, and only on the own-stream path.                      */
    bInitialized = (strmIo == NULL);

    /* Inflate in steps, the caller's window the cap DURING the decode:   */
    /* every step writes only into the room left, so a damaged stream     */
    /* stops at the window's end instead of expanding first and being     */
    /* measured.                                                          */
    pStrm->next_out = pOut + iOutOffset;
    pStrm->avail_out = (uInt)iOutCapacity;

    for (;;)
    {   /* One bounded inflate step per iteration, or its   */
        /* single-byte overflow probe.                      */
        if (!bProbing && pStrm->avail_out == 0)
        {   /* The window is full: one more output byte would mean the       */
            /* stream expands past it, so the next step writes into a        */
            /* one-byte probe -- never past the caller's window -- and the   */
            /* output so far is all of it.                                   */
            pStrm->next_out = &cProbe;
            pStrm->avail_out = 1;
            bProbing = TRUE;
            iCount = iOutCapacity;
        }

        /* Preserve both progress counters so truncated input cannot cause an   */
        /* endless retry.                                                       */
        uBeforeIn = pStrm->avail_in;
        uBeforeOut = pStrm->avail_out;
        iCode = inflate(pStrm, Z_NO_FLUSH);

        if (iCode != Z_OK && iCode != Z_STREAM_END && iCode != Z_BUF_ERROR)
        {   /* Malformed deflate data: ordinary bad input, refused, and   */
            /* not an overflow a larger buffer would cure.                */
            Zlib_BackendReason(sReason, IMG_REASON_BYTES, "inflate", iCode, pStrm);
            goto Zlib_TryInflateOn_release_failed_stream;
        }

        if (bProbing && pStrm->avail_out == 0)
        {   /* More output than room: the overflow the caller may retry. */
            *pbOverflow = TRUE;
            Zlib_SetReason(sReason, IMG_REASON_BYTES,
                "zlib stream expands to more than the %d-byte buffer", iOutCapacity);
            goto Zlib_TryInflateOn_release_failed_stream;
        }

        if (iCode == Z_STREAM_END)
        {   /* The final raw block completed; a full buffer   */
            /* needs no further probe after end.              */
            if (!bProbing)
            {   /* Counted from the caller's window: the room it left untaken. */
                iCount = iOutCapacity - (int)pStrm->avail_out;
            }

            /* The deflate data ended properly: out of the decode loop. */
            break;
        }

        if (uBeforeIn == pStrm->avail_in && uBeforeOut == pStrm->avail_out)
        {   /* No progress.  Mono 6.8's raw reader ends its read when input   */
            /* runs out, and that rule is kept here.                          */
            if (pStrm->avail_in == 0)
            {   /* Input used up: an end by that rule, the trailer below   */
                /* still to match every byte that came out.                */
                if (!bProbing)
                {   /* The data's length is what the window took so far. */
                    iCount = iOutCapacity - (int)pStrm->avail_out;
                }

                /* Exhausted input is only provisional completion until Adler   */
                /* validation below.                                            */
                break;
            }

            /* Input remains but no step can progress: this is a decode refusal,   */
            /* not EOF.                                                            */
            Zlib_SetReason(sReason, IMG_REASON_BYTES, "%s", "inflate failed: truncated payload or no progress");
            goto Zlib_TryInflateOn_release_failed_stream;
        }
    }

    /* No backend state is needed for trailer/checksum validation. */
    if (strmIo == NULL)
    {   /* This call's own stream ends here, and is no longer the exit's   */
        /* to end; a caller's stays open.                                  */
        iCode = inflateEnd(pStrm);
        bInitialized = FALSE;

        if (iCode != Z_OK)
        {   /* zlib refused its own end: no data is reported after it. */
            Zlib_BackendReason(sReason, IMG_REASON_BYTES, "inflate", iCode, pStrm);
            goto Zlib_TryInflateOn_release_failed_stream;
        }
    }

    /* The trailer is taken as the last four bytes of the stream, big-   */
    /* endian, not from just after the deflate data ended: a stray       */
    /* byte between the two (RFC 1950 puts the sum straight after) is    */
    /* accepted and not looked at. stb_image's inflate, which PNG's      */
    /* decoder follows, accepts far more -- it stops at the final        */
    /* block and reads no trailer at all -- and the sum below is still   */
    /* tested against every byte that came out, so the output is the     */
    /* one the stream describes.                                         */
    uStoredAdler = ((uint32_t)pData[iOffset + iLength - 4] << 24)
        | ((uint32_t)pData[iOffset + iLength - 3] << 16)
        | ((uint32_t)pData[iOffset + iLength - 2] << 8)
        | (uint32_t)pData[iOffset + iLength - 1];

    /* The same sum over what actually came out. */
    if (!ADLER_Compute(IMG_Bytes(pOut, iOutLength), iOutOffset, iCount, &uActualAdler))
    {   /* The checksum refused the output's window: nothing can be   */
        /* checked, so nothing is reported.                           */
        Zlib_SetReason(sReason, IMG_REASON_BYTES, "%s", "inflate failed: output checksum window is invalid");
        goto Zlib_TryInflateOn_release_failed_stream;
    }

    if (uActualAdler != uStoredAdler)
    {   /* Inflated without error but produced the wrong bytes -- the   */
        /* case this checksum is here for.                              */
        Zlib_SetReason(sReason, IMG_REASON_BYTES,
            "zlib Adler-32 mismatch: stream says %08" PRIX32 ", data gives %08" PRIX32,
            uStoredAdler, uActualAdler);
        goto Zlib_TryInflateOn_release_failed_stream;
    }

    /* The output's length, given only now that every check has passed. */
    *piWritten = iCount;
    bOk = TRUE;

Zlib_TryInflateOn_release_failed_stream:
    /* Only errors jump here; a checked stream falls through with its own   */
    /* zlib stream already ended.                                           */
    if (bInitialized)
    {   /* A refusal on the call's own stream: zlib's end frees its   */
        /* working state; the caller's buffer is not touched.         */
        inflateEnd(&stream);
    }

    /* Header valid, size within the buffer and checksum   */
    /* matched are all required for TRUE.                  */
    return(bOk);
}

/*----------------------------------------------------------------------------*/
/* Zlib_TryValidateHeader:                                                    */
/*                                                                            */
/* Checks the two header bytes: the compression method, the window            */
/* size (CINFO, which RFC 1950 section 2.2 caps at 7, a 32K window,           */
/* and section 2.3 has a decompressor check), the multiple-of-31              */
/* check, and the preset-dictionary flag.                                     */
/*                                                                            */
/* FDICT is REFUSED rather than handled.  A preset dictionary means           */
/* the stream can only be decoded by someone holding the same                 */
/* dictionary, which is not something PNG ever uses and not something         */
/* this library can supply.  Refusing with a clear reason beats               */
/* attempting it and producing wrong pixels.                                  */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrData  : Buffer holding the stream.                                  */
/*     iOffset  : Index of the CMF byte.                                      */
/*     sReason  : Receives "" when the header is valid, or which              */
/*                field failed.                                               */
/*                                                                            */
/* Returns:                                                                   */
/*     int     : TRUE when the header is a usable zlib header.                */
/*----------------------------------------------------------------------------*/
static int Zlib_TryValidateHeader(const uint8_t arrData[], int iOffset,
                                  char sReason[])
{
    int iCmf;
    int iFlg;

    /* Clear until a test below names the field that failed. */
    Zlib_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    /* The two bytes; the caller has tested the stream is long enough. */
    iCmf = (int)arrData[iOffset];
    iFlg = (int)arrData[iOffset + 1];

    if ((iCmf & 0x0F) != ZLIB_CM_DEFLATE)
    {   /* CM is not 8, so this is not deflate and RFC 1950 defines nothing else. */
        Zlib_SetReason(sReason, IMG_REASON_BYTES, "zlib compression method %d is not deflate", iCmf & 0x0F);
        return(FALSE);
    }

    if ((iCmf >> 4) > ZLIB_CINFO_32K)
    {   /* CINFO above 7 declares a window past 32K, which RFC 1950     */
        /* section 2.2 does not allow; refused, as section 2.3 has a    */
        /* decompressor do, rather than inflated as if it were legal.   */
        Zlib_SetReason(sReason, IMG_REASON_BYTES,
                         "zlib window size field %d is above %d (a 32K window), which RFC 1950 does not allow",
                         iCmf >> 4, ZLIB_CINFO_32K);
        return(FALSE);
    }

    if (((iCmf * 256) + iFlg) % ZLIB_CHECK_MODULUS != 0)
    {   /* The header's own consistency check failed -- usually means this is not a zlib stream at all. */
        Zlib_SetReason(sReason, IMG_REASON_BYTES,
                         "zlib header check failed: %02X%02X is not a multiple of 31",
                         (unsigned int)iCmf, (unsigned int)iFlg);
        return(FALSE);
    }

    if ((iFlg & ZLIB_FDICT_BIT) != 0)
    {   /* A preset dictionary we do not have and PNG never uses. */
        Zlib_SetReason(sReason, IMG_REASON_BYTES, "%s",
                         "zlib stream requires a preset dictionary, which is not supported");
        return(FALSE);
    }

    /* Method, check bits and flags are all acceptable. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Zlib_ComputeFcheck:                                                        */
/*                                                                            */
/* Finds the five-bit FCHECK value that makes the two header bytes a          */
/* multiple of 31.                                                            */
/*                                                                            */
/* Computed by search rather than by arithmetic.  A closed form               */
/* exists -- (31 - (CMF * 256 + FLG) % 31) % 31, FLG's low five bits          */
/* being clear -- but the search runs at most 31 iterations once per          */
/* compressed stream, and being able to see that it tests the actual          */
/* condition is worth more here than the microseconds.                        */
/*                                                                            */
/* Arguments:                                                                 */
/*     iCmf      : The finished CMF byte.                                     */
/*     iFlgBase  : FLG with its FLEVEL and FDICT fields in place and FCHECK   */
/*                 zero.                                                      */
/*                                                                            */
/* Returns:                                                                   */
/*     int       : The FCHECK bits, 0 to 30, to OR into FLG.                  */
/*----------------------------------------------------------------------------*/
static int Zlib_ComputeFcheck(int iCmf, int iFlgBase)
{
    int i;

    /* There is exactly one matching residue among these candidates. */
    for (i = 0; i < ZLIB_CHECK_MODULUS; i++)
    {   /* Try each candidate against the real condition. */
        if ((((iCmf * 256) + (iFlgBase | i)) % ZLIB_CHECK_MODULUS) == 0)
        {   /* This value makes the header pass its own check. */
            return(i);
        }
    }

    /* Unreachable: i takes all 31 values in the low five bits, which   */
    /* iFlgBase leaves clear, so the sum meets every residue once.      */
    /* Returning 0 rather than aborting keeps the encoder alive if      */
    /* that reasoning is ever wrong, and the resulting stream would     */
    /* fail its own header check at the first decoder that reads it.    */
    return(0);
}

/*-----------------------------------------------------------------------------*/
/* Zlib_TryStoreBlocksInto:                                                    */
/*                                                                             */
/* A raw deflate payload of STORED blocks (RFC 1951 section 3.2.4):            */
/* the input copied as it is, in blocks of at most ZLIB_STORED_MAX             */
/* bytes, each behind its five-byte header, written into the room              */
/* ZLIB_TryDeflateInto leaves for the payload in the caller's buffer.          */
/* This is level 0's whole payload, written here so that a stored              */
/* stream does not depend on what zlib does with a requested stored mode.      */
/*                                                                             */
/* An empty input still makes one block, a final one of length 0,              */
/* since a deflate stream must end with a block whose BFINAL is set.           */
/*                                                                             */
/* Arguments:                                                                  */
/*     arrData      : the input, borrowed, its window checked by the caller.   */
/*     iOffset      : the input's first byte.                                  */
/*     iLength      : the input's length, zero allowed.                        */
/*     arrOut       : the caller's output, its window checked by the caller.   */
/*     iOutOffset   : where in it the payload starts.                          */
/*     iOutCapacity : how many bytes from there the payload may take.          */
/*     piWritten    : receives the payload's length; zero on failure.          */
/*     sReason      : optional refusal text.                                   */
/*                                                                             */
/* Returns:                                                                    */
/*     int : TRUE when the whole stored payload is written; FALSE when it does */
/*           not fit the room, nothing allocated either way.                   */
/*-----------------------------------------------------------------------------*/
static int Zlib_TryStoreBlocksInto(const uint8_t arrData[], int iOffset, int iLength, uint8_t arrOut[], int iOutOffset, int iOutCapacity, int *piWritten, char sReason[])
{
    int64_t lBlocks;
    int64_t lTotal;
    uint32_t uNlen;
    int iPos;
    int iDone;
    int iChunk;

    /* Fail closed: no incomplete stored payload is advertised as complete. */
    *piWritten = 0;
    Zlib_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    /* How many blocks: one per ZLIB_STORED_MAX bytes, rounded up,   */
    /* and one for an empty input. Worked in int64, since an input   */
    /* near int's limit plus five bytes a block would wrap.          */
    lBlocks = ((int64_t)iLength + ZLIB_STORED_MAX - 1) / ZLIB_STORED_MAX;

    if (lBlocks == 0)
    {   /* Nothing to store: the one empty final block. */
        lBlocks = 1;
    }

    /* The payload's size: every byte of the input plus each block's   */
    /* header, which must fit the room the caller's buffer leaves.     */
    lTotal = (int64_t)iLength + lBlocks * ZLIB_STORED_HEADER_BYTES;

    if (lTotal > iOutCapacity)
    {   /* Too large for the room: refused with the size it would need. */
        Zlib_SetReason(sReason, IMG_REASON_BYTES,
            "a stored stream of %" PRId64 " bytes does not fit the %d bytes of room for it",
            lTotal, iOutCapacity);
        return(FALSE);
    }

    /* Writing starts at the room's first byte, nothing stored yet. */
    iPos = iOutOffset;
    iDone = 0;

    /* The blocks in order; a do loop, so an empty input still gets   */
    /* its one block.                                                 */
    do
    {   /* One stored block per iteration: its header, then its bytes. */

        /* This block's share: what is left, at most ZLIB_STORED_MAX. */
        iChunk = iLength - iDone;

        if (iChunk > ZLIB_STORED_MAX)
        {   /* More than one block's worth left: this one takes the most it can. */
            iChunk = ZLIB_STORED_MAX;
        }

        /* The header byte: BFINAL in bit 0 and BTYPE 00 (stored) in   */
        /* bits 1 and 2. Every block here starts on a byte boundary,   */
        /* and a stored block's LEN must, so the five bits above       */
        /* BTYPE are the padding RFC 1951 section 3.2.4 has the        */
        /* reader skip, written 0.                                     */
        if (iDone + iChunk == iLength)
        {   /* This block takes the last byte, or is the empty one: BFINAL set. */
            arrOut[iPos] = ZLIB_STORED_FINAL;
        }
        else
        {   /* More blocks follow: BFINAL clear. */
            arrOut[iPos] = ZLIB_STORED_MORE;
        }

        /* LEN and its one's complement NLEN, each least-significant          */
        /* byte first, as RFC 1951 section 3.1 stores every                   */
        /* multi-byte number, then the bytes themselves, and both             */
        /* counts on past them. The complement is taken unsigned, which       */
        /* gives the same low bytes without shifting a negative signed int.   */
        uNlen = ~(uint32_t)iChunk;
        arrOut[iPos + 1] = (uint8_t)(iChunk & 0xFF);
        arrOut[iPos + 2] = (uint8_t)((iChunk >> 8) & 0xFF);
        arrOut[iPos + 3] = (uint8_t)(uNlen & UINT32_C(0xFF));
        arrOut[iPos + 4] = (uint8_t)((uNlen >> 8) & UINT32_C(0xFF));
        memmove(arrOut + iPos + ZLIB_STORED_HEADER_BYTES,
            arrData + iOffset + iDone, (size_t)iChunk);
        iPos += ZLIB_STORED_HEADER_BYTES + iChunk;
        iDone += iChunk;
    }
    while (iDone < iLength);

    /* The payload's length: from the room's start to the last block's end. */
    *piWritten = iPos - iOutOffset;

    /* The stored payload, ready for ZLIB_TryDeflateInto's header and trailer. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Zlib_MapLevel:                                                             */
/*                                                                            */
/* Maps a conventional zlib effort level, 1 to 9, onto the two                */
/* zlib effort bands used here.  Level 0 never reaches it:                    */
/* its stored blocks are written by Zlib_TryStoreBlocksInto.                  */
/*                                                                            */
/* The lossy mapping preserves decoded bytes on success. Effort can affect    */
/* compressed size, processing cost and allocation success.                   */
/* Accepting 1 to 9 anyway                                                    */
/* keeps the public option field familiar to anyone who has used              */
/* zlib, rather than exposing a backend detail through the API.               */
/*                                                                            */
/* The zlib settings are Z_BEST_SPEED for 1 and 2, and                        */
/* Z_DEFAULT_COMPRESSION above.                                               */
/*                                                                            */
/* Arguments:                                                                 */
/*     iLevel  : 1 to 9; values above are taken as 9.                         */
/*                                                                            */
/* Returns:                                                                   */
/*     int : Z_BEST_SPEED for 1 and 2, Z_DEFAULT_COMPRESSION above.           */
/*----------------------------------------------------------------------------*/
static int Zlib_MapLevel(int iLevel)
{
    if (iLevel <= 2)
    {   /* The fast end of the scale. */
        return(Z_BEST_SPEED);
    }

    /* Everything from 3 upward, including zlib's default 6 and its   */
    /* maximum 9, at zlib's default effort.                           */
    return(Z_DEFAULT_COMPRESSION);
}

/*----------------------------------------------------------------------------*/
/* Zlib_MapFlevel:                                                            */
/*                                                                            */
/* Maps the same 0-to-9 level onto the two-bit FLEVEL hint in the             */
/* header, which says what was asked for.  Level 0's is true on               */
/* every target, its blocks being stored by this file; for 1 to 9,            */
/* Zlib_MapLevel uses only two zlib effort bands, so the hint can name        */
/* an effort that was not spent.  RFC 1950 section 2.2 makes FLEVEL           */
/* informational, never needed to                                             */
/* decompress.                                                                */
/*                                                                            */
/* Arguments:                                                                 */
/*     iLevel  : 0 to 9.                                                      */
/*                                                                            */
/* Returns:                                                                   */
/*     int     : One of the ZLIB_FLEVEL_* values.                             */
/*----------------------------------------------------------------------------*/
static int Zlib_MapFlevel(int iLevel)
{
    if (iLevel <= 0)
    {   /* Stored blocks spend no compression effort. */
        return(ZLIB_FLEVEL_FASTEST);
    }

    if (iLevel <= 2)
    {   /* Fast. */
        return(ZLIB_FLEVEL_FAST);
    }

    if (iLevel <= 6)
    {   /* zlib's own default sits at 6, so this is the default band. */
        return(ZLIB_FLEVEL_DEFAULT);
    }

    /* 7 and above: maximum compression. */
    return(ZLIB_FLEVEL_MAXIMUM);
}

/*-----------------------------------------------------------------------------*/
/* Zlib_TryValidateRange:                                                      */
/*                                                                             */
/* Checks an (array, offset, length) window, with the same int64_t             */
/* arithmetic used everywhere else a caller-supplied offset and                */
/* length are added -- a signed int sum could overflow and invalidate a bounds */
/* test that should have failed.                                               */
/*                                                                             */
/* Local rather than calling IMGDEC_TryValidateWindow, because that            */
/* one requires at least one byte and a zero-length deflate input is           */
/* legitimate: compressing nothing produces a valid empty stream.              */
/*                                                                             */
/* Arguments:                                                                  */
/*     mbufData : Buffer the window refers into; a null pointer is refused.    */
/*     iOffset  : Index of the first byte.                                     */
/*     iLength  : Byte count; zero is accepted here.                           */
/*     sReason  : Receives "" when sound, or what is wrong.                    */
/*                                                                             */
/* Returns:                                                                    */
/*     int     : TRUE when the window lies inside the array.                   */
/*-----------------------------------------------------------------------------*/
static int Zlib_TryValidateRange(IMG_strctBytes mbufData,
                                 int iOffset, int iLength, char sReason[])
{
    uint8_t *pData;
    int iDataLength;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    /* Clear until a test below finds the window wrong. */
    Zlib_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (pData == 0 || iDataLength < 0)
    {   /* No buffer, or a negative length for it: a missing or wrong        */
        /* argument, not bad data.  C has no array length to read, so        */
        /* the pointer and the stated length are all there is to test.       */
        /* The words name no buffer, as this check serves both: the output   */
        /* check's caller puts its "output" prefix in front.                 */
        Zlib_SetReason(sReason, IMG_REASON_BYTES, "%s", "zlib buffer or extent is invalid");
        return(FALSE);
    }

    if (iOffset < 0)
    {   /* A negative start cannot refer into any array. */
        Zlib_SetReason(sReason, IMG_REASON_BYTES, "offset %d is negative", iOffset);
        return(FALSE);
    }

    if (iLength < 0)
    {   /* Negative length is meaningless; zero is fine. */
        Zlib_SetReason(sReason, IMG_REASON_BYTES, "length %d is negative", iLength);
        return(FALSE);
    }

    if ((int64_t)iOffset + (int64_t)iLength > (int64_t)iDataLength)
    {   /* The window runs past the end of the array. */
        Zlib_SetReason(sReason, IMG_REASON_BYTES,
                         "offset %d plus length %d runs past the end of a %d byte buffer",
                         iOffset, iLength, iDataLength);
        return(FALSE);
    }

    /* The window lies wholly inside the array. */
    return(TRUE);
}

/*-----------------------------------------------------------------------------*/
/* Zlib_InitStream:                                                            */
/*                                                                             */
/* Sets every public field of a z_stream before zlib's init sees it: the       */
/* input window, the counters, no message or state yet, and null allocator     */
/* callbacks, which make zlib use its own malloc and free (a stream over an    */
/* arena sets its own after this).                                             */
/*                                                                             */
/* Arguments:                                                                  */
/*     stream  : the caller's z_stream; nothing in it need be set first.       */
/*     arrData : borrowed non-null source bytes.                               */
/*     iOffset : first byte of a previously validated window.                  */
/*     iLength : nonnegative window count fitting the library input counter.   */
/*                                                                             */
/* Returns:                                                                    */
/*     void : every public stream field is initialized; no allocation exists.  */
/*-----------------------------------------------------------------------------*/
static void Zlib_InitStream(z_stream *stream, const uint8_t arrData[],
                             int iOffset, int iLength)
{
    /* Explicit typed pointer assignments avoid casting const input away or      */
    /* assuming that memset creates every pointer/function-pointer null value.   */
    stream->next_in = arrData + iOffset;
    stream->avail_in = (uInt)iLength;
    stream->total_in = 0;
    stream->next_out = 0;
    stream->avail_out = 0;
    stream->total_out = 0;
    stream->msg = 0;
    stream->state = 0;
    stream->zalloc = 0;
    stream->zfree = 0;
    stream->opaque = 0;
    stream->data_type = Z_UNKNOWN;
    stream->adler = 0;
    stream->reserved = 0;
}

/*-----------------------------------------------------------------------------*/
/* Zlib_BackendReason:                                                         */
/*                                                                             */
/* Writes zlib's refusal into the reason in zlib's own words: its result       */
/* code, and its message when it gave one.                                     */
/*                                                                             */
/* Arguments:                                                                  */
/*     sReason     : the caller's text buffer, or null.                        */
/*     iReasonSize : its capacity, the terminator included.                    */
/*     sAction     : "deflate" or "inflate", for the text only.                */
/*     iCode       : zlib's result code.                                       */
/*     stream      : the stream zlib refused, its msg possibly null.           */
/*                                                                             */
/* Returns:                                                                    */
/*     void : the text, cut short if it must, when there is a buffer.          */
/*-----------------------------------------------------------------------------*/
static void Zlib_BackendReason(char sReason[], int iReasonSize,
                                const char *sAction, int iCode,
                                const z_stream *stream)
{
    if (stream->msg != 0)
    {   /* zlib gave a message: its words go into the reason. */
        Zlib_SetReason(sReason, iReasonSize, "%s failed: zlib %d: %s",
                         sAction, iCode, stream->msg);
    }
    else
    {   /* Some failures return only a code, not a message pointer. */
        Zlib_SetReason(sReason, iReasonSize, "%s failed: zlib %d", sAction, iCode);
    }
}

/*----------------------------------------------------------------------------*/
/* Zlib_SetReason:                                                            */
/*                                                                            */
/* Format optional bounded diagnostics without allocating on failure paths.   */
/*                                                                            */
/* Arguments:                                                                 */
/*     sReason     : writable caller buffer, or null to suppress text.        */
/*     iReasonSize : byte capacity including the terminator; nonpositive      */
/*                   suppresses text.                                         */
/*     sFormat     : a printf format, always one of this file's own.          */
/*     ...         : values matching that format.                             */
/*                                                                            */
/* Returns:                                                                   */
/*     void : supplied nonempty storage is terminated, possibly truncated.    */
/*----------------------------------------------------------------------------*/
static void Zlib_SetReason(char sReason[], int iReasonSize,
                            const char *sFormat, ...)
{
    va_list args;

    if (sReason == 0 || iReasonSize < 1)
    {   /* Status remains available without a diagnostic allocation. */
        return;
    }

    /* Keep both truncated and encoding-error results safely terminated. */
    sReason[0] = '\0';
    va_start(args, sFormat);
    vsnprintf(sReason, (size_t)iReasonSize, sFormat, args);
    va_end(args);
    sReason[iReasonSize - 1] = '\0';
}

/*----------------------------------------------------------------------------*/
/* Zlib_PrefixReason:                                                         */
/*                                                                            */
/* Puts a prefix in front of a reason a check has already written, so the     */
/* caller learns which buffer the check was about -- "deflate output: " on    */
/* the range check's text.                                                    */
/*                                                                            */
/* Arguments:                                                                 */
/*     sReason     : the reason buffer, holding the check's text; or null,    */
/*                   when nothing is done.                                    */
/*     iReasonSize : its capacity; below one, nothing is done.                */
/*     sPrefix     : the prefix, one of this file's own.                      */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the reason is the prefix then the old text, cut to the buffer.  */
/*----------------------------------------------------------------------------*/
static void Zlib_PrefixReason(char sReason[], int iReasonSize,
                              const char *sPrefix)
{
    char sOld[IMG_REASON_BYTES];

    if (sReason == 0 || iReasonSize < 1)
    {   /* No reason to prefix. */
        return;
    }

    /* The old text copied aside first: one buffer cannot be both a   */
    /* source and the destination of one formatted write.             */
    snprintf(sOld, sizeof(sOld), "%s", sReason);
    Zlib_SetReason(sReason, iReasonSize, "%s%s", sPrefix, sOld);
}
