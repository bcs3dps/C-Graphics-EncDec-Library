/*-------------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                              */
/* Copyright (c) 2026 B. C. Services                                             */
/*                                                                               */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for     */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.           */
/*-------------------------------------------------------------------------------*/
/* ImageDecoderDispatch.c -- format sniffing and dispatch         (IMGDEC_)      */
/*-------------------------------------------------------------------------------*/
/* The format-agnostic front door.  A consumer that holds "some thumbnail"       */
/* and does not know or care what it is calls IMGDEC_TryDecodeAny and gets an    */
/* IMG_strctBuffer back; a caller that needs only the format -- a thumbnail      */
/* extractor choosing a file name, say -- asks IMGDEC_TrySniffFormat.  The       */
/* window validator here also serves every codec; IMGDEC_FormatName is public    */
/* surface for callers outside the library, none inside it.                      */
/*                                                                               */
/* SNIFFING IS BY MAGIC BYTES ONLY, NEVER BY FILE EXTENSION.  Extensions do      */
/* not exist inside a base64 blob, and where they do exist they are a claim      */
/* by whoever named the file rather than a fact about its contents.  The leading */
/* signatures for these five formats are distinct from one another; a            */
/* matching prefix identifies a candidate, not a valid image body.               */
/*                                                                               */
/* SIGNATURES ARE TESTED LONGEST FIRST.  BMP's is only the two ASCII bytes       */
/* "BM", which is weak enough that some other format's payload could begin       */
/* with it by chance; PNG's is eight bytes chosen by its designers to survive    */
/* exactly this kind of confusion.  Testing the strong signatures first means    */
/* a weak one can only match when nothing better did.                            */
/*                                                                               */
/* EVERY RECOGNISED-FORMAT BRANCH OF IMGDEC_TryDecodeAny CALLS A REAL            */
/* CODEC.  After the output and window checks, a recognised-format decode        */
/* refusal comes from that codec.                                                */
/* THE BUFFER FORM, IMGDEC_TryMeasureDecodeAny and IMGDEC_TryDecodeAnyInto,      */
/* routes the same way to each codec's own buffer form, into the caller's        */
/* picture, every piece of working storage carved from four scratch buffers      */
/* the caller made by element type, so nothing the picture sizes is              */
/* allocated; the only allocations left are a PNG's palette table and            */
/* zlib's inflater, both fixed in size.                                          */
/*                                                                               */
/* THIS FILE ALSO OWNS INPUT-WINDOW VALIDATION.  Every public decode entry       */
/* point takes an (array, offset, length) window rather than a whole array,      */
/* so a caller with a thumbnail embedded in a larger gcode buffer need not       */
/* copy it out first.  The bounds checking for that window is identical for      */
/* every codec, so it lives here once, at the format-agnostic layer where        */
/* input-shape concerns belong, rather than five times over.                     */
/*                                                                               */
/* PORTABILITY: nothing here is Windows-specific, and nothing in this library    */
/* is -- that constraint is the reason it exists.                                */
/*-------------------------------------------------------------------------------*/

/* ImageDecoderDispatch.h: the format constants and the image record;   */
/* ImagingDefs.h: TRUE / FALSE and IMG_REASON_BYTES; the five codec     */
/* headers: each codec's decode, measure and Into; limits.h: INT_MAX;   */
/* stdarg.h and stdio.h: the bounded reason text; string.h: memset.     */
#include "ImageDecoderDispatch.h"
#include "../ImagingDefs.h"
#include "../Codecs/PngCodec.h"
#include "../Codecs/QoiCodec.h"
#include "../Codecs/BmpCodec.h"
#include "../Codecs/JpegCodec.h"
#include "../Codecs/GifCodec.h"
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/*----------------------------------------------------------------------------*/
/* IMGDEC_ dispatch:                                                          */
/* Identifies an image format from its leading bytes and                      */
/* routes a decode to the codec that owns it.  Holds no state, so it is       */
/* safe to call from several threads at once.                                 */
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* The signatures themselves.                                                 */
/*                                                                            */
/* PNG's eight bytes are the most carefully designed of the set (RFC          */
/* 2083 section 12.11): the high bit in 0x89 detects a transport that         */
/* cleared it, the next three name the format, the CR-LF pair catches         */
/* a transfer that altered newlines, the 0x1A stops file display              */
/* under MS-DOS, and the trailing LF catches the inverse conversion.          */
/* It is worth knowing that this is deliberate rather than arbitrary,         */
/* because it is why PNG is tested first and trusted most.                    */
/*----------------------------------------------------------------------------*/

static uint8_t IMGDEC_arrMagicPng[] =
{ 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A };   // \x89 P N G CR LF SUB LF

static uint8_t IMGDEC_arrMagicGif87[] =
{ 0x47, 0x49, 0x46, 0x38, 0x37, 0x61 };               // "GIF87a", the 1987 revision

static uint8_t IMGDEC_arrMagicGif89[] =
{ 0x47, 0x49, 0x46, 0x38, 0x39, 0x61 };               // "GIF89a", adds transparency and animation control

static uint8_t IMGDEC_arrMagicQoi[] =
{ 0x71, 0x6F, 0x69, 0x66 };                           // "qoif"

static uint8_t IMGDEC_arrMagicJpeg[] =
{ 0xFF, 0xD8, 0xFF };                                 // SOI marker, then the first segment's marker prefix

static uint8_t IMGDEC_arrMagicBmp[] =
{ 0x42, 0x4D };                                       // "BM" -- only two bytes, so tested last

/*----------------------------------------------------------------------------*/
/* Imgdec_strctPlan:                                                          */
/* What a buffered decode of one file needs, worked out once from its format  */
/* and its codec's own measure: the picture's shape, each piece of the        */
/* codec's working storage whose size the file decides, and the totals the    */
/* four scratch buffers must hold, by element type.  The measure hands back   */
/* the totals; the Into checks them and carves each piece from its scratch    */
/* buffer.  A piece fixed by a codec constant (a palette, a table) is not     */
/* kept here: the carving names the constant.                                 */
/*----------------------------------------------------------------------------*/

typedef struct Imgdec_strctPlan
{
    int Imgdecp_iFormat;              // the IMGDEC_FORMAT_* value the sniff found
    int Imgdecp_iWidth;               // the picture's width
    int Imgdecp_iHeight;              // its height
    int Imgdecp_iChannels;            // its channels, the codec's own answer (GIF: 4, RGBA)
    int Imgdecp_iBitsPerSample;       // IMG_BITS_8, or IMG_BITS_16 for a 16-bit PNG
    int Imgdecp_iPngIdat;             // PNG: the joined compressed stream's bytes
    int Imgdecp_iPngRaw;              // PNG: the inflated scanlines' bytes
    int Imgdecp_iPngStage;            // PNG: staging samples in the picture's width (bytes at 8 bits, ushorts at 16), or 0
    int Imgdecp_iPngWork;             // PNG: the unfilter's two-row workspace bytes
    int Imgdecp_iPngPass;             // PNG: an interlaced file's pass-buffer samples (bytes at 8 bits, ushorts at 16), or 0
    int Imgdecp_iJpegCoefficients;    // JPEG: the stores' coefficient samples (int16_t)
    int Imgdecp_iJpegDecoded;         // JPEG: the stores' decoded bytes
    int Imgdecp_iJpegPlanes;          // JPEG: the component planes' bytes
    int Imgdecp_iJpegLines;           // JPEG: the expanded rows' bytes
    int64_t Imgdecp_lBytes;           // bytes the byte scratch must hold
    int64_t Imgdecp_lShorts;          // int16_t the short scratch must hold
    int64_t Imgdecp_lUShorts;         // uint16_t the unsigned short scratch must hold
    int64_t Imgdecp_lInts;            // ints the int scratch must hold
} Imgdec_strctPlan;

/* File-private support; sniffing owns the preceding window validation. */
static int Imgdec_MatchesMagic(const uint8_t arrData[], int iOffset, int iLength, IMG_strctBytes mbufMagic);  // Compare one bounded signature.
static void Imgdec_SetReason(char sReason[], int iReasonSize, const char *sFormat, ...);                      // Bounded optional diagnostic.
static int Imgdec_TryPlan(IMG_strctBytes mbufData, int iOffset, int iLength,
    Imgdec_strctPlan *plnOut, char sReason[]);                                                                                  // Sniffs the file and works out its buffered decode's needs from its codec's measure.

/*----------------------------------------------------------------------------*/
/* IMGDEC_TryValidateWindow:                                                  */
/*                                                                            */
/* Checks that an (array, offset, length) triple describes a range            */
/* that actually lies inside the array, before any codec indexes into         */
/* it.  Shared by every decode entry point in the library.                    */
/*                                                                            */
/* The addition offset + length is done in int64_t arithmetic on purpose.     */
/* Written in int, a large offset plus a large length can overflow to         */
/* a small or negative number, and the obvious bounds test then               */
/* PASSES on a window that runs far off the end of the array.  That           */
/* is a classic and entirely silent way to turn a bounds check into a         */
/* buffer overrun, and a decoder meets malformed input as a matter of course. */
/*                                                                            */
/* A NULL array is a caller error reported as FALSE with a diagnostic: an     */
/* argument failure uses the same status channel as malformed data.           */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData : Buffer the window refers into; a null pointer is refused.   */
/*     iOffset  : Index of the first byte of the window.                      */
/*     iLength  : Number of bytes in the window.                              */
/*     sReason  : A buffer of IMG_REASON_BYTES, or null for no text:          */
/*                receives "" for a sound window, otherwise a description,    */
/*                cut to fit.                                                 */
/*                                                                            */
/* Returns:                                                                   */
/*     int      : TRUE when the window lies wholly inside mbufData and        */
/*                holds at least one byte; FALSE otherwise.                   */
/*----------------------------------------------------------------------------*/

int IMGDEC_TryValidateWindow(IMG_strctBytes mbufData, int iOffset, int iLength,
    char sReason[])
{
    uint8_t *pData;
    int iDataLength;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    /* Clear until a test below finds the window wrong. */
    Imgdec_SetReason(sReason, IMG_REASON_BYTES, "");

    if (pData == NULL)
    {   /* Missing argument, not malformed data -- reported as FALSE all   */
        /* the same.                                                       */
        Imgdec_SetReason(sReason, IMG_REASON_BYTES, "window buffer is NULL");
        return(FALSE);
    }

    if (iOffset < 0)
    {   /* A negative start index cannot refer into any array. */
        Imgdec_SetReason(sReason, IMG_REASON_BYTES, "window offset %d is negative", iOffset);
        return(FALSE);
    }

    if (iLength < 1)
    {   /* An empty window holds no image, so there is nothing any codec could   */
        /* do with it.                                                           */
        Imgdec_SetReason(sReason, IMG_REASON_BYTES, "window length %d is not at least 1", iLength);
        return(FALSE);
    }

    /* int64_t arithmetic deliberately: see the overflow note above. */
    if (((int64_t)iOffset + (int64_t)iLength) > (int64_t)iDataLength)
    {   /* The window runs past the end of the array it claims to sit inside. */
        Imgdec_SetReason(sReason, IMG_REASON_BYTES, "window offset %d plus length %d runs past the end of a %d byte buffer", iOffset, iLength, iDataLength);
        return(FALSE);
    }

    /* The window starts inside the array, holds at least one byte,   */
    /* and ends at or before the final byte: safe for a codec to      */
    /* index across.                                                  */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* IMGDEC_TrySniffFormat:                                                     */
/*                                                                            */
/* Identifies which of the library's five formats a window of bytes           */
/* holds, by matching the leading bytes against each format's                 */
/* signature.  Does not decode anything and does not validate the             */
/* body -- a file can sniff as PNG and still be corrupt two bytes             */
/* later, and reporting that is the decoder's job, not this one's.            */
/*                                                                            */
/* Signatures are tested longest and strongest first, so BMP's                */
/* two-byte "BM" can only win when no better-evidenced format did.            */
/*                                                                            */
/* Returning false with IMGDEC_FORMAT_UNKNOWN is a NORMAL outcome,            */
/* not an error: it means "this is not one of the five", which is a           */
/* perfectly ordinary thing for a caller to be told about arbitrary           */
/* input.                                                                     */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData    : Buffer holding the image; a null pointer is refused.     */
/*     iOffset     : Index of the image's first byte.                         */
/*     iLength     : Number of bytes available from iOffset.                  */
/*     piFormatOut : Receives an IMGDEC_FORMAT_* value, IMGDEC_FORMAT_UNKNOWN */
/*                   on every failure path, so a caller that ignores the      */
/*                   result still reads something meaningful.  A null         */
/*                   pointer is refused.                                      */
/*     sReason     : A buffer of IMG_REASON_BYTES, or null for no text:       */
/*                   receives "" on a match, otherwise why none was found,    */
/*                   cut to fit.                                              */
/*                                                                            */
/* Returns:                                                                   */
/*     int         : TRUE when a signature matched; FALSE when the            */
/*                   window is unusable or matches nothing known.             */
/*----------------------------------------------------------------------------*/

int IMGDEC_TrySniffFormat(IMG_strctBytes mbufData, int iOffset, int iLength,
    int *piFormatOut, char sReason[])
{
    uint8_t *pData;
    int iDataLength;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    if (piFormatOut == NULL)
    {   /* No slot to report the format in: refused first. */
        Imgdec_SetReason(sReason, IMG_REASON_BYTES, "dispatch output slot is NULL");
        return(FALSE);
    }

    /* Fail closed: both out parameters carry a defined value before   */
    /* any test runs.                                                  */
    (*piFormatOut) = IMGDEC_FORMAT_UNKNOWN;
    Imgdec_SetReason(sReason, IMG_REASON_BYTES, "");

    if (!IMGDEC_TryValidateWindow(IMG_Bytes(pData, iDataLength), iOffset, iLength, sReason))
    {   /* The window itself is unusable; pass the window's own reason straight   */
        /* up.                                                                    */
        return(FALSE);
    }

    if (Imgdec_MatchesMagic(pData, iOffset, iLength, IMG_Bytes(IMGDEC_arrMagicPng, (int)sizeof(IMGDEC_arrMagicPng))))
    {   /* Eight-byte PNG signature: the strongest evidence any of these formats   */
        /* offers.                                                                 */
        (*piFormatOut) = IMGDEC_FORMAT_PNG;
        return(TRUE);
    }

    if (Imgdec_MatchesMagic(pData, iOffset, iLength, IMG_Bytes(IMGDEC_arrMagicGif87, (int)sizeof(IMGDEC_arrMagicGif87))) ||
        Imgdec_MatchesMagic(pData, iOffset, iLength, IMG_Bytes(IMGDEC_arrMagicGif89, (int)sizeof(IMGDEC_arrMagicGif89))))
    {   /* Either GIF revision: both go to one codec, so the sniffer need not   */
        /* say which.                                                           */
        (*piFormatOut) = IMGDEC_FORMAT_GIF;
        return(TRUE);
    }

    if (Imgdec_MatchesMagic(pData, iOffset, iLength, IMG_Bytes(IMGDEC_arrMagicQoi, (int)sizeof(IMGDEC_arrMagicQoi))))
    {   /* Four-byte "qoif" header tag. */
        (*piFormatOut) = IMGDEC_FORMAT_QOI;
        return(TRUE);
    }

    if (Imgdec_MatchesMagic(pData, iOffset, iLength, IMG_Bytes(IMGDEC_arrMagicJpeg, (int)sizeof(IMGDEC_arrMagicJpeg))))
    {   /* SOI followed by the next marker's 0xFF prefix -- three bytes, and   */
        /* reliable in practice.                                               */
        (*piFormatOut) = IMGDEC_FORMAT_JPEG;
        return(TRUE);
    }

    if (Imgdec_MatchesMagic(pData, iOffset, iLength, IMG_Bytes(IMGDEC_arrMagicBmp, (int)sizeof(IMGDEC_arrMagicBmp))))
    {   /* Weakest signature in the set, so it is only reached once every other   */
        /* test failed.                                                           */
        (*piFormatOut) = IMGDEC_FORMAT_BMP;
        return(TRUE);
    }

    /* Nothing matched.  This is an ordinary answer about arbitrary   */
    /* input, not a malfunction, and the caller is told so plainly.   */
    Imgdec_SetReason(sReason, IMG_REASON_BYTES, "no known image signature at the start of the window");
    return(FALSE);
}

/*-------------------------------------------------------------------------------*/
/* IMGDEC_TryDecodeAny:                                                          */
/*                                                                               */
/* Sniffs the format and hands the window to whichever codec owns it,            */
/* so a consumer holding an unidentified image never has to switch on            */
/* the format itself.                                                            */
/*                                                                               */
/* Arguments:                                                                    */
/*     mbufData : Buffer holding the image; a null pointer is refused.           */
/*     iOffset  : Index of the image's first byte.                               */
/*     iLength  : Number of bytes available from iOffset.                        */
/*     ppImgOut : An empty slot that receives the decoded image on success,      */
/*                null on any failure; a null pointer is refused.                */
/*     sReason  : A buffer of IMG_REASON_BYTES, or null for no text: receives    */
/*                "" on success, otherwise the sniffer's or the codec's          */
/*                reason, cut to fit.                                            */
/*                                                                               */
/* Returns:                                                                      */
/*     int     : TRUE when *ppImgOut holds a decoded image.                      */
/*-------------------------------------------------------------------------------*/

int IMGDEC_TryDecodeAny(IMG_strctBytes mbufData, int iOffset, int iLength,
    IMG_strctBuffer **ppImgOut, char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    int iFormat;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    if (ppImgOut == NULL)
    {   /* No slot to hand the image back in: refused first. */
        Imgdec_SetReason(sReason, IMG_REASON_BYTES, "dispatch output slot is NULL");
        return(FALSE);
    }

    /* Fail closed: both outputs are defined before any test runs. */
    (*ppImgOut)  = NULL;
    Imgdec_SetReason(sReason, IMG_REASON_BYTES, "");

    if (!IMGDEC_TrySniffFormat(IMG_Bytes(pData, iDataLength), iOffset, iLength, &iFormat, sReason))
    {   /* Unusable window, or nothing we recognise; the sniffer's reason is   */
        /* already the right one.                                              */
        return(FALSE);
    }

    if (iFormat == IMGDEC_FORMAT_PNG)
    {   /* Recognised as PNG: PngCodec.c takes it from here, and any   */
        /* refusal is its own.                                         */
        return(PNG_TryDecode(IMG_Bytes(pData, iDataLength), iOffset, iLength, ppImgOut, sReason));
    }

    if (iFormat == IMGDEC_FORMAT_QOI)
    {   /* Recognised as QOI.  The codec re-checks the magic itself   */
        /* rather than trusting the sniff, so that it can also be     */
        /* called directly without going through here.                */
        return(QOI_TryDecode(IMG_Bytes(pData, iDataLength), iOffset, iLength, ppImgOut, sReason));
    }

    if (iFormat == IMGDEC_FORMAT_BMP)
    {   /* Recognised as BMP: BmpCodec.c takes it from here. */
        return(BMP_TryDecode(IMG_Bytes(pData, iDataLength), iOffset, iLength, ppImgOut, sReason));
    }

    if (iFormat == IMGDEC_FORMAT_JPEG)
    {   /* Recognised as JPEG: JpegCodec.c takes it from here. */
        return(JPEG_TryDecode(IMG_Bytes(pData, iDataLength), iOffset, iLength, ppImgOut, sReason));
    }

    if (iFormat == IMGDEC_FORMAT_GIF)
    {   /* Recognised as GIF.  AN ANIMATED GIF COMES BACK AS ITS FIRST    */
        /* FRAME here, because this call returns one IMG_strctBuffer; a   */
        /* caller wanting the animation calls GIF_TryDecodeFrames.        */
        return(GIF_TryDecode(IMG_Bytes(pData, iDataLength), iOffset, iLength, ppImgOut, sReason));
    }

    /* Unreachable while the sniffer only ever returns true for the     */
    /* five formats above, but written out rather than assumed: if a    */
    /* sixth format is added to the sniffer and its branch is missed    */
    /* here, this says so instead of silently returning a null image.   */
    Imgdec_SetReason(sReason, IMG_REASON_BYTES, "format identifier %d has no decoder branch in IMGDEC_TryDecodeAny", iFormat);
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* IMGDEC_TryMeasureDecodeAny:                                                */
/*                                                                            */
/* The dispatch's buffer form, first half: what a decode of this file needs,  */
/* whatever its format -- the format itself, the picture's shape, and four    */
/* scratch counts, one per element type, that hold every piece of working     */
/* storage the file's codec wants.  A caller decoding many images of mixed    */
/* formats makes the four scratch buffers once at the largest counts it       */
/* meets and reuses them with IMGDEC_TryDecodeAnyInto.                        */
/*                                                                            */
/* WHY FOUR SCRATCH BUFFERS RATHER THAN EACH CODEC's OWN.  The codecs want    */
/* different pieces -- PNG its compressed and inflated streams, workspace and */
/* interlace pass buffer, GIF its history, snapshot, palettes and dictionary, */
/* JPEG its coefficient stores, planes, rows and tables -- so a               */
/* format-agnostic front door can only ask for storage by element type and    */
/* carve the pieces itself.  Every piece the picture sizes is counted, GIF's  */
/* disposal snapshot and PNG's pass buffer included (PNG's Work measure       */
/* gives the last), so the Into allocates nothing the picture sizes; a PNG's  */
/* palette table and zlib's inflater, both fixed in size, are the codec's     */
/* own.                                                                       */
/*                                                                            */
/* Its refusals are the sniffer's and then the codec measure's own, in their  */
/* words; and a total past the largest int extent.  A null output pointer is  */
/* refused first.                                                             */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData            : Buffer holding the image; a null pointer is      */
/*                           refused.                                         */
/*     iOffset             : Index of the image's first byte.                 */
/*     iLength             : Number of bytes available from iOffset.          */
/*     piFormatOut         : Receives the IMGDEC_FORMAT_* value.              */
/*     piWidthOut          : Receives the picture's width.                    */
/*     piHeightOut         : Receives its height.                             */
/*     piChannelsOut       : Receives its channels (a GIF's 4, RGBA).         */
/*     piBitsPerSampleOut  : Receives IMG_BITS_8 or IMG_BITS_16.              */
/*     piByteScratchOut    : Receives the bytes the byte scratch must hold.   */
/*     piShortScratchOut   : Receives the int16_t the short scratch must      */
/*                           hold.                                            */
/*     piUShortScratchOut  : Receives the uint16_t the unsigned short scratch */
/*                           must hold.                                       */
/*     piIntScratchOut     : Receives the ints the int scratch must hold.     */
/*     sReason             : Receives the cause on a false return.            */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when every output is set; FALSE leaves every one zero.      */
/*----------------------------------------------------------------------------*/
int IMGDEC_TryMeasureDecodeAny(IMG_strctBytes mbufData, int iOffset, int iLength,
    int *piFormatOut, int *piWidthOut, int *piHeightOut, int *piChannelsOut,
    int *piBitsPerSampleOut, int *piByteScratchOut, int *piShortScratchOut,
    int *piUShortScratchOut, int *piIntScratchOut, char sReason[])
{
    Imgdec_strctPlan plnUse;

    if (piFormatOut == NULL || piWidthOut == NULL || piHeightOut == NULL ||
        piChannelsOut == NULL || piBitsPerSampleOut == NULL || piByteScratchOut == NULL ||
        piShortScratchOut == NULL || piUShortScratchOut == NULL || piIntScratchOut == NULL)
    {   /* A size with nowhere to go: the caller's own mistake, refused first. */
        Imgdec_SetReason(sReason, IMG_REASON_BYTES, "dispatch measure output is NULL");
        return(FALSE);
    }

    /* Nothing measured until the plan below is made. */
    (*piFormatOut)        = IMGDEC_FORMAT_UNKNOWN;
    (*piWidthOut)         = 0;
    (*piHeightOut)        = 0;
    (*piChannelsOut)      = 0;
    (*piBitsPerSampleOut) = 0;
    (*piByteScratchOut)   = 0;
    (*piShortScratchOut)  = 0;
    (*piUShortScratchOut) = 0;
    (*piIntScratchOut)    = 0;

    if (!Imgdec_TryPlan(mbufData, iOffset, iLength, &plnUse, sReason))
    {   /* Not an image this library decodes, or one too large: the   */
        /* sniffer's or the codec's own reason.                       */
        return(FALSE);
    }

    /* The plan's shape and totals; the planner proved each fits an int. */
    (*piFormatOut)        = plnUse.Imgdecp_iFormat;
    (*piWidthOut)         = plnUse.Imgdecp_iWidth;
    (*piHeightOut)        = plnUse.Imgdecp_iHeight;
    (*piChannelsOut)      = plnUse.Imgdecp_iChannels;
    (*piBitsPerSampleOut) = plnUse.Imgdecp_iBitsPerSample;
    (*piByteScratchOut)   = (int)plnUse.Imgdecp_lBytes;
    (*piShortScratchOut)  = (int)plnUse.Imgdecp_lShorts;
    (*piUShortScratchOut) = (int)plnUse.Imgdecp_lUShorts;
    (*piIntScratchOut)    = (int)plnUse.Imgdecp_lInts;

    /* Every output set. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* IMGDEC_TryDecodeAnyInto:                                                   */
/*                                                                            */
/* The dispatch's buffer form, second half: sniffs the file and decodes it    */
/* through its codec's buffer form into the caller's picture, every piece of  */
/* the codec's working storage carved from the caller's four scratch          */
/* buffers -- so nothing the picture sizes is allocated, whatever the         */
/* format; a PNG's palette table and zlib's inflater, both fixed in size,     */
/* are the only allocations.                                                  */
/*                                                                            */
/* THE CARVING, IN THE ORDER IT IS MADE, from each scratch buffer's start:    */
/* PNG -- bytes: the compressed stream, the inflated scanlines, the           */
/* unfilter's workspace, then (8-bit) the staging and an interlaced file's    */
/* pass buffer; unsigned shorts: (16-bit) the staging and the pass buffer --  */
/* the codec's Work form takes all of them.  BMP -- bytes: the                */
/* palette (BMP_DECODE_PALETTE_BYTES).  GIF -- bytes: the history (a byte a   */
/* pixel), the disposal snapshot (four a pixel), the global and local color   */
/* tables, the dictionary's first-character, suffix and emit-stack tables;    */
/* shorts: the prefix table (GIF_LZW_MAX_CODES).  JPEG -- bytes: the decoded  */
/* bytes, the planes, the expanded rows, the tables' values and code lengths; */
/* shorts: the coefficients, the fast-AC lookups; unsigned shorts: the fast   */
/* lookups; ints: the canonical codes.  QOI needs none.                       */
/*                                                                            */
/* A scratch buffer may be longer than the measure said, its slack never      */
/* touched; one a format does not use may be null.  The picture's shape is    */
/* the codec's to check, exactly as the measure gave it.  Its refusals are    */
/* the sniffer's, then a scratch buffer too short, then the codec's own.      */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData           : Buffer holding the image; a null pointer is       */
/*                          refused.                                          */
/*     iOffset            : Index of the image's first byte.                  */
/*     iLength            : Number of bytes available from iOffset.           */
/*     imgIo              : The picture to fill, the measured shape exactly.  */
/*     mbufByteScratch    : Byte scratch, the measure's count or more.        */
/*     mbufShortScratch   : int16_t scratch, likewise.                        */
/*     mbufUShortScratch  : uint16_t scratch, likewise.                       */
/*     mbufIntScratch     : int scratch, likewise.                            */
/*     sReason            : Receives the cause on a false return.             */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the picture holds the decoded image (a GIF's first     */
/*           frame); FALSE on a refusal, the picture then undefined.          */
/*----------------------------------------------------------------------------*/
int IMGDEC_TryDecodeAnyInto(IMG_strctBytes mbufData, int iOffset, int iLength,
    IMG_strctBuffer *imgIo, IMG_strctBytes mbufByteScratch, IMG_strctShorts mbufShortScratch,
    IMG_strctUShorts mbufUShortScratch, IMG_strctInts mbufIntScratch, char sReason[])
{
    uint8_t *pBytes;
    int iBytesLength;
    int16_t *pShorts;
    int iShortsLength;
    uint16_t *pUShorts;
    int iUShortsLength;
    int *pInts;
    int iIntsLength;
    Imgdec_strctPlan plnUse;
    int iPixels;
    int iAt;
    int iShortAt;
    uint8_t *pPass8;
    uint16_t *pPass16;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pBytes         = mbufByteScratch.IMGBY_pData;
    iBytesLength   = mbufByteScratch.IMGBY_iCount;
    pShorts        = mbufShortScratch.IMGSH_pData;
    iShortsLength  = mbufShortScratch.IMGSH_iCount;
    pUShorts       = mbufUShortScratch.IMGUS_pData;
    iUShortsLength = mbufUShortScratch.IMGUS_iCount;
    pInts          = mbufIntScratch.IMGIN_pData;
    iIntsLength    = mbufIntScratch.IMGIN_iCount;

    /* The format and every piece's size, by the measure's own plan. */
    if (!Imgdec_TryPlan(mbufData, iOffset, iLength, &plnUse, sReason))
    {   /* Not an image this library decodes, or one too large. */
        return(FALSE);
    }

    if ((plnUse.Imgdecp_lBytes > 0 && (pBytes == NULL || (int64_t)iBytesLength < plnUse.Imgdecp_lBytes)) ||
        (plnUse.Imgdecp_lShorts > 0 && (pShorts == NULL || (int64_t)iShortsLength < plnUse.Imgdecp_lShorts)) ||
        (plnUse.Imgdecp_lUShorts > 0 && (pUShorts == NULL || (int64_t)iUShortsLength < plnUse.Imgdecp_lUShorts)) ||
        (plnUse.Imgdecp_lInts > 0 && (pInts == NULL || (int64_t)iIntsLength < plnUse.Imgdecp_lInts)))
    {   /* A scratch buffer this file needs is missing or too short: the   */
        /* four counts named together, as the measure gives them.          */
        Imgdec_SetReason(sReason, IMG_REASON_BYTES,
                         "dispatch scratch needs %lld bytes, %lld shorts, %lld unsigned shorts and %lld ints",
                         (long long)plnUse.Imgdecp_lBytes, (long long)plnUse.Imgdecp_lShorts,
                         (long long)plnUse.Imgdecp_lUShorts, (long long)plnUse.Imgdecp_lInts);
        return(FALSE);
    }

    if (plnUse.Imgdecp_iFormat == IMGDEC_FORMAT_PNG)
    {   /* PNG: the two streams and the unfilter's workspace from the     */
        /* bytes, then the staging and an interlaced file's pass buffer   */
        /* in the picture's own width -- bytes at 8 bits, unsigned        */
        /* shorts at 16 -- the other width's pair empty.  The Work form   */
        /* takes every piece, so the decode allocates nothing the         */
        /* picture sizes; a pass count of 0 (not interlaced) is handed    */
        /* over as no buffer, which is what the codec asks for then.      */
        iAt     = plnUse.Imgdecp_iPngIdat + plnUse.Imgdecp_iPngRaw;
        pPass8  = NULL;
        pPass16 = NULL;

        if (plnUse.Imgdecp_iBitsPerSample == IMG_BITS_16)
        {   /* Wide staging and pass buffer, end to end in the shorts. */

            if (plnUse.Imgdecp_iPngPass > 0)
            {   /* Interlaced: the pass buffer follows the staging. */
                pPass16 = &pUShorts[plnUse.Imgdecp_iPngStage];
            }

            return(PNG_TryDecodeIntoWork(mbufData, iOffset, iLength,
                                         IMG_Bytes(pBytes, plnUse.Imgdecp_iPngIdat),
                                         IMG_Bytes(&pBytes[plnUse.Imgdecp_iPngIdat], plnUse.Imgdecp_iPngRaw),
                                         IMG_Bytes(NULL, 0),
                                         IMG_UShorts(pUShorts, plnUse.Imgdecp_iPngStage),
                                         IMG_Bytes(&pBytes[iAt], plnUse.Imgdecp_iPngWork),
                                         IMG_Bytes(NULL, 0),
                                         IMG_UShorts(pPass16, plnUse.Imgdecp_iPngPass),
                                         imgIo, sReason));
        }

        if (plnUse.Imgdecp_iPngPass > 0)
        {   /* Interlaced: the pass buffer follows the byte staging. */
            pPass8 = &pBytes[iAt + plnUse.Imgdecp_iPngWork + plnUse.Imgdecp_iPngStage];
        }

        /* Byte staging and pass buffer, after the streams and the workspace. */
        return(PNG_TryDecodeIntoWork(mbufData, iOffset, iLength,
                                     IMG_Bytes(pBytes, plnUse.Imgdecp_iPngIdat),
                                     IMG_Bytes(&pBytes[plnUse.Imgdecp_iPngIdat], plnUse.Imgdecp_iPngRaw),
                                     IMG_Bytes(&pBytes[iAt + plnUse.Imgdecp_iPngWork], plnUse.Imgdecp_iPngStage),
                                     IMG_UShorts(NULL, 0),
                                     IMG_Bytes(&pBytes[iAt], plnUse.Imgdecp_iPngWork),
                                     IMG_Bytes(pPass8, plnUse.Imgdecp_iPngPass),
                                     IMG_UShorts(NULL, 0), imgIo, sReason));
    }

    if (plnUse.Imgdecp_iFormat == IMGDEC_FORMAT_QOI)
    {   /* QOI decodes straight into the picture with no scratch. */
        return(QOI_TryDecodeInto(mbufData, iOffset, iLength, imgIo, sReason));
    }

    if (plnUse.Imgdecp_iFormat == IMGDEC_FORMAT_BMP)
    {   /* BMP: the palette, the bytes' first run. */
        return(BMP_TryDecodeInto(mbufData, iOffset, iLength,
                                 IMG_Bytes(pBytes, BMP_DECODE_PALETTE_BYTES), imgIo, sReason));
    }

    if (plnUse.Imgdecp_iFormat == IMGDEC_FORMAT_GIF)
    {   /* GIF: the history and the snapshot sized by the screen, then the   */
        /* fixed tables, each its run of the bytes in turn; the prefix       */
        /* table the shorts' first run.  The snapshot is always given, so    */
        /* a disposal-3 frame never makes its own.                           */
        iPixels = plnUse.Imgdecp_iWidth * plnUse.Imgdecp_iHeight;
        iAt     = iPixels + (iPixels * 4);

        return(GIF_TryDecodeInto(mbufData, iOffset, iLength,
                                 IMG_Bytes(pBytes, iPixels),
                                 IMG_Bytes(&pBytes[iPixels], iPixels * 4),
                                 IMG_Bytes(&pBytes[iAt], GIF_DECODE_PALETTE_BYTES),
                                 IMG_Bytes(&pBytes[iAt + GIF_DECODE_PALETTE_BYTES], GIF_DECODE_PALETTE_BYTES),
                                 IMG_Shorts(pShorts, GIF_LZW_MAX_CODES),
                                 IMG_Bytes(&pBytes[iAt + (2 * GIF_DECODE_PALETTE_BYTES)], GIF_DECODE_CODE_TABLE_BYTES),
                                 IMG_Bytes(&pBytes[iAt + (2 * GIF_DECODE_PALETTE_BYTES) + GIF_DECODE_CODE_TABLE_BYTES], GIF_DECODE_CODE_TABLE_BYTES),
                                 IMG_Bytes(&pBytes[iAt + (2 * GIF_DECODE_PALETTE_BYTES) + (2 * GIF_DECODE_CODE_TABLE_BYTES)], GIF_DECODE_CODE_TABLE_BYTES),
                                 imgIo, sReason));
    }

    if (plnUse.Imgdecp_iFormat == IMGDEC_FORMAT_JPEG)
    {   /* JPEG: the bytes' runs in the order the Into lists them -- the      */
        /* decoded bytes, the planes, the rows, then the tables' values and   */
        /* code lengths; the shorts' -- the coefficients, then the fast-AC    */
        /* lookups; the fast lookups and the codes their buffers' first       */
        /* runs.                                                              */
        iAt      = plnUse.Imgdecp_iJpegDecoded + plnUse.Imgdecp_iJpegPlanes + plnUse.Imgdecp_iJpegLines;
        iShortAt = plnUse.Imgdecp_iJpegCoefficients;

        return(JPEG_TryDecodeInto(mbufData, iOffset, iLength, imgIo,
                                  IMG_Shorts(pShorts, plnUse.Imgdecp_iJpegCoefficients),
                                  IMG_Bytes(pBytes, plnUse.Imgdecp_iJpegDecoded),
                                  IMG_Bytes(&pBytes[plnUse.Imgdecp_iJpegDecoded], plnUse.Imgdecp_iJpegPlanes),
                                  IMG_Bytes(&pBytes[plnUse.Imgdecp_iJpegDecoded + plnUse.Imgdecp_iJpegPlanes], plnUse.Imgdecp_iJpegLines),
                                  IMG_UShorts(pUShorts, JPEG_DECODE_FAST_ENTRIES),
                                  IMG_Shorts(&pShorts[iShortAt], JPEG_DECODE_FAST_ENTRIES),
                                  IMG_Ints(pInts, JPEG_DECODE_CODE_INTS),
                                  IMG_Bytes(&pBytes[iAt], JPEG_DECODE_VALUE_BYTES),
                                  IMG_Bytes(&pBytes[iAt + JPEG_DECODE_VALUE_BYTES], JPEG_DECODE_SIZE_BYTES),
                                  sReason));
    }

    /* Unreachable while the planner only plans the five formats above;   */
    /* written out for the same reason IMGDEC_TryDecodeAny's is.          */
    Imgdec_SetReason(sReason, IMG_REASON_BYTES, "format identifier %d has no decoder branch in IMGDEC_TryDecodeAnyInto", plnUse.Imgdecp_iFormat);
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* IMGDEC_FormatName:                                                         */
/*                                                                            */
/* Turns an IMGDEC_FORMAT_* value into a short display name, written into     */
/* the caller's string.                                                       */
/*                                                                            */
/* Public surface, kept for callers outside the library (a log line, a        */
/* report); nothing inside the library names a format for display.            */
/*                                                                            */
/* Arguments:                                                                 */
/*     iFormat       : An IMGDEC_FORMAT_* value, or any other int.            */
/*     sName         : The caller's string the name is written into.          */
/*     iNameCapacity : Its size in bytes, the terminator included.            */
/*                                                                            */
/* Returns:                                                                   */
/*     char *        : sName, holding the format's short name, or a bracketed */
/*                     rendering of the raw number when the value is not one  */
/*                     this function knows, cut to fit.  NULL when there is   */
/*                     no storage.                                            */
/*----------------------------------------------------------------------------*/

char *IMGDEC_FormatName(int iFormat, char sName[], int iNameCapacity)
{
    if (sName == NULL || iNameCapacity <= 0)
    {   /* The name needs the caller's writable storage, and there is none. */
        return(NULL);
    }

    if (iFormat == IMGDEC_FORMAT_PNG)
    {   /* Portable Network Graphics. */
        Imgdec_SetReason(sName, iNameCapacity, "PNG");
        return(sName);
    }

    if (iFormat == IMGDEC_FORMAT_JPEG)
    {   /* JFIF or EXIF JPEG. */
        Imgdec_SetReason(sName, iNameCapacity, "JPEG");
        return(sName);
    }

    if (iFormat == IMGDEC_FORMAT_BMP)
    {   /* Windows or OS-2 device-independent bitmap. */
        Imgdec_SetReason(sName, iNameCapacity, "BMP");
        return(sName);
    }

    if (iFormat == IMGDEC_FORMAT_QOI)
    {   /* Quite OK Image. */
        Imgdec_SetReason(sName, iNameCapacity, "QOI");
        return(sName);
    }

    if (iFormat == IMGDEC_FORMAT_GIF)
    {   /* Either GIF revision. */
        Imgdec_SetReason(sName, iNameCapacity, "GIF");
        return(sName);
    }

    if (iFormat == IMGDEC_FORMAT_UNKNOWN)
    {   /* The sniffer's own "nothing matched" value. */
        Imgdec_SetReason(sName, iNameCapacity, "unknown");
        return(sName);
    }

    /* Some value that is not one of the constants at all -- render   */
    /* it visibly rather than pretending it is "unknown", so a bad    */
    /* identifier would show instead of blending in.                  */
    Imgdec_SetReason(sName, iNameCapacity, "<format %d>", iFormat);

    /* The caller owns the bounded string, including unknown identifiers. */
    return(sName);
}

/*----------------------------------------------------------------------------*/
/* Imgdec_MatchesMagic:                                                       */
/*                                                                            */
/* Compares the first bytes of a window against a signature.  Private         */
/* because it is a detail of sniffing, and because it deliberately            */
/* does no bounds validation of its own -- IMGDEC_TrySniffFormat has          */
/* already validated the window before the first call, and repeating          */
/* that per signature would be six redundant checks per sniff.                */
/*                                                                            */
/* A window SHORTER than the signature is a non-match rather than an          */
/* error: a four-byte file is simply not a PNG, and saying so is the          */
/* correct answer rather than a complaint.                                    */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrData   : Buffer holding the image; already validated.               */
/*     iOffset   : Index of the image's first byte.                           */
/*     iLength   : Number of bytes available from iOffset.                    */
/*     mbufMagic : The signature to compare against.                          */
/*                                                                            */
/* Returns:                                                                   */
/*     int       : TRUE when every byte of the signature is present at the    */
/*                 start of the window; FALSE otherwise, including            */
/*                 when the window is too short to hold it.                   */
/*----------------------------------------------------------------------------*/

static int Imgdec_MatchesMagic(const uint8_t arrData[], int iOffset, int iLength, IMG_strctBytes mbufMagic)
{
    uint8_t *pMagic;
    int iMagicLength;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pMagic = mbufMagic.IMGBY_pData;
    iMagicLength = mbufMagic.IMGBY_iCount;

    if (iLength < iMagicLength)
    {   /* Too few bytes available for this signature to be present at all. */
        return(FALSE);
    }

    for (i = 0; i < iMagicLength; i++)
    {   /* One signature byte per iteration.                            */
        /* Byte-for-byte compare; bail on the first difference rather   */
        /* than scanning the whole signature every time.                */
        if (arrData[iOffset + i] != pMagic[i])
        {   /* This byte differs, so the signature cannot match. */
            return(FALSE);
        }
    }

    /* Every byte of the signature was present, in order, at the   */
    /* start of the window.                                        */
    return(TRUE);
}

/*-----------------------------------------------------------------------------*/
/* Imgdec_SetReason:                                                           */
/*                                                                             */
/* Render an optional caller-owned diagnostic without allocating on error.     */
/*                                                                             */
/* Arguments:                                                                  */
/*     sReason     : the string written into, or null for no text.             */
/*     iReasonSize : its size in bytes, the terminator included.               */
/*     sFormat     : the printf-style format of the text.                      */
/*     ...         : the values the format names.                              */
/*                                                                             */
/* Returns:                                                                    */
/*     void : bounded NUL-terminated text, or no text when storage is omitted. */
/*-----------------------------------------------------------------------------*/
static void Imgdec_SetReason(char sReason[], int iReasonSize,
    const char *sFormat, ...)
{
    va_list args;

    /* Status remains authoritative when diagnostic storage is absent. */
    if (sReason == NULL || iReasonSize <= 0)
    {   /* No storage may be touched. */
        return;
    }

    /* The bounded formatter retains a terminator even when text is truncated. */
    va_start(args, sFormat);
    vsnprintf(sReason, (size_t)iReasonSize, sFormat, args);
    va_end(args);
    sReason[iReasonSize - 1] = '\0';
}

/*----------------------------------------------------------------------------*/
/* Imgdec_TryPlan:                                                            */
/*                                                                            */
/* The one place the dispatch's buffer form works out what a file needs:      */
/* sniffs its format, asks that codec's own measure for the picture's shape   */
/* and the sizes the file decides, and sums every piece -- those and the      */
/* codec's fixed tables -- into the four scratch totals.  The measure and     */
/* the Into both call it, so the totals one hands back are the totals the     */
/* other checks and carves by.                                                */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData : Buffer holding the image.                                   */
/*     iOffset  : Index of the image's first byte.                            */
/*     iLength  : Number of bytes available from iOffset.                     */
/*     plnOut   : Receives the plan; zeroed first, so a refusal leaves it     */
/*                empty.                                                      */
/*     sReason  : Receives the sniffer's or the codec measure's reason, or    */
/*                the too-large one, on a false return.                       */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the plan is complete and every total fits an int.      */
/*----------------------------------------------------------------------------*/
static int Imgdec_TryPlan(IMG_strctBytes mbufData, int iOffset, int iLength,
    Imgdec_strctPlan *plnOut, char sReason[])
{
    int64_t lPixels;
    int     iChannels;

    /* Empty until each codec's branch fills it. */
    memset(plnOut, 0, sizeof(*plnOut));

    if (!IMGDEC_TrySniffFormat(mbufData, iOffset, iLength, &plnOut->Imgdecp_iFormat, sReason))
    {   /* An unusable window, or no signature this library knows. */
        return(FALSE);
    }

    if (plnOut->Imgdecp_iFormat == IMGDEC_FORMAT_PNG)
    {   /* PNG's Work measure gives the shape and its five file-decided     */
        /* pieces -- the Work form, not the cover, so the Into can hand     */
        /* the codec its workspace and pass buffer too, and nothing the     */
        /* picture sizes is allocated inside the decode.  The staging and   */
        /* the pass buffer go to the scratch of their own sample width.     */
        if (!PNG_TryMeasureDecodeWork(mbufData, iOffset, iLength, &plnOut->Imgdecp_iWidth,
                                      &plnOut->Imgdecp_iHeight, &plnOut->Imgdecp_iChannels,
                                      &plnOut->Imgdecp_iBitsPerSample, &plnOut->Imgdecp_iPngIdat,
                                      &plnOut->Imgdecp_iPngRaw, &plnOut->Imgdecp_iPngStage,
                                      &plnOut->Imgdecp_iPngWork, &plnOut->Imgdecp_iPngPass, sReason))
        {   /* The codec's own refusal. */
            return(FALSE);
        }

        /* The two streams and the workspace are bytes whatever the depth. */
        plnOut->Imgdecp_lBytes = (int64_t)plnOut->Imgdecp_iPngIdat + (int64_t)plnOut->Imgdecp_iPngRaw +
                                 (int64_t)plnOut->Imgdecp_iPngWork;

        if (plnOut->Imgdecp_iBitsPerSample == IMG_BITS_16)
        {   /* A 16-bit picture stages, and passes, in unsigned shorts. */
            plnOut->Imgdecp_lUShorts = (int64_t)plnOut->Imgdecp_iPngStage + (int64_t)plnOut->Imgdecp_iPngPass;
        }
        else
        {   /* An 8-bit one in bytes, after the streams and the workspace. */
            plnOut->Imgdecp_lBytes = plnOut->Imgdecp_lBytes + plnOut->Imgdecp_iPngStage +
                                     plnOut->Imgdecp_iPngPass;
        }
    }
    else if (plnOut->Imgdecp_iFormat == IMGDEC_FORMAT_QOI)
    {   /* QOI's measure gives the shape; it needs no scratch. */
        if (!QOI_TryMeasureDecode(mbufData, iOffset, iLength, &plnOut->Imgdecp_iWidth,
                                  &plnOut->Imgdecp_iHeight, &plnOut->Imgdecp_iChannels, sReason))
        {   /* The codec's own refusal. */
            return(FALSE);
        }

        plnOut->Imgdecp_iBitsPerSample = IMG_BITS_8;
    }
    else if (plnOut->Imgdecp_iFormat == IMGDEC_FORMAT_BMP)
    {   /* BMP's measure gives the shape; its one piece is the fixed palette. */
        if (!BMP_TryMeasureDecode(mbufData, iOffset, iLength, &plnOut->Imgdecp_iWidth,
                                  &plnOut->Imgdecp_iHeight, &plnOut->Imgdecp_iChannels, sReason))
        {   /* The codec's own refusal. */
            return(FALSE);
        }

        plnOut->Imgdecp_iBitsPerSample = IMG_BITS_8;
        plnOut->Imgdecp_lBytes         = BMP_DECODE_PALETTE_BYTES;
    }
    else if (plnOut->Imgdecp_iFormat == IMGDEC_FORMAT_GIF)
    {   /* GIF's measure gives the screen; the picture is RGBA, and the      */
        /* pieces are the history and snapshot by the screen's pixels plus   */
        /* the two color tables and the four dictionary tables.              */
        if (!GIF_TryMeasureDecode(mbufData, iOffset, iLength, &plnOut->Imgdecp_iWidth,
                                  &plnOut->Imgdecp_iHeight, sReason))
        {   /* The codec's own refusal. */
            return(FALSE);
        }

        plnOut->Imgdecp_iChannels      = 4;
        plnOut->Imgdecp_iBitsPerSample = IMG_BITS_8;
        lPixels = (int64_t)plnOut->Imgdecp_iWidth * (int64_t)plnOut->Imgdecp_iHeight;
        plnOut->Imgdecp_lBytes  = lPixels + (lPixels * 4) + (2 * (int64_t)GIF_DECODE_PALETTE_BYTES) +
                                  (3 * (int64_t)GIF_DECODE_CODE_TABLE_BYTES);
        plnOut->Imgdecp_lShorts = GIF_LZW_MAX_CODES;
    }
    else if (plnOut->Imgdecp_iFormat == IMGDEC_FORMAT_JPEG)
    {   /* JPEG's measure gives the shape and its four image-sized pieces;   */
        /* the five table arrays are fixed by its constants.                 */
        if (!JPEG_TryMeasureDecode(mbufData, iOffset, iLength, &plnOut->Imgdecp_iWidth,
                                   &plnOut->Imgdecp_iHeight, &iChannels,
                                   &plnOut->Imgdecp_iJpegCoefficients, &plnOut->Imgdecp_iJpegDecoded,
                                   &plnOut->Imgdecp_iJpegPlanes, &plnOut->Imgdecp_iJpegLines, sReason))
        {   /* The codec's own refusal. */
            return(FALSE);
        }

        plnOut->Imgdecp_iChannels      = iChannels;
        plnOut->Imgdecp_iBitsPerSample = IMG_BITS_8;
        plnOut->Imgdecp_lBytes   = (int64_t)plnOut->Imgdecp_iJpegDecoded + (int64_t)plnOut->Imgdecp_iJpegPlanes +
                                   (int64_t)plnOut->Imgdecp_iJpegLines + JPEG_DECODE_VALUE_BYTES +
                                   JPEG_DECODE_SIZE_BYTES;
        plnOut->Imgdecp_lShorts  = (int64_t)plnOut->Imgdecp_iJpegCoefficients + JPEG_DECODE_FAST_ENTRIES;
        plnOut->Imgdecp_lUShorts = JPEG_DECODE_FAST_ENTRIES;
        plnOut->Imgdecp_lInts    = JPEG_DECODE_CODE_INTS;
    }
    else
    {   /* Unreachable while the sniffer knows only the five formats above. */
        Imgdec_SetReason(sReason, IMG_REASON_BYTES, "format identifier %d has no decoder branch in IMGDEC_TryMeasureDecodeAny", plnOut->Imgdecp_iFormat);
        memset(plnOut, 0, sizeof(*plnOut));
        return(FALSE);
    }

    if (plnOut->Imgdecp_lBytes > (int64_t)INT_MAX || plnOut->Imgdecp_lShorts > (int64_t)INT_MAX ||
        plnOut->Imgdecp_lUShorts > (int64_t)INT_MAX || plnOut->Imgdecp_lInts > (int64_t)INT_MAX)
    {   /* A total past the largest int extent: no buffer could hold it. */
        Imgdec_SetReason(sReason, IMG_REASON_BYTES, "dispatch: the working storage for a %dx%d picture exceeds the maximum array length", plnOut->Imgdecp_iWidth, plnOut->Imgdecp_iHeight);
        memset(plnOut, 0, sizeof(*plnOut));
        return(FALSE);
    }

    /* Every piece and total set. */
    return(TRUE);
}
