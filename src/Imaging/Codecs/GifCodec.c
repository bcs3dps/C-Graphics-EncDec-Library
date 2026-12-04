/*-----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                            */
/* Copyright (c) 2026 B. C. Services                                           */
/*                                                                             */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for   */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.         */
/*-----------------------------------------------------------------------------*/
/* GifCodec.c -- GIF decode and encode                             (GIF_)      */
/*-----------------------------------------------------------------------------*/
/* Transcoded from stb_image.h v2.30 (nothings/stb, commit 2c980bb5), the      */
/* GIF decode path at lines 6552 to 7080.  Structure and variable roles are    */
/* kept so this file can be diffed against its source when it misbehaves;      */
/* naming and commentary are this library's own.                               */
/*                                                                             */
/* stb is dual-licensed MIT / public domain, either of which permits its use   */
/* under this file's MIT OR GPL-2.0-or-later.                                  */
/*                                                                             */
/*-----------------------------------------------------------------------------*/
/* WHAT THIS FILE DOES: GIF IN BOTH DIRECTIONS, COMPLETE -- stills AND         */
/* animation, decode AND encode.                                               */
/*                                                                             */
/* GIF_TryDecode, GIF_TryMeasureDecode and GIF_TryDecodeInto serve             */
/* ImageDecoderDispatch.c.  GIF_TryDecodeFrames, the encoders and the other    */
/* public helpers are the library's surface for its callers.                   */
/*                                                                             */
/* THE RASTER: the header and logical screen descriptor, global                */
/* and local color tables, the image descriptor, the LZW stream, the           */
/* four-pass interlace walk and the transparent-index rule, ending at          */
/* GIF_TryDecode, which returns the first frame composited onto the logical    */
/* screen.                                                                     */
/*                                                                             */
/* ANIMATION ON TOP OF IT: per-frame delays, the loop count from the           */
/* NETSCAPE application extension, the four disposal methods, compositing      */
/* across frames, and GIF_TryDecodeFrames, which returns every frame as a      */
/* complete image.                                                             */
/*                                                                             */
/* ENCODE: GIF_TryEncode writes the container, a global color                  */
/* table taken EXACTLY from the image when its colors fit, and an LZW raster.  */
/* That exact path preserves visible colors and binary alpha.                  */
/*                                                                             */
/* ADAPTIVE QUANTISATION: a median-split palette over the image's              */
/* own colors, with optional Floyd-Steinberg dithering, so an image with       */
/* more colors than the table can hold is APPROXIMATED rather than refused.    */
/* GIFOPT_iPaletteSize and GIFOPT_bDither are both honoured.                   */
/*                                                                             */
/* THE EXACT PALETTE IS STILL TRIED FIRST, ALWAYS, and that ordering is why    */
/* the zero-tolerance guarantee survives quantisation intact: an image that    */
/* FITS is still encoded losslessly, and the quantiser is reached only by      */
/* images that could not be written at all otherwise.                          */
/*                                                                             */
/* ANIMATION ENCODE: GIF_TryEncodeFrames, in two forms chosen by whether a     */
/* hole ever OPENS between consecutive frames -- delta frames with disposal    */
/* 1, or self-contained full-canvas frames with disposal 2.                    */
/*                                                                             */
/* A null argument, a short buffer and a picture of the wrong shape are        */
/* refused with a reason; each allocation is tested and a failure refused;     */
/* the records have Init and Release functions and flag each buffer the        */
/* caller attached; and reasons go into the caller's fixed-size buffer through */
/* Gif_SetReason and Gif_PrefixReason.                                         */
/*-----------------------------------------------------------------------------*/
/* THE ENCODER'S LINEAGE IS MIXED, AND DELIBERATELY SO.  The decode half is    */
/* transcoded from stb, which writes no GIF at all, so the encode half has     */
/* no counterpart there to follow.                                             */
/*                                                                             */
/*   - THE LZW WRITER IS OURS, written from the GIF89a specification and       */
/*     from this file's own decoder rather than transcribed from anywhere.     */
/*     An LZW encoder is the decoder run backwards; writing it keeps the two   */
/*     directions symmetric and diffable the way the QOI codec's pair is.      */
/*     GIF_TryEncodeLzwRaster's header names the three places the two halves   */
/*     must agree exactly.                                                     */
/*                                                                             */
/*   - THE QUANTISER IS TRANSCODED FROM gif-h (charlietangora/gif-h, commit    */
/*     70b64528), chosen for that purpose because its bitDepth and dither      */
/*     parameters map 1:1 onto this library's palette-size and dither          */
/*     options.  gif.h's own header says "Public domain", which permits its    */
/*     use under this file's MIT OR GPL-2.0-or-later.  Its GifSplitPalette,    */
/*     GifMakePalette, GifGetClosestPaletteColor, GifDitherImage and           */
/*     GifThresholdImage became the GIF_Quant* group.                          */
/*                                                                             */
/* A mixed lineage is acceptable because each part names its own source.       */
/* PngCodec.c does the same, decoding from stb and encoding from lodepng.      */
/*                                                                             */
/* TWO THINGS gif-h DOES THAT THIS FILE DELIBERATELY DOES NOT, both            */
/* adaptations rather than defects:                                            */
/*                                                                             */
/*   1. IT RESERVES PALETTE INDEX 0 AS TRANSPARENT UNCONDITIONALLY, because    */
/*      its whole inter-frame delta scheme marks unchanged pixels              */
/*      transparent.  For an animation that is exactly right; for a still      */
/*      image it silently costs a color, so a 256-entry table would carry      */
/*      255.  Here it is the caller's choice through GIFOPT_iTransparency,     */
/*      whose default asks the IMAGE rather than the caller.                   */
/*                                                                             */
/*   2. IT WRITES A LOCAL COLOR TABLE PER FRAME rather than a global one.      */
/*      Legal, and normal for animation -- but a single still image            */
/*      conventionally carries a global table, and that is what both GDI+      */
/*      and Pillow emit (as found; not re-run here).                           */
/*-----------------------------------------------------------------------------*/
/* gif-h's GifSwapPixels LOSES THE SECOND PIXEL'S ALPHA, and this file does    */
/* not copy that.  It is a gif-h matter, so it is not among the three          */
/* deviations from stb numbered below.                                         */
/*                                                                             */
/* Its line reads "uint8_t aB = image[pixA*4+3];" where the function's other   */
/* loads of the second pixel use pixB, so a swap gives BOTH pixels the first   */
/* one's alpha.                                                                */
/* GIF_QuantSwapPixels reads pixB there.  Nothing can see the difference       */
/* today: the buffer being shuffled is a throwaway copy that is only ever      */
/* read for R, G and B, in gif-h or here.                                      */
/*                                                                             */
/* NOT A DEVIATION, and listed here because it looks like one: the tree        */
/* search is APPROXIMATE.  gif-h prunes subtrees the way an exact              */
/* nearest-neighbour search does.  Averages alone stay inside their pixels'    */
/* partition bounds, and so do the dither's channel extremes, taken over a     */
/* leaf's own pixels -- but the mean partition leaves its range's last pixel   */
/* on the right whatever its value, and an empty leaf keeps zero, so a leaf    */
/* can lie across an ancestor's plane and be pruned away.  Against an          */
/* exhaustive scan over 20 000 colors it disagrees 2 times, the worst          */
/* costing 6 of a possible 765 (as found; not re-run here).                    */
/*-----------------------------------------------------------------------------*/
/* HOW A GIF IS LAID OUT, because the rest of this file assumes it.            */
/*                                                                             */
/* A six-byte signature, "GIF87a" or "GIF89a".  Then the LOGICAL SCREEN        */
/* DESCRIPTOR -- width and height as little-endian 16-bit values, a packed     */
/* flags byte, a background color index and a pixel aspect ratio.  Bit 7 of    */
/* the flags says a GLOBAL COLOR TABLE follows, and its low three bits give    */
/* the size as 2 << n entries of three bytes each, R then G then B.            */
/*                                                                             */
/* After that the file is a sequence of BLOCKS, each introduced by one byte:   */
/*                                                                             */
/*   0x2C   IMAGE DESCRIPTOR -- left, top, width, height (all LE16) and a      */
/*          packed byte whose bit 7 means a LOCAL color table follows and      */
/*          whose bit 6 means the raster is INTERLACED.  Then the LZW data.    */
/*   0x21   EXTENSION -- a second byte names which.  0xF9 is the Graphic       */
/*          Control Extension, carrying the disposal method, the transparent   */
/*          index and the delay.  An application extension naming              */
/*          NETSCAPE2.0 carries the loop count, which is read.  Comments,      */
/*          plain text (a rendering block this decoder does not draw) and      */
/*          other applications are skipped.                                    */
/*   0x3B   TRAILER -- the stream ends.                                        */
/*                                                                             */
/* EVERY MULTI-BYTE FIELD IN A GIF IS LITTLE-ENDIAN, as in BMP and unlike      */
/* PNG, JPEG and QOI, which are big-endian on the wire.  Reading one field     */
/* with the wrong reader yields a plausible wrong number rather than a         */
/* failure, so the calls below are deliberately BYTER_TryReadU16LE throughout  */
/* and never the BE form.                                                      */
/*                                                                             */
/* SUB-BLOCKS: the LZW data and every extension payload are stored as a chain  */
/* of length-prefixed chunks, each up to 255 bytes, terminated by a length of  */
/* zero.  A reader that treats the payload as one span walks straight off the  */
/* end of the first chunk.                                                     */
/*                                                                             */
/* A FRAME NEED NOT FILL THE SCREEN.  The image descriptor carries its own     */
/* origin and size, and the rest of the logical screen keeps whatever was      */
/* there -- which on the first frame is nothing at all.  That is why the       */
/* decoded buffer is the LOGICAL SCREEN's size and not the frame's.            */
/*-----------------------------------------------------------------------------*/
/* THREE DELIBERATE DEVIATIONS FROM stb.  The first keeps a damaged file from  */
/* exhausting the call stack; the second and third correct stb paths.          */
/*                                                                             */
/*   1. THE LZW PREFIX WALK IS ITERATIVE, NOT RECURSIVE.  A dictionary entry   */
/*      names its prefix, so emitting one code means walking a backward        */
/*      chain and writing it out FORWARDS.  stb does that by recursing into    */
/*      stbi__out_gif_code, one C stack frame per character, and a chain may   */
/*      legally reach 4096 entries.  That is a deep call stack, and            */
/*      exhausting it would let a damaged GIF crash its caller.                */
/*      This library's contract is explicit that a corrupt image is DATA       */
/*      and must come back as FALSE plus a reason. So the                      */
/*      chain is walked into an explicit stack and replayed in reverse, with   */
/*      a hard depth bound of GIF_LZW_MAX_CODES.  The output is identical      */
/*      character for character; only the mechanism differs.                   */
/*                                                                             */
/*   2. THE FIRST-FRAME BACKGROUND FILL WRITES RGBA, NOT BGRA -- a BUG in      */
/*      stb, and the reason it is invisible is worth knowing.  stb stores a    */
/*      color table entry as B, G, R, A: its parse_colortable puts the         */
/*      first byte read (RED, per the specification) at index 2.  Its          */
/*      per-pixel writer then un-swaps, emitting c[2], c[1], c[0], c[3] --     */
/*      correct RGBA.  But its first-frame background fill memcpys the         */
/*      palette entry STRAIGHT into the output with no swap, so every pixel    */
/*      the first frame did not draw gets its RED AND BLUE EXCHANGED.          */
/*                                                                             */
/*      This file stores color table entries as RGBA in the first place, so    */
/*      both paths copy straight through and the two agree by construction.    */
/*      The double swap stb performs on every pixel is removed with it.        */
/*                                                                             */
/*      The fill is guarded by "first_frame && bgindex > 0", and both GDI+     */
/*      and Pillow write a background index of ZERO (as found; not re-run      */
/*      here), so seeing it takes a file with a non-zero background index and  */
/*      a frame smaller than the screen.                                       */
/*                                                                             */
/*   3. THE ANIMATION MODEL IS WRITTEN FROM THE SPECIFICATION, NOT             */
/*      TRANSCRIBED, because stb's reads out of bounds by inspection (not      */
/*      run).  Its multi-frame driver sets two_back = out - 2 * stride,        */
/*      which addresses memory BEFORE its own allocation, where it means the   */
/*      frame at out + (layers - 2) * stride; disposal method 3 then reads     */
/*      through it.  That is stb_image.h at the commit named above.            */
/*                                                                             */
/*      GIF_ApplyPendingDisposal implements the GIF89a definition instead,     */
/*      which is both correct and simpler: "restore to previous" means the     */
/*      canvas as it stood BEFORE THE CURRENT FRAME DREW -- a snapshot taken   */
/*      at that moment -- and has nothing to do with the frame two back.  No   */
/*      history of earlier output frames is needed for that restoration.       */
/*      That function's header carries the rest, including why "restore to     */
/*      background" clears to transparent rather than to the background        */
/*      color the specification names.                                         */
/*                                                                             */
/* AND ONE STALE COMMENT IN THE SOURCE, flagged so a reader diffing against    */
/* it is not misled.  stb's raster loop is introduced by "support no starting  */
/* clear code", and the code beneath it does the opposite: it pre-seeds avail  */
/* and oldcode as though a clear had been seen, and then REFUSES the first     */
/* data code if no clear code actually arrived.  The refusal is kept.          */
/*-----------------------------------------------------------------------------*/

/* The codec's own declarations and the records they use; TRUE / FALSE and   */
/* IMG_REASON_BYTES; the dispatch's IMGDEC_TryValidateWindow; INT_MAX and    */
/* CHAR_BIT; size_t; the fixed-width types and UINT32_C / INT32_MAX;         */
/* calloc, malloc, realloc and free; vsnprintf; va_list; and memset,         */
/* memcpy, memmove, memcmp and strlen.                                       */
#include "GifCodec.h"
#include "../ImagingDefs.h"
#include "../Core/ImageDecoderDispatch.h"
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

/*----------------------------------------------------------------------------*/
/* GIF codec:                                                                 */
/* The GIF codec, complete in both directions: stills and animation on        */
/* the decode side, and on the encode side the container, the LZW writer,     */
/* an exact palette, adaptive quantisation with dithering, and animation.     */
/*                                                                            */
/* PORTABILITY: pure array and integer work, no platform surface.             */
/*----------------------------------------------------------------------------*/

/* The file's private definitions: the NETSCAPE extension, the delay's unit,   */
/* the signature's length, the encoder's fixed fields, one reason buffer's     */
/* size and the encoder dictionary's hash multiplier.                          */

/*----------------------------------------------------------------------------*/
/* The NETSCAPE application extension, which is where a loop count            */
/* lives.  It is not in the GIF89a specification -- it is a                   */
/* convention from Netscape Navigator 2.0, and the loop-count                 */
/* convention this decoder recognizes.                                        */
/*----------------------------------------------------------------------------*/

#define GIF_APP_ID_LENGTH (11)                         // the identifier plus authentication code, as one span
static const char GIF_APP_NETSCAPE[] = "NETSCAPE2.0";  // the only application extension this decoder reads
#define GIF_NETSCAPE_LOOP (1)                          // sub-block byte 0 when the payload carries a loop count

/*----------------------------------------------------------------------------*/
/* A GIF stores its delay in HUNDREDTHS of a second; this library and         */
/* FRM_strctFrameSet both work in milliseconds.                               */
/*----------------------------------------------------------------------------*/

#define GIF_DELAY_TO_MS (10)  // multiply the wire value by this

/*----------------------------------------------------------------------------*/
/* The signature.  Six bytes: "GIF" then a two-digit revision then            */
/* 'a'.  This decoder takes the two revisions it knows, 87a and 89a.          */
/*----------------------------------------------------------------------------*/

#define GIF_SIG_LENGTH (6)  // bytes in "GIF87a" or "GIF89a"

/*----------------------------------------------------------------------------*/
/* Fields only the ENCODER writes, as a conventional file carries             */
/* them.  The decoder reads none of the three: it ignores the color           */
/* resolution and takes a frame's disposal and delay from the file            */
/* itself.                                                                    */
/*----------------------------------------------------------------------------*/

#define GIF_COLOR_RESOLUTION (0x70)  // bits 6-4 of the screen descriptor: 7 means eight bits per primary
#define GIF_STILL_DISPOSAL (0x00)    // bits 4-2 of the extension byte: a still frame specifies no disposal
#define GIF_STILL_DELAY (0)          // hundredths of a second; a still image does not wait

/* The size of the reason buffer GIF_TryDecodeFrames gives its replay walk. */
#define GIF_REPLAY_REASON_BYTES IMG_REASON_BYTES  // bytes of Gif_TryReplayFrameWalk's own reason buffer in GIF_TryDecodeFrames: a reason buffer, so the library's one size

/* The encoder dictionary's hash: the multiplier that spreads a packed key   */
/* over the map's buckets.  Which bucket a key lands in never decides the    */
/* code number it is given.  The map's capacity, GIF_DICTIONARY_SLOTS, is    */
/* in the header, since a caller of GIF_TryEncodeLzwRasterInto sizes its     */
/* dictionary by it.                                                         */
#define GIF_HASH_MULTIPLIER UINT32_C(2654435761)  // fold/multiply dictionary mixing; bucket order never sets code numbers

/* Private operations -- documentation table; the definitions keep the   */
/* order the file reads best in.                                         */
static int Gif_QuantSplitNode(IMG_strctBytes mbufIo, int iOffset, int iNumPixels,
                              int iTreeNode, int iTreeLevel, int bForDither, GIFQ_strctQuantPalette *palIo,
                              int *piSubPixelsA); // one tree node's split, called by the iterative walk
static int Gif_QuantSearchNode(const GIFQ_strctQuantPalette *palIn, int iRed, int iGreen,
                               int iBlue, int *piBestInd, int *piBestDiff, int iTreeRoot, int *piNearNode, int *piFarNode,
                               int *piFarDist);              // one tree node's search, called by the iterative walk
static void *Gif_Allocate(int iCount, size_t uElementSize);  // zero-filled storage of a checked size; a count of zero gives a one-element block
static int Gif_AllocateByteVector(uint8_t **ppData, int *piLength,
                                  int *pbOwn, int iCount, size_t uElementSize); // attach a fresh byte vector, or keep the caller's when long enough
static int Gif_AllocateIntVector(int **ppData, int *piLength,
                                 int *pbOwn, int iCount, size_t uElementSize); // attach a fresh int vector
static int Gif_AllocateShortVector(int16_t **ppData, int *piLength,
                                   int *pbOwn, int iCount, size_t uElementSize);  // attach a fresh int16_t vector, or keep the caller's when long enough
static void Gif_MapClear(GIFD_strctEntry *pEntries, int iSlots);                  // empty every slot of a map, keeping its storage
static int Gif_TryReplayFrameWalk(IMG_strctBytes mbufData, int iOffset, int iLength,
                                  char sReason[]);  // the frame decode's own walk, for the decoder's refusal of a file
static int Gif_MapFind(const GIFD_strctEntry *pEntries, int iSlots,
                       int iKey, int *piValue); // find a packed key by linear probing
static void Gif_MapInsert(GIFD_strctEntry *pEntries, int iSlots,
                          int iKey, int iValue);                           // record a key and the number the caller gave it, in a map with room
static int Gif_ValidPalette(const GIFQ_strctQuantPalette *pal);            // whether a palette's tables hold its entry count
static void Gif_ReleaseIndices(uint8_t ***pppRows, int iFrames);           // free a list of frame rows, null rows included, then the list
static int Gif_PushLzwByteAt(GIFE_strctEncodeState *stateIo, int iByte);   // GIF_PushLzwByte without its entry test, for the raster's own validated state
static int Gif_EmitLzwCodeAt(GIFE_strctEncodeState *stateIo, int iCode);   // GIF_EmitLzwCode without its entry test, for the raster's own validated state
static void Gif_QuantSwapPixelsAt(uint8_t arrIo[], int iPixA, int iPixB);  // GIF_QuantSwapPixels without its entry test, for the partitions' validated ranges
static int Gif_QuantPartitionAt(uint8_t arrIo[], int iLeft, int iRight, int iElt,
                                int iPivot);               // GIF_QuantPartition without its entry test, for the median search's validated range
static int Gif_Signed32(uint32_t uValue);                  // the signed value of 32 bits of wrapping arithmetic
static int Gif_ArithmeticShift32(int iValue, int iCount);  // a right shift that keeps the sign, on either C target
static void Gif_ReadRgba(const IMG_strctBuffer *imgIn, int iPixel, int *piRed, int *piGreen,
                         int *piBlue, int *piAlpha); // one pixel of a 1- to 4-channel 8-bit picture, widened to RGBA as IMG_TryConvertChannels widens it
static void Gif_SetReason(char sReason[], int iReasonCapacity,
                          const char *sFormat, ...); // format the reason text, if a reason buffer was given
static void Gif_PrefixReason(char sReason[], int iReasonCapacity,
                             const char *sFormat, ...);                   // put a prefix in front of the reason text already there
static int64_t Gif_SingleFrameBound(int64_t lPixels, int iTableEntries);  // the most bytes a one-frame file can take, for the Sizes function and the encode's overflow

/*----------------------------------------------------------------------------*/
/* GIF_TryParseHeader:                                                        */
/*                                                                            */
/* Reads the signature and the logical screen descriptor, and the             */
/* global color table when one is present.                                    */
/*                                                                            */
/* PUBLIC so a caller can parse a header directly, without a raster behind    */
/* it.                                                                        */
/*                                                                            */
/* THE VERSION IS RECORDED BUT NOT ENFORCED, deliberately.  A GIF87a          */
/* file carrying an 89a-only block is malformed by the letter of the          */
/* specification, and this decoder reads it anyway: refusing would            */
/* reject a picture it can draw.  Nothing in this library reads the flag      */
/* once it is set; it is kept for a caller.                                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     rdrIo    : Positioned at the first byte of the file.  Advanced         */
/*                past the header and the global table.  A null pointer is    */
/*                refused.                                                    */
/*     stateIo  : Receives the palette and the descriptor fields.  A null     */
/*                pointer is refused, likewise.                               */
/*     hdrOut   : Receives the parsed header (values only, no pointers),      */
/*                cleared on parse failure.  A null pointer is refused.       */
/*     sReason  : Receives "" on success, or why the file was refused.        */
/*                                                                            */
/* Returns:                                                                   */
/*     int      : TRUE when the header is present and self-consistent.        */
/*----------------------------------------------------------------------------*/

int GIF_TryParseHeader(BYTER_strctReader *rdrIo, GIFS_strctDecodeState *stateIo,
    GIFH_strctHeader *hdrOut, char sReason[])
{
    int bOk;
    GIFH_strctHeader hdr;
    uint8_t *pSig;
    int iVersion;
    int iEntries;
    int iValue;

    /* The output pointer checked first, before anything is written to it. */
    if (hdrOut == NULL)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* No signature copy yet, and the answer FALSE until the last lines are   */
    /* reached; the cleanup at the end frees the copy on every path.          */
    pSig = NULL;
    bOk = FALSE;

    /* Fail closed: no header unless the last lines are reached. */
    memset(hdrOut, 0, sizeof(*hdrOut));
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    if (rdrIo == NULL)
    {   /* A null reader is a CALLER bug, not malformed image data. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: null rdrIo argument");
        goto GIF_TryParseHeader_error_cleanup;
    }

    if (stateIo == NULL)
    {   /* Likewise -- the caller owns the state object. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: null stateIo argument");
        goto GIF_TryParseHeader_error_cleanup;
    }

    if (!BYTER_TryReadBytes(rdrIo, GIF_SIG_LENGTH, &pSig))
    {   /* The signature is short or its independent copy could not allocate.   */
        /* A failed copy can mean no memory while the source span is intact.    */
        if (BYTER_Remaining(rdrIo) >= GIF_SIG_LENGTH)
        {   /* The reader leaves its cursor unchanged when allocation fails. */
            Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: not enough memory to copy the signature");
        }
        else
        {   /* Fewer than six bytes left: the file is truncated. */
            Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file is too short to hold a signature");
        }
        goto GIF_TryParseHeader_error_cleanup;
    }

    /* The first four bytes never vary between the two revisions, so   */
    /* they are checked together and the revision digit separately.    */
    if (pSig[0] != (uint8_t)'G' || pSig[1] != (uint8_t)'I' ||
        pSig[2] != (uint8_t)'F' || pSig[3] != (uint8_t)'8')
    {   /* Not a GIF.  Said plainly, because that is what a caller   */
        /* handing us the wrong bytes most needs told.               */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file does not begin with a GIF signature");
        goto GIF_TryParseHeader_error_cleanup;
    }

    /* The digit that tells the two revisions apart. */
    iVersion = (int)pSig[4];

    if (iVersion != (int)'7' && iVersion != (int)'9')
    {   /* Not one of the two revisions this decoder knows: refused,   */
        /* the byte shown as the character it is.                      */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: revision '8%c' is not 87a or 89a",
            (char)iVersion);
        goto GIF_TryParseHeader_error_cleanup;
    }

    if (pSig[5] != (uint8_t)'a')
    {   /* The trailing 'a' is part of the signature, not decoration. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the signature does not end with 'a'");
        goto GIF_TryParseHeader_error_cleanup;
    }

    /* The signature passed.  The header record starts cleared, so a field   */
    /* the reads below do not set is zero rather than stack garbage.         */
    memset(&hdr, 0, sizeof(hdr));

    /* Record the accepted revision without enforcing later block versions. */
    hdr.GIFH_bIs89a = (iVersion == (int)'9');

    /* EVERY MULTI-BYTE FIELD IN A GIF IS LITTLE-ENDIAN, so the LE   */
    /* reader is used deliberately here and the BE one appears       */
    /* nowhere in this file.                                         */
    if (!BYTER_TryReadU16LE(rdrIo, &iValue))
    {   /* Truncated inside the logical screen descriptor. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file ends inside the logical screen width");
        goto GIF_TryParseHeader_error_cleanup;
    }

    /* The canvas's width, not the frame's. */
    hdr.GIFH_iWidth = iValue;

    if (!BYTER_TryReadU16LE(rdrIo, &iValue))
    {   /* Truncated one field later. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file ends inside the logical screen height");
        goto GIF_TryParseHeader_error_cleanup;
    }

    /* The canvas's height. */
    hdr.GIFH_iHeight = iValue;

    if (!BYTER_TryReadU8(rdrIo, &iValue))
    {   /* Truncated at the packed flags byte. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file ends at the logical screen flags");
        goto GIF_TryParseHeader_error_cleanup;
    }

    /* The packed byte: the global table's flag and size bits, used below. */
    hdr.GIFH_iFlags = iValue;

    if (!BYTER_TryReadU8(rdrIo, &iValue))
    {   /* Truncated at the background index. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file ends at the background color index");
        goto GIF_TryParseHeader_error_cleanup;
    }

    /* Only the first frame's fill ever reads this. */
    hdr.GIFH_iBackgroundIndex = iValue;

    if (!BYTER_TryReadU8(rdrIo, &iValue))
    {   /* Truncated at the aspect ratio. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file ends at the pixel aspect ratio");
        goto GIF_TryParseHeader_error_cleanup;
    }

    /* Kept on the header and never applied: pixels stay square here. */
    hdr.GIFH_iAspectRatio = iValue;

    /* A ZERO DIMENSION IS REFUSED HERE rather than being allowed to   */
    /* produce an empty buffer downstream.  IMG_strctBuffer's own      */
    /* validation requires at least one pixel each way, so accepting   */
    /* it would only move the failure somewhere less informative.      */
    if (hdr.GIFH_iWidth < 1 || hdr.GIFH_iHeight < 1)
    {   /* A screen with no area cannot hold a picture. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF: the logical screen is %dx%d, which has no area", hdr.GIFH_iWidth,
            hdr.GIFH_iHeight);
        goto GIF_TryParseHeader_error_cleanup;
    }

    /* Bit 7, lifted out for the tests below. */
    hdr.GIFH_bHasGlobalTable = ((hdr.GIFH_iFlags & GIF_FLAG_COLOR_TABLE) != 0);

    /* The size field is an EXPONENT, not a count: n means 2 << n   */
    /* entries, so 7 means 256 and 0 means 2.  There is no way to   */
    /* express a table of one entry or of an odd size.              */
    iEntries = 0;

    if (hdr.GIFH_bHasGlobalTable)
    {   /* Bit 7 says a global table follows the descriptor. */
        iEntries = 2 << (hdr.GIFH_iFlags & GIF_FLAG_TABLE_SIZE);
    }

    /* Zero when there is no table, so the field cannot mislead. */
    hdr.GIFH_iGlobalTableEntries = iEntries;

    /* Carry the descriptor fields into the decode state before the    */
    /* table is read, because GIF_TryParseColorTable writes into the   */
    /* state's palette array.                                          */
    stateIo->GIFS_iWidth = hdr.GIFH_iWidth;
    stateIo->GIFS_iHeight = hdr.GIFH_iHeight;
    stateIo->GIFS_iFlags = hdr.GIFH_iFlags;

    if (hdr.GIFH_iBackgroundIndex < iEntries)
    {   /* An index inside the global table: the color the first   */
        /* frame's undrawn pixels are painted with.                */
        stateIo->GIFS_iBackgroundIndex = hdr.GIFH_iBackgroundIndex;
    }
    else
    {   /* No global table, where GIF89a has the field ignored, or   */
        /* an index past its end, which this decoder treats the      */
        /* same way by its own choice: the state holds zero, which   */
        /* the first frame's fill leaves transparent, rather than    */
        /* painting an empty entry's zeros as opaque black.          */
        stateIo->GIFS_iBackgroundIndex = 0;
    }

    /* NO TRANSPARENT INDEX IS IN FORCE UNTIL A GRAPHIC CONTROL        */
    /* EXTENSION SAYS SO.  Minus one rather than zero, because zero    */
    /* is a perfectly ordinary palette index and a decoder that used   */
    /* it as the sentinel would silently punch holes in every image    */
    /* whose first palette entry is used.                              */
    stateIo->GIFS_iTransparentIndex = -1;

    if (stateIo->GIFS_pGlobalPalette == NULL)
    {   /* First use of this state object: give it its palettes. */
        if (!Gif_AllocateByteVector(&stateIo->GIFS_pGlobalPalette,
            &stateIo->GIFS_iGlobalPaletteLength,
            &stateIo->GIFS_bOwnGlobalPalette,
            GIF_PALETTE_ENTRIES * GIF_PALETTE_STRIDE, 1) ||
            !Gif_AllocateByteVector(&stateIo->GIFS_pLocalPalette,
            &stateIo->GIFS_iLocalPaletteLength,
            &stateIo->GIFS_bOwnLocalPalette,
            GIF_PALETTE_ENTRIES * GIF_PALETTE_STRIDE, 1))
        {   /* No memory for a color table: refused.  A table made before the   */
            /* failure stays the state's, freed by its release.                 */
            Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: not enough memory for color tables");
            goto GIF_TryParseHeader_error_cleanup;
        }
    }

    if (hdr.GIFH_bHasGlobalTable)
    {   /* Read the global table, with no transparent index yet --     */
        /* the Graphic Control Extension that names one has not been   */
        /* seen, and it will punch the alpha when it arrives.          */
        if (!GIF_TryParseColorTable(rdrIo, IMG_Bytes(stateIo->GIFS_pGlobalPalette, stateIo->GIFS_iGlobalPaletteLength), iEntries, -1, sReason))
        {   /* The table was cut short, or the palette's extent was refused. */
            goto GIF_TryParseHeader_error_cleanup;
        }
    }

    /* Handed to the caller only now that the whole header has been read. */
    *hdrOut = hdr;

    /* The signature copy was local scratch; the header contains only values. */
    free(pSig);

    /* The screen is described and the global palette, if any, is in   */
    /* hand; the caller may now allocate a canvas and walk blocks.     */
    bOk = TRUE;
    pSig = NULL;

GIF_TryParseHeader_error_cleanup:
    /* Every path ends here.  A refusal frees the signature copy (on success   */
    /* it was freed above and is NULL); the state keeps the vectors it owns.   */
    free(pSig);

    /* TRUE only when the whole header was read and handed to the caller. */
    return(bOk);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryParseColorTable:                                                    */
/*                                                                            */
/* Reads one color table of iEntries three-byte RGB entries and               */
/* stores them as four-byte RGBA.                                             */
/*                                                                            */
/* THE ENTRIES ARE STORED RGBA, WHICH IS DEVIATION 2 (see the file            */
/* header).  stb stores them B, G, R, A and un-swaps at every pixel;          */
/* its background fill forgets to, and emits the background color             */
/* with red and blue exchanged.  Storing the natural order removes            */
/* both the per-pixel swap and the bug.                                       */
/*                                                                            */
/* ENTRIES BEYOND iEntries ARE LEFT ALONE, not cleared.  A frame may          */
/* name an index its own table does not define, and GIF_PutPixel              */
/* masks an index to 0..255, so it stays inside the 256-entry array           */
/* and reads whatever is there: zero, undrawn, in a table never               */
/* filled that far, or an earlier local table's color.  Clearing              */
/* would cost writes per frame to change only such a file's pixels.           */
/*                                                                            */
/* Arguments:                                                                 */
/*     rdrIo         : Positioned at the first table byte.  Advanced          */
/*                     past the whole table.  A null pointer is refused.      */
/*     mbufPaletteIo : Receives the entries; at least 256 * 4 bytes.  A       */
/*                     null pointer or a shorter buffer is refused.           */
/*     iEntries      : How many entries to read, 2 to 256; a count outside    */
/*                     that range is refused.                                 */
/*     iTransparent  : Palette index to give an alpha of zero, or -1          */
/*                     when no index is transparent.                          */
/*     sReason       : Receives "" or why the table was refused.              */
/*                                                                            */
/* Returns:                                                                   */
/*     int           : TRUE when the whole table was present.                 */
/*----------------------------------------------------------------------------*/

int GIF_TryParseColorTable(BYTER_strctReader *rdrIo, IMG_strctBytes mbufPaletteIo,
    int iEntries, int iTransparent, char sReason[])
{
    uint8_t *pPaletteIo;
    int iPaletteLength;
    int iRed;
    int iGreen;
    int iBlue;
    int iBase;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pPaletteIo = mbufPaletteIo.IMGBY_pData;
    iPaletteLength = mbufPaletteIo.IMGBY_iCount;

    /* The arguments and the palette's length checked before anything is read. */
    if (rdrIo == NULL ||
        pPaletteIo == NULL ||
        iEntries < 2 ||
        iEntries > GIF_PALETTE_ENTRIES ||
        iPaletteLength < GIF_PALETTE_ENTRIES * GIF_PALETTE_STRIDE)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Stays "" unless a refusal below replaces it. */
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    for (i = 0; i < iEntries; i++)
    {   /* One three-byte entry per iteration, in file order. */
        if (!BYTER_TryReadU8(rdrIo, &iRed) ||
            !BYTER_TryReadU8(rdrIo, &iGreen) ||
            !BYTER_TryReadU8(rdrIo, &iBlue))
        {   /* The table is cut short.  Naming the entry that failed   */
            /* tells a reader how much of the table was present.       */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF: the color table ends after %d of %d entries", i, iEntries);
            return(FALSE);
        }

        /* Stored R, G, B in the file's own order; see the header. */
        iBase = i * GIF_PALETTE_STRIDE;

        pPaletteIo[iBase]     = (uint8_t)iRed;
        pPaletteIo[iBase + 1] = (uint8_t)iGreen;
        pPaletteIo[iBase + 2] = (uint8_t)iBlue;

        if (i == iTransparent)
        {   /* This is the index the Graphic Control Extension named. */
            pPaletteIo[iBase + 3] = 0;
        }
        else
        {   /* Every other entry is fully opaque. */
            pPaletteIo[iBase + 3] = (uint8_t)IMG_OPAQUE_8;
        }
    }

    /* The whole table was read and is now RGBA. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryAllocateCanvas:                                                     */
/*                                                                            */
/* Allocates the canvas and its history once the screen size is               */
/* known, and the LZW dictionary that goes with them.  Disposal 3's           */
/* restore buffer is not among them: GIF_TryDecodeNextFrame makes it          */
/* when a frame first asks for disposal 3, so a file with no such             */
/* frame never pays for one -- a still whose one frame asks for it            */
/* does, though nothing after that frame uses it.                             */
/*                                                                            */
/* THE CANVAS STARTS FULLY TRANSPARENT, which is not the same as              */
/* starting at the background color.  A GIF's first frame may leave           */
/* pixels undrawn, and what belongs there is decided AFTER the frame          */
/* by GIF_FillFirstFrameBackground, which needs to know which pixels          */
/* were drawn -- so the canvas cannot be pre-painted.  calloc supplies        */
/* zero-filled storage, so no separate canvas clear is needed.                */
/*                                                                            */
/* Running out of memory for the canvas, the history or any of the four       */
/* fixed-size dictionary tables answers FALSE; whatever was made before the   */
/* failure stays the state's, freed by GIFS_Release.  The screen's size is    */
/* tested here in 64 bits.                                                    */
/*                                                                            */
/* Arguments:                                                                 */
/*     stateIo  : Has its width and height set; receives the buffers.  A      */
/*                null pointer, or a state already holding one of them it     */
/*                made, is refused.                                           */
/*     sReason  : Receives "" or why the allocation was refused.              */
/*                                                                            */
/* Returns:                                                                   */
/*     int      : TRUE when every buffer exists.                              */
/*----------------------------------------------------------------------------*/

int GIF_TryAllocateCanvas(GIFS_strctDecodeState *stateIo, char sReason[])
{
    int64_t lPixels;
    int64_t lBytes;
    int iPixels;

    /* The state checked before anything is allocated.  A vector already       */
    /* attached is refused only when the state MADE it -- a live allocation    */
    /* from an earlier decode; one the caller attached (its own flag FALSE)    */
    /* is the caller's buffer for an Into decode, which the allocators below   */
    /* keep and clear.                                                         */
    if (stateIo == NULL ||
        stateIo->GIFS_iWidth < 1 ||
        stateIo->GIFS_iHeight < 1 ||
        (stateIo->GIFS_pOut != NULL && stateIo->GIFS_bOwnOut) ||
        (stateIo->GIFS_pHistory != NULL && stateIo->GIFS_bOwnHistory) ||
        (stateIo->GIFS_piCodePrefix != NULL && stateIo->GIFS_bOwnCodePrefix) ||
        (stateIo->GIFS_pCodeFirst != NULL && stateIo->GIFS_bOwnCodeFirst) ||
        (stateIo->GIFS_pCodeSuffix != NULL && stateIo->GIFS_bOwnCodeSuffix) ||
        (stateIo->GIFS_pEmitStack != NULL && stateIo->GIFS_bOwnEmitStack) ||
        (stateIo->GIFS_pRestore != NULL && stateIo->GIFS_bOwnRestore))
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Stays "" unless the refusal below replaces it. */
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    /* THE PRODUCT IS COMPUTED IN 64 BITS BEFORE ANYTHING IS                    */
    /* ALLOCATED.  A GIF's dimensions are sixteen bits each, so the             */
    /* worst case is 65535 x 65535 x 4, which is over seventeen                 */
    /* thousand million and cannot fit a signed int.  Computed in an int the    */
    /* product would wrap and the allocation be sized wrong; checked in         */
    /* int64_t it is a refusal, and the checked allocation below also reports   */
    /* a size that fits an index but not the machine.                           */
    lPixels = (int64_t)stateIo->GIFS_iWidth * (int64_t)stateIo->GIFS_iHeight;

    /* A file's sides are sixteen bits; a caller's own state may hold more. */
    if (lPixels > INT64_MAX / GIF_CHANNELS)
    {   /* Refuse before multiplying the element count into canvas bytes. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF: the logical screen needs more than two gigabytes of canvas");
        return(FALSE);
    }

    /* The checked pixel product can now be expressed as canvas bytes safely. */
    lBytes = lPixels * (int64_t)GIF_CHANNELS;

    if (lBytes > (int64_t)INT_MAX)
    {   /* The canvas's byte count does not fit an int: refused. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF: a logical screen of %dx%d needs more than two gigabytes of canvas",
            stateIo->GIFS_iWidth, stateIo->GIFS_iHeight);
        return(FALSE);
    }

    /* The narrowing the test above has made safe. */
    iPixels = (int)lPixels;

    /* The canvas and its history, for a still image as for an                  */
    /* animation; GIF_TryDecodeNextFrame makes disposal 3's restore buffer      */
    /* only when a frame requests that method, including in a still decode.     */
    /* A size under the limit can still be more than the machine has, from a    */
    /* header of a few bytes, and that is a refusal like any other.             */
    /* calloc supplies those initially transparent samples and history bytes.   */
    if (!Gif_AllocateByteVector(&stateIo->GIFS_pOut, &stateIo->GIFS_iOutLength,
        &stateIo->GIFS_bOwnOut, iPixels * GIF_CHANNELS, 1) ||
        !Gif_AllocateByteVector(&stateIo->GIFS_pHistory, &stateIo->GIFS_iHistoryLength,
        &stateIo->GIFS_bOwnHistory, iPixels, 1))
    {   /* Not enough memory for the canvases: refused. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF: a logical screen of %dx%d needs more memory than is available",
            stateIo->GIFS_iWidth, stateIo->GIFS_iHeight);
        return(FALSE);
    }

    /* The dictionary and the emit stack, sized as stb's codes[8192]. */
    if (!Gif_AllocateShortVector(&stateIo->GIFS_piCodePrefix, &stateIo->GIFS_iCodePrefixLength,
        &stateIo->GIFS_bOwnCodePrefix, GIF_LZW_MAX_CODES, sizeof(*stateIo->GIFS_piCodePrefix)) ||
        !Gif_AllocateByteVector(&stateIo->GIFS_pCodeFirst, &stateIo->GIFS_iCodeFirstLength,
        &stateIo->GIFS_bOwnCodeFirst, GIF_LZW_MAX_CODES, sizeof(*stateIo->GIFS_pCodeFirst)) ||
        !Gif_AllocateByteVector(&stateIo->GIFS_pCodeSuffix, &stateIo->GIFS_iCodeSuffixLength,
        &stateIo->GIFS_bOwnCodeSuffix, GIF_LZW_MAX_CODES, sizeof(*stateIo->GIFS_pCodeSuffix)) ||
        !Gif_AllocateByteVector(&stateIo->GIFS_pEmitStack, &stateIo->GIFS_iEmitStackLength,
        &stateIo->GIFS_bOwnEmitStack, GIF_LZW_MAX_CODES, sizeof(*stateIo->GIFS_pEmitStack)))
    {   /* Not enough memory for the dictionary: refused.  The state keeps   */
        /* every allocation that did succeed, for GIFS_Release.              */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: not enough memory for the LZW dictionary");
        return(FALSE);
    }

    /* One canvas row in bytes; the frame walk sets it again. */
    stateIo->GIFS_iLineSize = stateIo->GIFS_iWidth * GIF_CHANNELS;

    /* The canvas, its companions and the dictionary all exist. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* GIF_EmitCode:                                                              */
/*                                                                            */
/* Writes the whole character string one LZW code stands for, in the          */
/* order the picture needs it.                                                */
/*                                                                            */
/* THIS IS DEVIATION 1.  A dictionary entry stores the index of the           */
/* code it EXTENDS plus the one character it appends, so the string           */
/* is a backward chain and the characters come out in reverse.  stb           */
/* resolves that by recursing into itself before writing anything.            */
/* A chain may reach thousands of characters.  A deep call stack can          */
/* exhaust its thread, so this bounded iterative walk keeps malformed data    */
/* on a normal refusal path.                                                  */
/*                                                                            */
/* THE DEPTH BOUND IS A GUARD.  The raster decoder only ever writes           */
/* an entry whose prefix is an index BELOW its own, with roots                */
/* carrying -1, so through it the walk ends in fewer than                     */
/* GIF_LZW_MAX_CODES steps and this cannot fire.  It covers a                 */
/* caller of this public function that built its own dictionary.              */
/*                                                                            */
/* Arguments:                                                                 */
/*     stateIo  : Supplies the dictionary and the write cursor.  A null       */
/*                pointer is refused, as is an index past the dictionary's    */
/*                or the stack's storage.                                     */
/*     iCode    : The code to expand and draw.                                */
/*     sReason  : Receives "" or why the code was refused.                    */
/*                                                                            */
/* Returns:                                                                   */
/*     int      : TRUE when the string was drawn or clipped; FALSE on a       */
/*                dictionary, storage or raster-cursor refusal.               */
/*----------------------------------------------------------------------------*/

int GIF_EmitCode(GIFS_strctDecodeState *stateIo, int iCode, char sReason[])
{
    int iDepth;
    int iWalk;
    int i;

    /* The state and its dictionary checked before anything is read. */
    if (stateIo == NULL ||
        stateIo->GIFS_pEmitStack == NULL ||
        stateIo->GIFS_pCodeSuffix == NULL ||
        stateIo->GIFS_piCodePrefix == NULL)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* No reason yet; the stack starts empty and the walk at the code itself. */
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");
    iDepth = 0;
    iWalk  = iCode;

    while (iWalk >= 0)
    {   /* Walk the prefix chain, collecting suffixes as we go.  They   */
        /* come out last-character-first, which is why they are         */
        /* stacked rather than written.                                 */
        if (iDepth >= GIF_LZW_MAX_CODES)
        {   /* Longer than the dictionary can possibly be, so the   */
            /* chain must be corrupt.  Refuse rather than spin.     */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF: an LZW code expands to a chain longer than the dictionary, so the dictionary is corrupt");
            return(FALSE);
        }

        /* A public caller can supply a dictionary with invalid prefix indices. */
        if (iWalk >= stateIo->GIFS_iCodeSuffixLength ||
            iWalk >= stateIo->GIFS_iCodePrefixLength ||
            iDepth >= stateIo->GIFS_iEmitStackLength)
        {   /* An index past the dictionary's or the stack's storage. */
            Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: LZW prefix or emit stack exceeds its storage");
            return(FALSE);
        }

        /* This code's character goes on the stack, then its prefix's turn. */
        stateIo->GIFS_pEmitStack[iDepth] = stateIo->GIFS_pCodeSuffix[iWalk];
        iDepth = iDepth + 1;
        iWalk  = (int)stateIo->GIFS_piCodePrefix[iWalk];
    }

    for (i = iDepth - 1; i >= 0; i--)
    {   /* Replay forwards: the deepest prefix is the first character. */
        if (!GIF_PutPixel(stateIo, (int)stateIo->GIFS_pEmitStack[i]))
        {   /* The byte cursor no longer addresses the canvas: refused. */
            Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: raster cursor exceeds canvas storage");
            return(FALSE);
        }
    }

    /* The whole string is on the canvas, or was clipped away by the    */
    /* frame's bottom edge, which GIF_PutPixel decides per character.   */
    return(TRUE);
}

/*-----------------------------------------------------------------------------*/
/* GIF_PutPixel:                                                               */
/*                                                                             */
/* Draws one palette index at the write cursor and advances it,                */
/* including across the interlace passes.                                      */
/*                                                                             */
/* A TRANSPARENT PIXEL IS NOT DRAWN AT ALL -- it is not drawn AS               */
/* transparent.  Whatever the canvas already held stays, which is how          */
/* a GIF frame shows the frame beneath it through its holes.  Writing          */
/* a transparent black would erase the canvas instead, and on a                */
/* single frame the two are indistinguishable, so this is the sort of          */
/* fault that appears only once animation is added.  The cursor                */
/* advances either way: a transparent pixel still occupies its place.          */
/*                                                                             */
/* THE HISTORY BYTE IS SET EVEN FOR A TRANSPARENT PIXEL, matching              */
/* stb.  History records where the frame CLAIMED territory, not where          */
/* it changed a color, and that is what the first-frame background             */
/* fill needs.  Disposal here works from the frame's rectangle and             */
/* does not read it, unlike stb's.                                             */
/*                                                                             */
/* Arguments:                                                                  */
/*     stateIo  : Supplies the cursor, the canvas and the palette.  A null     */
/*                pointer is refused.                                          */
/*     iIndex   : Palette index to draw, 0 to 255.                             */
/*                                                                             */
/* Returns:                                                                    */
/*     int      : TRUE when the pixel was drawn, passed over as transparent    */
/*                or clipped below the frame, the cursor moved on; FALSE when  */
/*                the state is null or its canvas, history or palette does not */
/*                hold what the cursor and the index address.                  */
/*-----------------------------------------------------------------------------*/

int GIF_PutPixel(GIFS_strctDecodeState *stateIo, int iIndex)
{
    int iOut;
    int iEntry;
    int iAlpha;
    int64_t lNextY;

    /* The state checked first. */
    if (stateIo == NULL)
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    if (stateIo->GIFS_iCurY >= stateIo->GIFS_iMaxY)
    {   /* Past the frame's bottom edge.  A raster can carry more     */
        /* characters than the frame has pixels, so this is an        */
        /* ordinary stop, not an error, and it is exactly where stb   */
        /* returns too.                                               */
        return(TRUE);
    }

    /* The canvas offset, and the palette slot: the mask keeps any      */
    /* index inside the 256-entry array, whatever a minimum code size   */
    /* above 8 might have seeded the dictionary with.                   */
    iOut   = Gif_Signed32((uint32_t)stateIo->GIFS_iCurX + (uint32_t)stateIo->GIFS_iCurY);
    iEntry = (int)((uint32_t)iIndex & 0xFFu) * GIF_PALETTE_STRIDE;

    /* The state's canvas, history and palette must hold what is addressed. */
    if (iOut < 0 || stateIo->GIFS_pOut == NULL ||
        stateIo->GIFS_pHistory == NULL || stateIo->GIFS_pColorTable == NULL ||
        iOut / GIF_CHANNELS >= stateIo->GIFS_iHistoryLength ||
        stateIo->GIFS_iOutLength < GIF_CHANNELS ||
        iOut > stateIo->GIFS_iOutLength - GIF_CHANNELS ||
        stateIo->GIFS_iColorTableLength < GIF_PALETTE_STRIDE ||
        iEntry > stateIo->GIFS_iColorTableLength - GIF_PALETTE_STRIDE)
    {   /* The cursor or the index falls outside the state's arrays. */
        return(FALSE);
    }

    /* GIFS_pHistory IS INDEXED IN PIXELS while the cursor is in        */
    /* bytes, so the offset is divided by the channel count.  This is   */
    /* the one place the byte-scaled coordinates need translating and   */
    /* it is the one place a reader is likely to trip.                  */
    stateIo->GIFS_pHistory[iOut / GIF_CHANNELS] = 1;

    /* The entry's synthesised alpha decides whether anything is drawn. */
    iAlpha = (int)stateIo->GIFS_pColorTable[iEntry + 3];

    if (iAlpha > GIF_ALPHA_DRAW_ABOVE)
    {   /* An opaque entry: paint it.  The palette is already RGBA in   */
        /* this file (deviation 2), so the four bytes copy straight     */
        /* through with no channel swap.                                */
        stateIo->GIFS_pOut[iOut]     = stateIo->GIFS_pColorTable[iEntry];
        stateIo->GIFS_pOut[iOut + 1] = stateIo->GIFS_pColorTable[iEntry + 1];
        stateIo->GIFS_pOut[iOut + 2] = stateIo->GIFS_pColorTable[iEntry + 2];
        stateIo->GIFS_pOut[iOut + 3] = stateIo->GIFS_pColorTable[iEntry + 3];
    }

    /* The cursor moves on either way: a hole still occupies its place. */
    stateIo->GIFS_iCurX = Gif_Signed32((uint32_t)stateIo->GIFS_iCurX + GIF_CHANNELS);

    if (stateIo->GIFS_iCurX >= stateIo->GIFS_iMaxX)
    {   /* End of a raster row: back to the frame's left edge and     */
        /* down by one STEP, which is one row on a normal frame and   */
        /* eight on an interlaced frame's first pass.                 */
        stateIo->GIFS_iCurX = stateIo->GIFS_iStartX;

        /* The step is added in a long and held at the bottom edge:     */
        /* the cursor is a BYTE offset, so on a canvas just under the   */
        /* largest array eight rows past a pass's last row can pass     */
        /* an int, and a wrapped, negative cursor would slip past the   */
        /* bottom-edge test and index the canvas below zero.  Any       */
        /* value at or past GIFS_iMaxY means the same thing here --     */
        /* below the frame -- so the edge itself stands for them all.   */
        lNextY = (int64_t)stateIo->GIFS_iCurY + (int64_t)stateIo->GIFS_iStep;

        if (lNextY > (int64_t)stateIo->GIFS_iMaxY)
        {   /* Below the frame: the edge, which ends this pass. */
            lNextY = (int64_t)stateIo->GIFS_iMaxY;
        }

        /* Back to an int; the clamp above holds it at or below GIFS_iMaxY,   */
        /* so the narrowing loses nothing.                                    */
        stateIo->GIFS_iCurY = Gif_Signed32((uint32_t)lNextY);

        while (stateIo->GIFS_iCurY >= stateIo->GIFS_iMaxY &&
            stateIo->GIFS_iParse > 0)
        {   /* An interlace pass has finished, so drop to the next        */
            /* one.  GIF interlacing is four passes: rows 0, 8, 16...     */
            /* then 4, 12, 20... then 2, 6, 10... then every odd row.     */
            /* The spacings run 8, 8, 4, 2: the second pass keeps the     */
            /* first's, each after halves it, and each starts halfway     */
            /* into the gap the passes before it leave, which is what     */
            /* the shift by one expresses.  A WHILE rather than an IF     */
            /* because a short frame can exhaust several passes at once   */
            /* -- a three-row frame has no rows at all in pass two.       */
            stateIo->GIFS_iStep = Gif_Signed32((UINT32_C(1) << ((unsigned int)stateIo->GIFS_iParse & 31u)) *
                (uint32_t)stateIo->GIFS_iLineSize);
            /* F-16: a pass restart still uses the source's signed32 offset. */
            stateIo->GIFS_iCurY = Gif_Signed32((uint32_t)stateIo->GIFS_iStartY +
                (uint32_t)Gif_ArithmeticShift32(stateIo->GIFS_iStep, 1));
            stateIo->GIFS_iParse = stateIo->GIFS_iParse - 1;
        }
    }

    /* The pixel drawn, passed over or clipped, and the cursor moved on. */
    return(TRUE);
}

/*-------------------------------------------------------------------------------*/
/* GIF_TryDecodeLzwRaster:                                                       */
/*                                                                               */
/* Decodes one frame's LZW-compressed raster onto the canvas.                    */
/*                                                                               */
/* GIF's LZW IS NOT DEFLATE AND NOT THE UNISYS TIFF VARIANT.  Codes              */
/* are packed LEAST SIGNIFICANT BIT FIRST within each byte, which is             */
/* the opposite of JPEG's entropy stream in this same library, and               */
/* the code width GROWS as the dictionary fills -- normally from the             */
/* minimum code size plus one, up to twelve bits.  This decoder, as stb's        */
/* does, takes a minimum code size up to twelve, so its first codes may be       */
/* thirteen bits wide.  Two codes are reserved immediately above the             */
/* alphabet: CLEAR resets the dictionary and the width, and END terminates the   */
/* raster.                                                                       */
/*                                                                               */
/* THE DATA ARRIVES IN SUB-BLOCKS of at most 255 bytes each, chained             */
/* by a leading length byte and ended by a length of zero.  The                  */
/* refill below therefore fetches a new length whenever the current              */
/* chunk is spent, which is why iLen is loop state rather than a                 */
/* parameter.                                                                    */
/*                                                                               */
/* Arguments:                                                                    */
/*     rdrIo    : Positioned at the LZW minimum code size byte.  A null          */
/*                pointer is refused.                                            */
/*     stateIo  : Supplies the canvas, the cursor, the palette and the           */
/*                dictionary.  A null pointer, a state with no dictionary, or    */
/*                one whose dictionary is too short for a code, is refused.      */
/*     sReason  : Receives "" or why the raster was refused.                     */
/*                                                                               */
/* Returns:                                                                      */
/*     int      : TRUE when the raster ends -- at its END code, or at a          */
/*                sub-block terminator that comes first; FALSE on a refusal.     */
/*-------------------------------------------------------------------------------*/

int GIF_TryDecodeLzwRaster(BYTER_strctReader *rdrIo, GIFS_strctDecodeState *stateIo,
    char sReason[])
{
    int iMinCodeSize;
    int iClear;
    int iCodeSize;
    int iCodeMask;
    int iBits;
    int iValidBits;
    int iAvail;
    int iOldCode;
    int iLen;
    int iCode;
    int iByte;
    int iEntry;
    int bSeenClear;
    int i;

    /* The reader, the state and its dictionary checked before anything is read. */
    if (rdrIo == NULL ||
        stateIo == NULL ||
        stateIo->GIFS_piCodePrefix == NULL ||
        stateIo->GIFS_pCodeFirst == NULL ||
        stateIo->GIFS_pCodeSuffix == NULL)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Stays "" unless a refusal below replaces it. */
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    if (!BYTER_TryReadU8(rdrIo, &iMinCodeSize))
    {   /* The frame has a descriptor but no raster behind it. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF: the file ends where the LZW minimum code size should be");
        return(FALSE);
    }

    if (iMinCodeSize > GIF_LZW_MAX_MINIMUM)
    {   /* Past stb's ceiling, which is kept.  A palette needs at most      */
        /* eight; a minimum of twelve makes the first codes thirteen bits   */
        /* wide, past the twelve-bit limit codes otherwise keep to.         */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF: an LZW minimum code size of %d exceeds the maximum of %d", iMinCodeSize,
            GIF_LZW_MAX_MINIMUM);
        return(FALSE);
    }

    /* The clear code sits just above the alphabet, codes start one   */
    /* bit wider than it, and the bit window starts empty.            */
    iClear     = 1 << iMinCodeSize;
    iCodeSize  = iMinCodeSize + 1;
    iCodeMask  = (1 << iCodeSize) - 1;
    iBits      = 0;
    iValidBits = 0;

    /* A direct raster caller may provide a smaller but sufficient dictionary. */
    if (iClear > stateIo->GIFS_iCodePrefixLength ||
        iClear > stateIo->GIFS_iCodeFirstLength ||
        iClear > stateIo->GIFS_iCodeSuffixLength)
    {   /* The alphabet's roots would not fit the dictionary: refused before   */
        /* any is seeded.                                                      */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: LZW root alphabet exceeds dictionary storage");
        return(FALSE);
    }

    /* The single-character alphabet starts every learned prefix chain. */
    for (i = 0; i < iClear; i++)
    {   /* One root per iteration: the single-character strings.  A   */
        /* root has no prefix, which is what minus one records.       */
        stateIo->GIFS_piCodePrefix[i] = -1;
        stateIo->GIFS_pCodeFirst[i]  = (uint8_t)i;
        stateIo->GIFS_pCodeSuffix[i] = (uint8_t)i;
    }

    /* THE TWO CODES ABOVE THE ALPHABET ARE RESERVED, so the first      */
    /* dictionary entry a stream can define is at clear + 2.  Seeding   */
    /* iAvail here rather than at the first clear code is what lets a   */
    /* stream that omits its leading clear code still have a            */
    /* consistent dictionary -- although bSeenClear then refuses it     */
    /* anyway.  stb's comment claims the opposite; see the file         */
    /* header.                                                          */
    iAvail     = iClear + 2;
    iOldCode   = -1;
    iLen       = 0;
    bSeenClear = FALSE;

    for (;;)
    {   /* One pass either refills the bit window or spends a code    */
        /* from it, never both, which keeps the two concerns apart.   */
        if (iValidBits < iCodeSize)
        {   /* Not enough bits buffered to read a whole code. */
            if (iLen == 0)
            {   /* The current sub-block is spent; fetch the next   */
                /* one's length.                                    */
                if (!BYTER_TryReadU8(rdrIo, &iLen))
                {   /* The chain of sub-blocks was never terminated. */
                    Gif_SetReason(sReason, IMG_REASON_BYTES,
                        "GIF: the file ends inside the LZW sub-block chain");
                    return(FALSE);
                }

                if (iLen == 0)
                {   /* A zero length ends the chain.  Reaching here    */
                    /* means the raster stopped without an end code,   */
                    /* which stb's raster loop accepts and so does     */
                    /* this.  Whether the frame was full is not        */
                    /* tested; what was drawn stands.                  */
                    return(TRUE);
                }
            }

            if (!BYTER_TryReadU8(rdrIo, &iByte))
            {   /* A sub-block declared more bytes than the file has. */
                Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file ends inside an LZW sub-block");
                return(FALSE);
            }

            /* One byte of the current sub-block spent. */
            iLen = iLen - 1;

            /* LEAST SIGNIFICANT BIT FIRST: each new byte goes ABOVE         */
            /* the bits already buffered, and codes come off the             */
            /* bottom.  Shifting the other way decodes nonsense -- a wrong   */
            /* picture, or a code no entry defines and a refusal -- rather   */
            /* than failing every time.                                      */
            iBits      = iBits | (iByte << iValidBits);
            iValidBits = iValidBits + 8;
        }
        else
        {   /* Enough bits buffered: take one code off the bottom. */
            iCode      = iBits & iCodeMask;
            iBits      = iBits >> iCodeSize;
            iValidBits = iValidBits - iCodeSize;

            if (iCode == iClear)
            {   /* CLEAR: forget every learned string and go back to            */
                /* the starting code width.  An encoder emits this when it      */
                /* chooses to start over -- this library's own writer when      */
                /* the dictionary fills, though the format lets an encoder      */
                /* code on at twelve bits instead (the deferred clear below).   */
                iCodeSize  = iMinCodeSize + 1;
                iCodeMask  = (1 << iCodeSize) - 1;
                iAvail     = iClear + 2;
                iOldCode   = -1;
                bSeenClear = TRUE;
            }
            else if (iCode == iClear + 1)
            {   /* END OF INFORMATION: the raster is complete.  Walk   */
                /* the rest of the sub-block chain so the reader is    */
                /* left positioned at the next block rather than in    */
                /* the middle of this one.                             */
                if (!GIF_TrySkipSubBlockChain(rdrIo, iLen, sReason))
                {   /* Truncated in the trailing sub-blocks. */
                    return(FALSE);
                }

                /* The frame's raster ended where it said it would. */
                return(TRUE);
            }
            else if (iCode <= iAvail)
            {   /* An ordinary data code -- either one already in the    */
                /* dictionary, or the one this step is about to          */
                /* define, which is the classic self-referential case.   */
                if (!bSeenClear)
                {   /* A raster must open with a clear code.  Without one     */
                    /* this decoder refuses data, although the roots, avail   */
                    /* and the old code are already seeded.  The refusal is   */
                    /* stb's, kept; it is not a consequence of stale          */
                    /* dictionary data.                                       */
                    Gif_SetReason(sReason, IMG_REASON_BYTES,
                        "GIF: the LZW raster carries data before any clear code");
                    return(FALSE);
                }

                if (iOldCode >= 0 && iAvail <= GIF_LZW_CODE_LIMIT)
                {   /* Learn a new string: the previous one plus the     */
                    /* first character of this one -- only while a       */
                    /* twelve-bit code can name it.  Once the table is   */
                    /* full, the GIF89a specification's cover sheet      */
                    /* ("Deferred Clear Code in LZW Compression") has    */
                    /* the decoder leave it alone until a clear code,    */
                    /* an encoder being free to code on at twelve bits   */
                    /* meanwhile, so nothing is learned and nothing      */
                    /* refused (stb learns on and refuses past 8192).    */

                    /* The new entry, and the first character it copies from   */
                    /* the previous string, must both lie inside the           */
                    /* dictionary's storage.                                   */
                    if (iAvail >= stateIo->GIFS_iCodePrefixLength ||
                        iAvail >= stateIo->GIFS_iCodeFirstLength ||
                        iAvail >= stateIo->GIFS_iCodeSuffixLength ||
                        iOldCode >= stateIo->GIFS_iCodeFirstLength ||
                        (iCode != iAvail && iCode >= stateIo->GIFS_iCodeFirstLength))
                    {   /* A code past the dictionary's storage: refused   */
                        /* before anything is written.                     */
                        Gif_SetReason(sReason, IMG_REASON_BYTES,
                            "GIF: learned LZW code exceeds dictionary storage");
                        return(FALSE);
                    }

                    /* The new entry takes the next free code, and the next   */
                    /* free code moves up past it.                            */
                    iEntry = iAvail;
                    iAvail = iAvail + 1;

                    /* The new entry extends the previous string, so it   */
                    /* starts with that string's first character.         */
                    stateIo->GIFS_piCodePrefix[iEntry] = (int16_t)iOldCode;
                    stateIo->GIFS_pCodeFirst[iEntry] =
                        stateIo->GIFS_pCodeFirst[iOldCode];

                    /* THE SELF-REFERENTIAL CASE.  When the incoming    */
                    /* code IS the entry being defined, its first       */
                    /* character is not yet known from the dictionary   */
                    /* -- it is the first character of the previous     */
                    /* string, which is what was just stored.  Both     */
                    /* arms of stb's ternary give that same answer      */
                    /* here, because its comparison is made after the   */
                    /* increment and can therefore never be true;       */
                    /* the form below is the one that is actually       */
                    /* reachable.                                       */
                    if (iCode == iEntry)
                    {   /* The stream named the entry being defined. */
                        stateIo->GIFS_pCodeSuffix[iEntry] =
                            stateIo->GIFS_pCodeFirst[iEntry];
                    }
                    else
                    {   /* An ordinary already-known code. */
                        stateIo->GIFS_pCodeSuffix[iEntry] =
                            stateIo->GIFS_pCodeFirst[iCode];
                    }
                }
                else if (iCode == iAvail)
                {   /* The not-yet-defined code when no entry is      */
                    /* being learned: the first code after a clear,   */
                    /* with no previous string to extend, or a code   */
                    /* past the twelve-bit ceiling, where learning    */
                    /* has stopped.  Either way nothing defines it.   */
                    Gif_SetReason(sReason, IMG_REASON_BYTES,
                        "GIF: the LZW raster names code %d, which no entry defines",
                        iCode);
                    return(FALSE);
                }

                if (!GIF_EmitCode(stateIo, iCode, sReason))
                {   /* The dictionary, its storage or the raster cursor was refused. */
                    return(FALSE);
                }

                /* THE CODE WIDTH GROWS WHEN THE DICTIONARY FILLS the   */
                /* current width, and stops at twelve bits.  Testing    */
                /* the mask rather than a power of two is stb's form    */
                /* and is the same test: avail has just wrapped to a    */
                /* multiple of the width's capacity.                    */
                if ((iAvail & iCodeMask) == 0 && iAvail <= GIF_LZW_CODE_LIMIT)
                {   /* One more bit per code from here on. */
                    iCodeSize = iCodeSize + 1;
                    iCodeMask = (1 << iCodeSize) - 1;
                }

                /* This code's string is what the next one extends. */
                iOldCode = iCode;
            }
            else
            {   /* A code beyond anything the dictionary defines. */
                Gif_SetReason(sReason, IMG_REASON_BYTES,
                    "GIF: the LZW raster names code %d but only %d codes are defined", iCode,
                    iAvail);
                return(FALSE);
            }
        }
    }
}

/*----------------------------------------------------------------------------*/
/* GIF_TrySkipSubBlockChain:                                                  */
/*                                                                            */
/* Walks to the end of a sub-block chain, discarding what it holds.           */
/*                                                                            */
/* USED FROM TWO PLACES THAT LOOK UNRELATED and are the same problem:         */
/* an extension whose payload we do not care about, and the tail of           */
/* an LZW raster after its end code.  Both are chains of length-              */
/* prefixed chunks and both must leave the reader on the next BLOCK,          */
/* because a reader left mid-chain reads a payload byte as a block            */
/* introducer and refuses a perfectly good file.                              */
/*                                                                            */
/* Arguments:                                                                 */
/*     rdrIo       : Positioned inside the chain.  Advanced past its          */
/*                   terminating zero.  A null pointer is refused.            */
/*     iPendingLen : Bytes still owed by the CURRENT chunk, or zero           */
/*                   when positioned at a length byte.                        */
/*     sReason     : Receives "" or why the chain was refused.                */
/*                                                                            */
/* Returns:                                                                   */
/*     int         : TRUE when the terminating zero was reached.              */
/*----------------------------------------------------------------------------*/

int GIF_TrySkipSubBlockChain(BYTER_strctReader *rdrIo, int iPendingLen, char sReason[])
{
    int iLen;

    /* The reader checked first. */
    if (rdrIo == NULL)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Stays "" unless a refusal below replaces it. */
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    if (iPendingLen > 0)
    {   /* Finish the chunk that was already in progress. */
        if (!BYTER_TrySkip(rdrIo, iPendingLen))
        {   /* The chunk claimed more bytes than the file holds. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF: a sub-block claims %d bytes past the end of the file", iPendingLen);
            return(FALSE);
        }
    }

    for (;;)
    {   /* One chunk per iteration until the zero-length terminator. */
        if (!BYTER_TryReadU8(rdrIo, &iLen))
        {   /* The chain runs off the end of the file. */
            Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file ends inside a sub-block chain");
            return(FALSE);
        }

        if (iLen == 0)
        {   /* The terminator.  The reader now sits on the next block. */
            return(TRUE);
        }

        if (!BYTER_TrySkip(rdrIo, iLen))
        {   /* A chunk claims more bytes than remain. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF: a sub-block claims %d bytes past the end of the file", iLen);
            return(FALSE);
        }
    }
}

/*----------------------------------------------------------------------------*/
/* GIF_TryParseGraphicControl:                                                */
/*                                                                            */
/* Reads a Graphic Control Extension, which is where transparency,            */
/* the frame delay and the disposal method live.                              */
/*                                                                            */
/* IT APPLIES TO THE NEXT FRAME, NOT THIS ONE.  The block sits BEFORE         */
/* the image descriptor it governs, so its effects are recorded in            */
/* the state and consumed when the descriptor arrives.                        */
/*                                                                            */
/* THE TRANSPARENT INDEX IS PUNCHED INTO THE GLOBAL PALETTE'S ALPHA,          */
/* and the PREVIOUS one is restored to opaque first.  A GIF may               */
/* change its transparent index between frames, and a decoder that            */
/* only ever punched holes would accumulate them until most of the            */
/* palette was invisible.  Restoring first is what keeps the palette          */
/* a function of the CURRENT extension rather than of every extension         */
/* so far.                                                                    */
/*                                                                            */
/* THE HOLE LASTS ONE FRAME.  GIF89a scopes this block to the first           */
/* graphic after it, so GIF_TryDecodeNextFrame closes the hole before         */
/* each frame's blocks are read; a later frame with no extension of           */
/* its own draws every index.  stb keeps the index instead.                   */
/*                                                                            */
/* A BLOCK SIZE OTHER THAN FOUR IS SKIPPED, NOT REFUSED, which is             */
/* this decoder's tolerant reading (stb skips such a block too, though not    */
/* the rest of its chain).  The specification fixes                           */
/* the size at four; a writer that disagrees has produced something           */
/* this decoder cannot interpret, and ignoring one extension is a far         */
/* better answer than rejecting the picture.                                  */
/*                                                                            */
/* Arguments:                                                                 */
/*     rdrIo    : Positioned at the extension's block size byte.  A null      */
/*                pointer is refused.                                         */
/*     stateIo  : Receives the flags, delay and transparent index.  A null    */
/*                pointer, a state without a full global palette, or one      */
/*                holding a transparent index past the palette, is refused.   */
/*     sReason  : Receives "" or why the extension was refused.               */
/*                                                                            */
/* Returns:                                                                   */
/*     int      : TRUE when the extension was read or skipped cleanly.        */
/*----------------------------------------------------------------------------*/

int GIF_TryParseGraphicControl(BYTER_strctReader *rdrIo, GIFS_strctDecodeState *stateIo,
    char sReason[])
{
    int iBlockSize;
    int iFlags;
    int iDelay;
    int iIndex;
    int iBase;

    /* The reader, the state and its global palette checked first. */
    if (rdrIo == NULL ||
        stateIo == NULL ||
        stateIo->GIFS_pGlobalPalette == NULL ||
        stateIo->GIFS_iGlobalPaletteLength < GIF_PALETTE_ENTRIES * GIF_PALETTE_STRIDE)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Stays "" unless a refusal below replaces it. */
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    if (!BYTER_TryReadU8(rdrIo, &iBlockSize))
    {   /* Truncated at the block size. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file ends at a graphic control block size");
        return(FALSE);
    }

    if (iBlockSize != 4)
    {   /* Not the shape the specification defines, so it cannot be   */
        /* interpreted.  Skip its payload and carry on.               */
        return(GIF_TrySkipSubBlockChain(rdrIo, iBlockSize, sReason));
    }

    if (!BYTER_TryReadU8(rdrIo, &iFlags))
    {   /* Truncated at the packed field. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file ends inside a graphic control extension");
        return(FALSE);
    }

    if (!BYTER_TryReadU16LE(rdrIo, &iDelay))
    {   /* Truncated at the delay. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file ends at a graphic control delay");
        return(FALSE);
    }

    if (!BYTER_TryReadU8(rdrIo, &iIndex))
    {   /* Truncated at the transparent index. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file ends at a graphic control transparent index");
        return(FALSE);
    }

    /* Kept as read; only the two fields below are ever taken from it. */
    stateIo->GIFS_iExtFlags = iFlags;

    /* THE DISPOSAL METHOD IS THREE BITS IN THE MIDDLE OF THE PACKED     */
    /* BYTE, and reading it as the whole byte -- or forgetting the       */
    /* shift -- yields a number that is occasionally right, which is     */
    /* the worst kind of wrong.  Values 4 to 7 are reserved -- GIF89a    */
    /* lists them as "To be defined" -- and are carried through          */
    /* unchanged rather than rejected: GIF_ApplyPendingDisposal treats   */
    /* anything unrecognised as "leave it alone", which is the safe      */
    /* reading of a value no method is defined for.                      */
    stateIo->GIFS_iDisposal = (iFlags & GIF_FLAG_DISPOSAL) >> GIF_DISPOSAL_SHIFT;

    /* THE DELAY IS IN HUNDREDTHS OF A SECOND ON THE WIRE and this     */
    /* library reports milliseconds, which is what FRM_strctFrameSet   */
    /* declares and what every consumer of an animation wants.         */
    stateIo->GIFS_iDelayMs = iDelay * GIF_DELAY_TO_MS;

    /* A caller's own state could hold a transparent index past the palette. */
    if (stateIo->GIFS_iTransparentIndex >= GIF_PALETTE_ENTRIES)
    {   /* The state's transparent index lies past the palette: refused     */
        /* before it is multiplied into an offset and its alpha restored.   */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: transparent index exceeds the palette");
        return(FALSE);
    }

    if (stateIo->GIFS_iTransparentIndex >= 0)
    {   /* Undo the previous extension's hole before punching a new   */
        /* one, so the palette reflects only what is in force now.    */
        iBase = stateIo->GIFS_iTransparentIndex * GIF_PALETTE_STRIDE;
        stateIo->GIFS_pGlobalPalette[iBase + 3] = (uint8_t)IMG_OPAQUE_8;
    }

    if ((iFlags & GIF_FLAG_TRANSPARENT) != 0)
    {   /* An index is transparent for the frame this extension   */
        /* governs.                                               */
        stateIo->GIFS_iTransparentIndex = iIndex;

        /* And that entry's alpha punched to zero in the global table. */
        iBase = iIndex * GIF_PALETTE_STRIDE;
        stateIo->GIFS_pGlobalPalette[iBase + 3] = 0;
    }
    else
    {   /* The index byte is present but meaningless when the flag is   */
        /* clear, so nothing is transparent.                            */
        stateIo->GIFS_iTransparentIndex = -1;
    }

    /* The extension's payload is followed by its own chain   */
    /* terminator, which has to be consumed like any other.   */
    return(GIF_TrySkipSubBlockChain(rdrIo, 0, sReason));
}

/*----------------------------------------------------------------------------*/
/* GIF_TrySetUpFrameWalk:                                                     */
/*                                                                            */
/* Turns an image descriptor's geometry into the byte-scaled cursor           */
/* the raster decoder walks, and chooses the interlace schedule.              */
/*                                                                            */
/* THE FRAME IS BOUNDS-CHECKED AGAINST THE SCREEN and a frame that            */
/* hangs off the edge is REFUSED rather than clipped.  stb refuses it         */
/* too.  Clipping would need the raster walk to test both axes on             */
/* every pixel, where refusing tests two sums once.                           */
/*                                                                            */
/* A ZERO-WIDTH FRAME IS THE CASE THAT NEEDS SAYING.  The cursor is           */
/* driven straight past the bottom edge so GIF_PutPixel discards              */
/* every character.  With no columns its row-advance test fires after         */
/* every pixel, so the walk would otherwise write one pixel at the            */
/* frame's left edge in each row it visits -- pixels a zero-width             */
/* frame does not have.  A zero-HEIGHT frame needs no such help:              */
/* max_y equals start_y, so the very first test already stops it.             */
/*                                                                            */
/* Arguments:                                                                 */
/*     stateIo  : Receives the cursor, extents and interlace state.  A null   */
/*                pointer is refused, as are negative geometry and a screen   */
/*                past the largest canvas.                                    */
/*     iLeft    : Frame origin from the descriptor, in pixels.                */
/*     iTop     : Frame origin from the descriptor, in pixels.                */
/*     iWidth   : Frame width in pixels.                                      */
/*     iHeight  : Frame height in pixels.                                     */
/*     sReason  : Receives "" or why the geometry was refused.                */
/*                                                                            */
/* Returns:                                                                   */
/*     int      : TRUE when the frame fits the logical screen.                */
/*----------------------------------------------------------------------------*/

int GIF_TrySetUpFrameWalk(GIFS_strctDecodeState *stateIo, int iLeft, int iTop, int iWidth,
    int iHeight, char sReason[])
{
    /* The state and the geometry checked before anything is set. */
    if (stateIo == NULL ||
        stateIo->GIFS_iWidth < 1 ||
        stateIo->GIFS_iHeight < 1 ||
        iLeft < 0 ||
        iTop < 0 ||
        iWidth < 0 ||
        iHeight < 0 ||
        (int64_t)stateIo->GIFS_iWidth * stateIo->GIFS_iHeight > INT_MAX / GIF_CHANNELS)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Stays "" unless the refusal below replaces it. */
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    if (((int64_t)iLeft + iWidth) > stateIo->GIFS_iWidth ||
        ((int64_t)iTop + iHeight) > stateIo->GIFS_iHeight)
    {   /* The frame claims territory outside the canvas. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF: a frame at %d,%d sized %dx%d does not fit a %dx%d logical screen", iLeft,
            iTop, iWidth, iHeight, stateIo->GIFS_iWidth, stateIo->GIFS_iHeight);
        return(FALSE);
    }

    /* Everything in bytes, the state record says why.  The test above   */
    /* keeps these inside the canvas, so none can overflow.              */
    stateIo->GIFS_iLineSize = stateIo->GIFS_iWidth * GIF_CHANNELS;
    stateIo->GIFS_iStartX   = iLeft * GIF_CHANNELS;
    stateIo->GIFS_iStartY   = iTop * stateIo->GIFS_iLineSize;
    stateIo->GIFS_iMaxX     = stateIo->GIFS_iStartX + (iWidth * GIF_CHANNELS);
    stateIo->GIFS_iMaxY     = stateIo->GIFS_iStartY + (iHeight * stateIo->GIFS_iLineSize);
    stateIo->GIFS_iCurX     = stateIo->GIFS_iStartX;
    stateIo->GIFS_iCurY     = stateIo->GIFS_iStartY;

    if (iWidth == 0)
    {   /* No columns, so no pixel can ever be written.  Park the   */
        /* cursor past the bottom edge, which is the one test       */
        /* GIF_PutPixel makes before doing anything.                */
        stateIo->GIFS_iCurY = stateIo->GIFS_iMaxY;
    }

    if ((stateIo->GIFS_iLocalFlags & GIF_FLAG_INTERLACED) != 0)
    {   /* Four passes: start eight rows apart with three passes to   */
        /* follow.                                                    */
        stateIo->GIFS_iStep  = Gif_Signed32(8u * (uint32_t)stateIo->GIFS_iLineSize);
        stateIo->GIFS_iParse = 3;
    }
    else
    {   /* One pass, one row at a time. */
        stateIo->GIFS_iStep  = stateIo->GIFS_iLineSize;
        stateIo->GIFS_iParse = 0;
    }

    /* The cursor is at the frame's top-left and the schedule is set. */
    return(TRUE);
}

/*-----------------------------------------------------------------------------*/
/* GIF_FillFirstFrameBackground:                                               */
/*                                                                             */
/* Paints the background color into every pixel the FIRST frame did            */
/* not draw.                                                                   */
/*                                                                             */
/* ONLY THE FIRST FRAME, AND ONLY WHEN THE BACKGROUND INDEX IS                 */
/* NON-ZERO.  Both conditions are stb's.  After the first frame the            */
/* undrawn pixels belong to whatever was there before, which is the            */
/* whole point of an animation; and index zero is left transparent,            */
/* though GIF89a gives it no such meaning.                                     */
/*                                                                             */
/* AN IGNORED INDEX IS ALREADY ZERO HERE: GIF89a ignores it without            */
/* a global table; this decoder also ignores an out-of-range value.            */
/* The descriptor's read leaves the state's index at zero, so no empty         */
/* entry is painted as black.                                                  */
/*                                                                             */
/* THIS IS WHERE DEVIATION 2 LIVES.  stb copies the palette entry              */
/* into the canvas with no channel swap while its per-pixel path               */
/* swaps -- so upstream, the background comes out with red and blue            */
/* exchanged.  Because this file stores the palette RGBA to begin              */
/* with, both paths are the same copy and the two agree.                       */
/*                                                                             */
/* THE ENTRY IS FORCED OPAQUE FIRST, matching stb.  The background             */
/* index may also be the transparent index, in which case the                  */
/* extension punched its alpha to zero -- and a transparent                    */
/* background would leave the undrawn area showing nothing, which is           */
/* what the canvas already holds and would make this whole pass a              */
/* no-op.                                                                      */
/*                                                                             */
/* Arguments:                                                                  */
/*     stateIo  : Supplies the canvas, the history and the palette.  A null    */
/*                pointer is refused.                                          */
/*                                                                             */
/* Returns:                                                                    */
/*     int      : TRUE when the undrawn pixels were painted, or there was      */
/*                nothing to paint; FALSE when the state is null, its index    */
/*                is past the palette, or its palette or canvas is short.      */
/*-----------------------------------------------------------------------------*/

int GIF_FillFirstFrameBackground(GIFS_strctDecodeState *stateIo)
{
    int iPixels;
    int iBase;
    int iOut;
    int i;

    /* The state checked first. */
    if (stateIo == NULL)
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    if (stateIo->GIFS_iBackgroundIndex <= 0)
    {   /* Nothing to paint: stb's rule for index zero, in the header. */
        return(TRUE);
    }

    /* A caller's own state could hold an index past the 256 entries. */
    if (stateIo->GIFS_iBackgroundIndex >= GIF_PALETTE_ENTRIES)
    {   /* Checked before the index is multiplied into an offset. */
        return(FALSE);
    }

    /* Where the background's entry sits in the palette. */
    iBase = stateIo->GIFS_iBackgroundIndex * GIF_PALETTE_STRIDE;

    /* The state must hold the palette entry and the whole canvas; a   */
    /* caller's own state might not.                                   */
    if (stateIo->GIFS_pGlobalPalette == NULL ||
        stateIo->GIFS_iGlobalPaletteLength < GIF_PALETTE_STRIDE ||
        iBase > stateIo->GIFS_iGlobalPaletteLength - GIF_PALETTE_STRIDE ||
        stateIo->GIFS_pOut == NULL || stateIo->GIFS_pHistory == NULL ||
        stateIo->GIFS_iWidth < 1 || stateIo->GIFS_iHeight < 1 ||
        (int64_t)stateIo->GIFS_iWidth * stateIo->GIFS_iHeight > stateIo->GIFS_iHistoryLength ||
        (int64_t)stateIo->GIFS_iWidth * stateIo->GIFS_iHeight > stateIo->GIFS_iOutLength / GIF_CHANNELS)
    {   /* An entry or a canvas the state does not hold: refused before   */
        /* the forced alpha or any background pixel is written.           */
        return(FALSE);
    }

    /* Undo any transparency on this entry; the background is a   */
    /* color, not a hole.                                         */
    stateIo->GIFS_pGlobalPalette[iBase + 3] = (uint8_t)IMG_OPAQUE_8;

    /* The whole canvas: history is indexed in pixels. */
    iPixels = stateIo->GIFS_iWidth * stateIo->GIFS_iHeight;

    for (i = 0; i < iPixels; i++)
    {   /* One canvas pixel per iteration. */
        if (stateIo->GIFS_pHistory[i] == 0)
        {   /* The frame never claimed this pixel, so the background   */
            /* shows through.                                          */
            iOut = i * GIF_CHANNELS;

            /* The background entry's four bytes, copied straight in. */
            stateIo->GIFS_pOut[iOut]     = stateIo->GIFS_pGlobalPalette[iBase];
            stateIo->GIFS_pOut[iOut + 1] = stateIo->GIFS_pGlobalPalette[iBase + 1];
            stateIo->GIFS_pOut[iOut + 2] = stateIo->GIFS_pGlobalPalette[iBase + 2];
            stateIo->GIFS_pOut[iOut + 3] = stateIo->GIFS_pGlobalPalette[iBase + 3];
        }
    }

    /* Every pixel the first frame left undrawn now holds the background. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryDecodeNextFrame:                                                    */
/*                                                                            */
/* Walks blocks until ONE image descriptor has been decoded onto the          */
/* canvas, or the stream ends.  Called once for a still image and             */
/* repeatedly for an animation.                                               */
/*                                                                            */
/* THE BLOCK WALK IS A LOOP RATHER THAN A LOOKUP because any number           */
/* of extensions may precede a frame and their order is not fixed.            */
/* A decoder that expected the descriptor immediately would refuse a          */
/* file with a Graphic Control Extension before its image.                    */
/*                                                                            */
/* THE PREVIOUS FRAME'S DISPOSAL IS CARRIED OUT HERE, AT THE TOP, and         */
/* that is the ordering the whole animation model turns on.  A                */
/* Graphic Control Extension says what to do with the frame it                */
/* introduces ONCE THAT FRAME HAS BEEN SHOWN -- so a frame is emitted         */
/* whole, and its disposal is remembered and performed when the next          */
/* frame arrives.  Doing it at the end of a frame instead would erase         */
/* the frame before the caller ever received it.                              */
/*                                                                            */
/* Arguments:                                                                 */
/*     rdrIo         : Positioned after the header, or after the              */
/*                     previous frame.  A null pointer is refused.            */
/*     stateIo       : Supplies and receives the whole decode state.  A       */
/*                     null pointer, or one whose palette, canvas or pending  */
/*                     rectangle does not hold what it is asked for, is       */
/*                     refused.                                               */
/*     bFirstFrame   : TRUE only for the first frame of the stream.           */
/*                     Controls the background fill, which applies            */
/*                     once and never again.                                  */
/*     pbEndedOut    : Receives TRUE when the trailer was reached             */
/*                     before another frame -- for an animation that          */
/*                     is the normal way the stream finishes.  A null         */
/*                     pointer is refused.                                    */
/*     sReason       : Receives "" or why the stream was refused.             */
/*                                                                            */
/* Returns:                                                                   */
/*     int           : TRUE when a frame was decoded, or when the             */
/*                     stream ended cleanly with none left.                   */
/*----------------------------------------------------------------------------*/

int GIF_TryDecodeNextFrame(BYTER_strctReader *rdrIo, GIFS_strctDecodeState *stateIo,
    int bFirstFrame, int *pbEndedOut, char sReason[])
{
    int iTag;
    int iLabel;
    int iLeft;
    int iTop;
    int iWidth;
    int iHeight;
    int iFlags;
    int iEntries;
    int iBase;

    /* The reader, the state and its global palette checked first. */
    if (rdrIo == NULL ||
        stateIo == NULL ||
        stateIo->GIFS_pGlobalPalette == NULL ||
        stateIo->GIFS_iGlobalPaletteLength < GIF_PALETTE_ENTRIES * GIF_PALETTE_STRIDE)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* And the ended flag's pointer, before it is written. */
    if (pbEndedOut == NULL)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Not ended, and no reason, until something below says otherwise. */
    (*pbEndedOut) = FALSE;
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    /* THE PREVIOUS FRAME'S DISPOSAL, CARRIED OUT NOW.  On the first   */
    /* frame there is nothing pending and this does nothing.           */
    if (!GIF_ApplyPendingDisposal(stateIo))
    {   /* The pending rectangle, or a buffer it needs, does not fit the   */
        /* canvas -- possible only in a caller's own state: refused.       */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid pending disposal storage");
        return(FALSE);
    }

    /* A FRAME INHERITS NOTHING FROM THE ONE BEFORE IT.  These are set   */
    /* by a Graphic Control Extension, and a frame that carries none     */
    /* must get the defaults rather than whatever the last extension     */
    /* happened to say -- otherwise one frame's delay, disposal or       */
    /* transparent index silently governs every frame after it.          */
    /* GIF89a scopes the extension to "the first graphic rendering       */
    /* block to follow"; stb keeps the index for later frames, this      */
    /* file does not.                                                    */
    stateIo->GIFS_iDelayMs  = 0;
    stateIo->GIFS_iDisposal = GIF_DISPOSE_UNSPECIFIED;

    /* A caller's own state could hold a transparent index past the palette. */
    if (stateIo->GIFS_iTransparentIndex >= GIF_PALETTE_ENTRIES)
    {   /* The state's transparent index lies past the palette: refused     */
        /* before it is multiplied into an offset and its alpha restored.   */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: transparent index exceeds the palette");
        return(FALSE);
    }

    if (stateIo->GIFS_iTransparentIndex >= 0)
    {   /* The last frame's hole is closed: its global palette entry   */
        /* opaque again, and nothing transparent until this frame's    */
        /* own extension, read in the loop below, says so.  A local    */
        /* table is rebuilt for its frame and needs no undoing.        */
        iBase = stateIo->GIFS_iTransparentIndex * GIF_PALETTE_STRIDE;
        stateIo->GIFS_pGlobalPalette[iBase + 3] = (uint8_t)IMG_OPAQUE_8;
        stateIo->GIFS_iTransparentIndex = -1;
    }

    for (;;)
    {   /* One block per iteration until a frame or the trailer. */
        if (!BYTER_TryReadU8(rdrIo, &iTag))
        {   /* The file ended without a trailer.  Refused rather than   */
            /* treated as an end, because a truncated GIF and a         */
            /* complete one are worth telling apart.                    */
            Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file ends without a trailer block");
            return(FALSE);
        }

        if (iTag == GIF_BLOCK_IMAGE)
        {   /* An image descriptor: this is the frame we came for. */
            if (!BYTER_TryReadU16LE(rdrIo, &iLeft) ||
                !BYTER_TryReadU16LE(rdrIo, &iTop) ||
                !BYTER_TryReadU16LE(rdrIo, &iWidth) ||
                !BYTER_TryReadU16LE(rdrIo, &iHeight) ||
                !BYTER_TryReadU8(rdrIo, &iFlags))
            {   /* Truncated inside the descriptor. */
                Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file ends inside an image descriptor");
                return(FALSE);
            }

            /* The frame walk reads the interlace bit from here. */
            stateIo->GIFS_iLocalFlags = iFlags;

            if (!GIF_TrySetUpFrameWalk(stateIo, iLeft, iTop, iWidth, iHeight,
                sReason))
            {   /* The frame geometry or the canvas bounds were refused. */
                return(FALSE);
            }

            if ((iFlags & GIF_FLAG_COLOR_TABLE) != 0)
            {   /* A LOCAL TABLE OVERRIDES THE GLOBAL ONE for this     */
                /* frame only, and it is read with the transparent     */
                /* index applied directly, because the local palette   */
                /* is rebuilt each time, as far as its size reaches.   */
                iEntries = 2 << (iFlags & GIF_FLAG_TABLE_SIZE);

                if (!GIF_TryParseColorTable(rdrIo, IMG_Bytes(stateIo->GIFS_pLocalPalette, stateIo->GIFS_iLocalPaletteLength), iEntries,
                    stateIo->GIFS_iTransparentIndex, sReason))
                {   /* The local table was cut short, or its palette's extent was refused. */
                    return(FALSE);
                }

                /* GIF_PutPixel draws from whichever this points at. */
                stateIo->GIFS_pColorTable = stateIo->GIFS_pLocalPalette;
                stateIo->GIFS_iColorTableLength = stateIo->GIFS_iLocalPaletteLength;
            }
            else if ((stateIo->GIFS_iFlags & GIF_FLAG_COLOR_TABLE) != 0)
            {   /* No local table, so the global one applies. */
                stateIo->GIFS_pColorTable = stateIo->GIFS_pGlobalPalette;
                stateIo->GIFS_iColorTableLength = stateIo->GIFS_iGlobalPaletteLength;
            }
            else
            {   /* NEITHER TABLE EXISTS: any palette chosen here              */
                /* would be invented color. Refuse and say so. GIF89a         */
                /* section 11 permits a retained or decoder-selected table;   */
                /* this codec supplies neither.                               */
                Gif_SetReason(sReason, IMG_REASON_BYTES,
                    "GIF: the frame has no local color table and the file has no global one");
                return(FALSE);
            }

            /* DISPOSAL 3 NEEDS ITS SNAPSHOT TAKEN BEFORE THE RASTER     */
            /* RUNS, which is the only place it can be taken -- the      */
            /* method means "put back what was here before this frame    */
            /* drew", and once the frame has drawn, that is gone.        */
            /* Only the frame's own rectangle is ever restored, but      */
            /* the whole screen is copied, as the simpler copy.  The     */
            /* screen's extent (width x height x 4), not the canvas      */
            /* array's length, is what is measured and copied: a         */
            /* caller's picture may be longer than the screen, and the   */
            /* restore it attaches need only cover the screen, as        */
            /* GIF_TryDecodeInto takes it.                               */
            if (stateIo->GIFS_iDisposal == GIF_DISPOSE_PREVIOUS)
            {   /* This frame will be undone when the next arrives. */
                if (stateIo->GIFS_pRestore == NULL)
                {   /* The first frame to need a snapshot: the buffer is    */
                    /* made now, never for a file with no such frame, and   */
                    /* a lack of memory is a refusal, as the canvas's is.   */
                    /* One screen-sized buffer, kept for the file.          */
                    if (!Gif_AllocateByteVector(&stateIo->GIFS_pRestore,
                        &stateIo->GIFS_iRestoreLength,
                        &stateIo->GIFS_bOwnRestore,
                        stateIo->GIFS_iWidth * stateIo->GIFS_iHeight * GIF_CHANNELS, 1))
                    {   /* Not enough memory for the snapshot: refused. */
                        Gif_SetReason(sReason, IMG_REASON_BYTES,
                            "GIF: a frame that restores the previous image needs more memory than is available");
                        return(FALSE);
                    }
                }

                /* The screen as it stands before this frame draws. */
                if (stateIo->GIFS_pOut == NULL ||
                    (int64_t)stateIo->GIFS_iWidth * stateIo->GIFS_iHeight * GIF_CHANNELS > stateIo->GIFS_iOutLength ||
                    (int64_t)stateIo->GIFS_iWidth * stateIo->GIFS_iHeight * GIF_CHANNELS > stateIo->GIFS_iRestoreLength)
                {   /* No canvas, or a canvas or snapshot buffer -- the      */
                    /* caller's, when attached -- shorter than the screen:   */
                    /* refused.                                              */
                    Gif_SetReason(sReason, IMG_REASON_BYTES,
                        "GIF: restore storage is shorter than the canvas");
                    return(FALSE);
                }

                /* Both buffers hold the whole screen, as tested above. */
                memmove(stateIo->GIFS_pRestore, stateIo->GIFS_pOut,
                    (size_t)stateIo->GIFS_iWidth * (size_t)stateIo->GIFS_iHeight * GIF_CHANNELS);
            }

            if (!GIF_TryDecodeLzwRaster(rdrIo, stateIo, sReason))
            {   /* The raster data, the dictionary, its storage or the cursor was refused. */
                return(FALSE);
            }

            if (bFirstFrame)
            {   /* THE BACKGROUND FILL HAPPENS ONCE, EVER.  After the   */
                /* first frame, undrawn pixels belong to whatever was   */
                /* on the canvas already, which is the entire point     */
                /* of an animation.                                     */
                if (!GIF_FillFirstFrameBackground(stateIo))
                {   /* The state's canvas or palette is short, or its     */
                    /* background index lies past the palette: refused.   */
                    Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid first-frame background storage");
                    return(FALSE);
                }
            }

            /* REMEMBER WHAT TO UNDO, AND WHERE.  The rectangle is     */
            /* this frame's own bounds, which is what the              */
            /* specification says disposal applies to -- "the area     */
            /* used by the graphic".  stb uses the pixels the raster   */
            /* actually visited instead; the two agree on any frame    */
            /* whose raster fills its rectangle, which is every        */
            /* well-formed one, and the specification is the better    */
            /* authority where they part.                              */
            stateIo->GIFS_iPendingDisposal = stateIo->GIFS_iDisposal;
            stateIo->GIFS_iPendingX        = iLeft;
            stateIo->GIFS_iPendingY        = iTop;
            stateIo->GIFS_iPendingW        = iWidth;
            stateIo->GIFS_iPendingH        = iHeight;

            /* One frame is composited onto the canvas. */
            return(TRUE);
        }

        if (iTag == GIF_BLOCK_EXTENSION)
        {   /* An extension.  The next byte says which. */
            if (!BYTER_TryReadU8(rdrIo, &iLabel))
            {   /* Truncated at the extension label. */
                Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file ends at an extension label");
                return(FALSE);
            }

            if (iLabel == GIF_EXT_GRAPHIC_CONTROL)
            {   /* Frame control: transparency, delay and disposal. */
                if (!GIF_TryParseGraphicControl(rdrIo, stateIo, sReason))
                {   /* Truncated inside it. */
                    return(FALSE);
                }
            }
            else if (iLabel == GIF_EXT_APPLICATION)
            {   /* Application data; recognized NETSCAPE2.0 supplies the loop count. */
                if (!GIF_TryParseApplicationExtension(rdrIo, stateIo, sReason))
                {   /* The application payload was refused, or its copy failed. */
                    return(FALSE);
                }
            }
            else
            {   /* Comment, plain text or another extension: none is     */
                /* drawn here, so the payload is walked and discarded.   */
                if (!GIF_TrySkipSubBlockChain(rdrIo, 0, sReason))
                {   /* Truncated inside the payload. */
                    return(FALSE);
                }

                if (iLabel == GIF_EXT_PLAIN_TEXT)
                {   /* Plain text IS a graphic rendering block, so   */
                    /* a Graphic Control Extension before it was     */
                    /* its own and ends with it, GIF89a scoping      */
                    /* one to the first such block to follow: the    */
                    /* defaults return, as at entry, and the         */
                    /* transparent index closes, so an image after   */
                    /* the text does not take the text's.            */
                    stateIo->GIFS_iDelayMs  = 0;
                    stateIo->GIFS_iDisposal = GIF_DISPOSE_UNSPECIFIED;

                    if (stateIo->GIFS_iTransparentIndex >= 0)
                    {   /* The text's hole closed: its entry opaque again. */
                        iBase = stateIo->GIFS_iTransparentIndex * GIF_PALETTE_STRIDE;
                        stateIo->GIFS_pGlobalPalette[iBase + 3] = (uint8_t)IMG_OPAQUE_8;
                        stateIo->GIFS_iTransparentIndex = -1;
                    }
                }
            }

            /* The extension is consumed; on to the next block. */
            continue;
        }

        if (iTag == GIF_BLOCK_TRAILER)
        {   /* The stream ended before any image descriptor.  Legal,   */
            /* and the caller decides what to make of it.              */
            (*pbEndedOut) = TRUE;

            /* Nothing was decoded, but nothing was wrong either. */
            return(TRUE);
        }

        /* AN UNKNOWN INTRODUCER IS FATAL, and it has to be: block   */
        /* lengths in a GIF are carried inside the blocks, so a      */
        /* reader that does not recognise one has no way to find     */
        /* where it ends and cannot skip it.  Guessing would         */
        /* desynchronise the whole rest of the file.                 */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: 0x%02X is not a known block introducer",
            (unsigned int)(iTag));
        return(FALSE);
    }
}

/*-----------------------------------------------------------------------------*/
/* GIF_ApplyPendingDisposal:                                                   */
/*                                                                             */
/* Carries out the PREVIOUS frame's disposal method, over the                  */
/* previous frame's own rectangle.                                             */
/*                                                                             */
/* THIS IS DEVIATION 3, AND IT IS WRITTEN FROM THE SPECIFICATION               */
/* RATHER THAN TRANSCRIBED; the file header says why stb's is not              */
/* followed.                                                                   */
/*                                                                             */
/* SO THE MODEL HERE IS THE SPECIFICATION'S, WHICH IS ALSO SIMPLER.            */
/* "Restore to previous" does not mean "the frame from two back" at            */
/* all -- it means the canvas as it stood BEFORE THE CURRENT FRAME             */
/* DREW, which is a snapshot taken at that moment and needs no                 */
/* history of frames.  GIF_TryDecodeNextFrame takes it.                        */
/*                                                                             */
/* "RESTORE TO BACKGROUND" CLEARS TO TRANSPARENT, and that is a                */
/* deliberate departure from the specification's words, "must be               */
/* restored to the background color".  stb restores the canvas as it           */
/* stood before the frame instead.  A reader's decode of an animation          */
/* using all four methods returned alpha 0 across a disposed region            */
/* (as found; not re-run here), and following the literal wording              */
/* would flash a solid color through a transparent animation.                  */
/*                                                                             */
/* AN UNRECOGNISED METHOD LEAVES THE CANVAS ALONE.  Values 4 to 7 are          */
/* reserved and no file should use one, but "do nothing" is the only           */
/* safe guess: it degrades to disposal 1, which is what a decoder              */
/* that ignored disposal entirely would do, and cannot erase                   */
/* anything.                                                                   */
/*                                                                             */
/* Arguments:                                                                  */
/*     stateIo  : Supplies the pending method and rectangle, and the           */
/*                canvas to act on.  The pending state is cleared.  A null     */
/*                pointer is refused.                                          */
/*                                                                             */
/* Returns:                                                                    */
/*     int      : TRUE when the disposal was carried out, or nothing was       */
/*                pending; FALSE when the state is null or the rectangle or a  */
/*                buffer it needs does not fit the canvas.                     */
/*-----------------------------------------------------------------------------*/

int GIF_ApplyPendingDisposal(GIFS_strctDecodeState *stateIo)
{
    int iRowStart;
    int iCount;
    int x;
    int y;

    /* The state checked first. */
    if (stateIo == NULL)
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    if (stateIo->GIFS_iPendingW <= 0 || stateIo->GIFS_iPendingH <= 0)
    {   /* Nothing pending: this is the first frame, or the previous   */
        /* one claimed no area.                                        */
        return(TRUE);
    }

    if (stateIo->GIFS_iPendingDisposal != GIF_DISPOSE_BACKGROUND &&
        stateIo->GIFS_iPendingDisposal != GIF_DISPOSE_PREVIOUS)
    {   /* Methods 0 and 1 both mean "leave it", and so does anything   */
        /* reserved.  The frame stays on the canvas.                    */
        stateIo->GIFS_iPendingW = 0;
        stateIo->GIFS_iPendingH = 0;
        return(TRUE);
    }

    /* Validate the complete pending rectangle before changing any row. */
    if (stateIo->GIFS_iWidth < 1 || stateIo->GIFS_iHeight < 1 ||
        stateIo->GIFS_iPendingX < 0 || stateIo->GIFS_iPendingY < 0 ||
        (int64_t)stateIo->GIFS_iPendingX + stateIo->GIFS_iPendingW > stateIo->GIFS_iWidth ||
        (int64_t)stateIo->GIFS_iPendingY + stateIo->GIFS_iPendingH > stateIo->GIFS_iHeight ||
        stateIo->GIFS_pOut == NULL ||
        (int64_t)stateIo->GIFS_iWidth * stateIo->GIFS_iHeight > stateIo->GIFS_iOutLength / GIF_CHANNELS ||
        (stateIo->GIFS_iPendingDisposal == GIF_DISPOSE_PREVIOUS &&
        (stateIo->GIFS_pRestore == NULL ||
        (int64_t)stateIo->GIFS_iWidth * stateIo->GIFS_iHeight * GIF_CHANNELS > stateIo->GIFS_iRestoreLength)))
    {   /* A rectangle or a buffer the state does not hold -- the     */
        /* restore measured by the screen's extent, as the snapshot   */
        /* is: refused.                                               */
        return(FALSE);
    }

    /* Apply one saved frame rectangle. */
    for (y = 0; y < stateIo->GIFS_iPendingH; y++)
    {   /* One row of the previous frame's rectangle per iteration. */
        iRowStart = (((stateIo->GIFS_iPendingY + y) * stateIo->GIFS_iWidth) +
            stateIo->GIFS_iPendingX) * GIF_CHANNELS;
        iCount    = stateIo->GIFS_iPendingW * GIF_CHANNELS;

        if (stateIo->GIFS_iPendingDisposal == GIF_DISPOSE_PREVIOUS)
        {   /* Put the row back exactly as the snapshot has it. */
            memmove(stateIo->GIFS_pOut + iRowStart,
                stateIo->GIFS_pRestore + iRowStart, (size_t)iCount);
        }
        else
        {   /* Clear the row to nothing.  Every sample is zeroed, not    */
            /* only alpha, so the cleared area holds exactly the zeros   */
            /* the canvas started with: a reader that honours alpha      */
            /* sees no difference, and one that reads the color bytes    */
            /* alone sees the same black as in a pixel no frame drew,    */
            /* never a stale color.                                      */
            for (x = 0; x < iCount; x++)
            {   /* One sample per iteration. */
                stateIo->GIFS_pOut[iRowStart + x] = 0;
            }
        }
    }

    /* Consumed.  Clearing the rectangle is what makes this idempotent   */
    /* if it were ever called twice.                                     */
    stateIo->GIFS_iPendingW = 0;
    stateIo->GIFS_iPendingH = 0;

    /* The pending disposal carried out and consumed. */
    return(TRUE);
}

/*------------------------------------------------------------------------------*/
/* GIF_TryParseApplicationExtension:                                            */
/*                                                                              */
/* Reads an application extension, and takes the loop count out of it           */
/* when it is NETSCAPE2.0.                                                      */
/*                                                                              */
/* THE LOOP COUNT IS NOT IN THE SPECIFICATION AT ALL.  GIF89a defines           */
/* the application extension as an escape hatch and says nothing                */
/* about looping; NETSCAPE2.0 is a convention from Netscape Navigator           */
/* 2.0, and is the loop-count convention this decoder recognizes.  A GIF        */
/* with no such block plays once.                                               */
/*                                                                              */
/* ZERO MEANS FOREVER, which is why GIFS_bHasLoopCount exists beside            */
/* the count: a file with no extension and a file asking to loop                */
/* endlessly both leave it at zero.  Any other count is taken as the            */
/* number of PLAYS, the meaning FRM_strctFrameSet gives its loop count and      */
/* the one GIF_WriteLoopExtension writes, so a file this library writes         */
/* reads back to the count it was given.  Whether other readers play it         */
/* that many times or one more is not established.                              */
/*                                                                              */
/* Arguments:                                                                   */
/*     rdrIo    : Positioned at the extension's block size byte.  A null        */
/*                pointer is refused.                                           */
/*     stateIo  : Receives the loop count when one is found.  A null pointer    */
/*                is refused.                                                   */
/*     sReason  : Receives "" or why the extension was refused.                 */
/*                                                                              */
/* Returns:                                                                     */
/*     int      : TRUE when the extension was read or skipped cleanly.          */
/*------------------------------------------------------------------------------*/

int GIF_TryParseApplicationExtension(BYTER_strctReader *rdrIo, GIFS_strctDecodeState *stateIo,
    char sReason[])
{
    uint8_t *pId;
    char sId[GIF_APP_ID_LENGTH + 1];
    int iBlockSize;
    int iSubSize;
    int iKind;
    int iLow;
    int iHigh;
    int i;

    /* The reader and the state checked first. */
    if (rdrIo == NULL || stateIo == NULL)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Stays "" unless a refusal below replaces it. */
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    if (!BYTER_TryReadU8(rdrIo, &iBlockSize))
    {   /* Truncated at the block size. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file ends at an application extension block size");
        return(FALSE);
    }

    if (iBlockSize != GIF_APP_ID_LENGTH)
    {   /* Not the eleven-byte identifier the convention uses, so it   */
        /* cannot be one we know.  Skip its payload and carry on.      */
        return(GIF_TrySkipSubBlockChain(rdrIo, iBlockSize, sReason));
    }

    if (!BYTER_TryReadBytes(rdrIo, GIF_APP_ID_LENGTH, &pId))
    {   /* A short identifier or an allocation failure prevented the copy.     */
        /* A failed copy can mean no memory while the source span is intact.   */
        if (BYTER_Remaining(rdrIo) >= GIF_APP_ID_LENGTH)
        {   /* The reader leaves its cursor unchanged when allocation fails. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF: not enough memory to copy the application identifier");
        }
        else
        {   /* Fewer than eleven bytes left: the file is truncated. */
            Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file ends inside an application identifier");
        }
        return(FALSE);
    }

    /* The eleven identifier bytes, copied as they are into a local array   */
    /* for the comparison below.  A malformed file may fill them with       */
    /* anything at all, and every byte value is kept: the comparison is     */
    /* of raw bytes (memcmp), never of text, so no value is lost or         */
    /* taken as an early end.                                               */
    sId[0] = '\0';

    for (i = 0; i < GIF_APP_ID_LENGTH; i++)
    {   /* One byte per iteration. */
        memcpy(sId + i, pId + i, 1);
    }

    /* The local array terminated, and the reader's copy, no longer needed,   */
    /* freed.                                                                 */
    sId[GIF_APP_ID_LENGTH] = '\0';
    free(pId);

    if (memcmp(sId, GIF_APP_NETSCAPE, GIF_APP_ID_LENGTH) != 0)
    {   /* Some other application's data.  Skipping it is correct --   */
        /* the block exists precisely so unknown extensions can be     */
        /* ignored safely.                                             */
        return(GIF_TrySkipSubBlockChain(rdrIo, 0, sReason));
    }

    /* NETSCAPE2.0's payload is one sub-block of three bytes: a kind   */
    /* byte of 1, then the count little-endian.                        */
    if (!BYTER_TryReadU8(rdrIo, &iSubSize))
    {   /* Truncated at the payload's length. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file ends inside a NETSCAPE extension");
        return(FALSE);
    }

    if (iSubSize == 3)
    {   /* The shape the convention defines. */
        if (!BYTER_TryReadU8(rdrIo, &iKind) ||
            !BYTER_TryReadU8(rdrIo, &iLow) ||
            !BYTER_TryReadU8(rdrIo, &iHigh))
        {   /* Truncated inside the payload. */
            Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file ends inside a NETSCAPE loop count");
            return(FALSE);
        }

        if (iKind == GIF_NETSCAPE_LOOP)
        {   /* A loop count, little-endian like every other multi-   */
            /* byte field in the format.                             */
            stateIo->GIFS_iLoopCount    = iLow | (iHigh << 8);
            stateIo->GIFS_bHasLoopCount = TRUE;
        }

        /* Whatever the kind byte said, the chain still has to be   */
        /* walked to its terminator.                                */
        return(GIF_TrySkipSubBlockChain(rdrIo, 0, sReason));
    }

    /* An unexpected payload size: skip what it declared and then the   */
    /* rest of the chain.                                               */
    return(GIF_TrySkipSubBlockChain(rdrIo, iSubSize, sReason));
}

/*-----------------------------------------------------------------------------*/
/* GIF_TryBuildImage:                                                          */
/*                                                                             */
/* Wraps the finished canvas in an IMG_strctBuffer.                            */
/*                                                                             */
/* THE RESULT IS ALWAYS FOUR CHANNELS, and that is a decision rather           */
/* than an accident.  Every other codec here returns a channel count the       */
/* FILE's own fields decide -- PNG's color type and transparency chunk,        */
/* JPEG's components -- mapped onto the buffer's shapes.  GIF has no such      */
/* field: it has a CANVAS that a frame need not fill, so pixels outside the    */
/* frame belong to no palette entry, and this decoder leaves them              */
/* transparent unless the first frame's background fill paints them.  Alpha    */
/* is therefore intrinsic to GIF's model here and not an optional extra, and   */
/* a decoder returning three channels would have to invent a color for those   */
/* pixels.  stb reaches the same answer by the same route.                     */
/*                                                                             */
/* A CALLER WANTING RGB USES IMG_TryConvertChannels, which exists for          */
/* exactly this.                                                               */
/*                                                                             */
/* NOTHING IN THIS LIBRARY CALLS THIS.  The two decodes draw straight into     */
/* the caller's storage -- GIF_TryDecodeInto's canvas IS the caller's picture, */
/* and GIF_TryDecodeFramesInto copies each finished frame into the caller's    */
/* own picture -- so neither wraps a canvas any more.  It stays public for a   */
/* caller that drives the frame walk (GIF_TryDecodeNextFrame) itself.          */
/*                                                                             */
/* WHETHER THE CANVAS IS COPIED IS THE CALLER'S CHOICE.  TRUE takes the        */
/* image's own copy, freed with it.  FALSE makes a view of the state's live    */
/* canvas: the image does not free its samples, the caller keeps the state     */
/* alive, and any further frame it decodes draws over them.                    */
/*                                                                             */
/* AN ANIMATION MUST COPY, and getting that wrong is a bug with a              */
/* very recognisable shape: every frame of the returned set would be           */
/* the same array, so the whole animation would show the LAST frame            */
/* N times over.  It would pass any check of frame count, geometry or          */
/* delay, and only a comparison of the pixels between two frames               */
/* would notice.                                                               */
/*                                                                             */
/* Arguments:                                                                  */
/*     stateIn  : The finished decode state.  A null pointer, or a state       */
/*                with no canvas, is refused.                                  */
/*     bCopy    : TRUE takes the image's own copy; FALSE returns a view of     */
/*                the live canvas.                                             */
/*     ppImgOut : Receives the image, or null on failure.  A null pointer is   */
/*                refused.                                                     */
/*     sReason  : Receives "" or why the buffer was refused.                   */
/*                                                                             */
/* Returns:                                                                    */
/*     int      : TRUE when a valid buffer was produced.                       */
/*-----------------------------------------------------------------------------*/

int GIF_TryBuildImage(const GIFS_strctDecodeState *stateIn, int bCopy,
    IMG_strctBuffer **ppImgOut, char sReason[])
{
    IMG_strctBuffer *img;
    uint8_t *pSamples;

    /* The state and its canvas checked first. */
    if (stateIn == NULL || stateIn->GIFS_pOut == NULL || stateIn->GIFS_iOutLength < 0)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* And the output pointer, before it is written. */
    if (ppImgOut == NULL)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Nothing made yet, and nothing handed out until the image validates. */
    pSamples = NULL;
    img = NULL;

    /* Fail closed: no image unless validation passes. */
    (*ppImgOut) = NULL;
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    if (bCopy)
    {   /* An animation frame: the canvas keeps being drawn on, so   */
        /* this frame needs its own copy of it.                      */
        pSamples = Gif_Allocate(stateIn->GIFS_iOutLength, sizeof(*pSamples));

        if (pSamples == NULL)
        {   /* No memory for the frame's own copy: refused. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF: no memory for a %d-byte frame copy", stateIn->GIFS_iOutLength);
            return(FALSE);
        }

        /* Preserve the full live canvas, including its transparent samples. */
        memmove(pSamples, stateIn->GIFS_pOut, (size_t)stateIn->GIFS_iOutLength);
    }
    else
    {   /* A view of the live canvas; the state keeps it, and frees it. */
        pSamples = stateIn->GIFS_pOut;
    }

    /* Filled by hand rather than through IMG_TryAllocate, which     */
    /* would allocate the samples this already has; the validation   */
    /* below stands in for that function's checks.                   */
    img = malloc(sizeof(*img));

    if (img == NULL)
    {   /* No memory for the image record: refused.  Only a copied canvas   */
        /* is this function's to free; a viewed one is the state's.         */
        if (bCopy)
        {   /* The copy made above, held by nothing else, is freed. */
            free(pSamples);
        }

        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: not enough memory for an image record");
        return(FALSE);
    }

    /* The record cleared, then marked to be freed with its image, and to   */
    /* free its samples only when they are the copy made above.             */
    IMG_Init(img);
    img->IMG_bOwnsRecord = TRUE;
    img->IMG_iSamples8Length = stateIn->GIFS_iOutLength;
    img->IMG_bOwnsSamples8 = bCopy;

    /* The picture's shape: the logical screen, RGBA at 8 bits, over the   */
    /* samples chosen above.                                               */
    img->IMG_iWidth         = stateIn->GIFS_iWidth;
    img->IMG_iHeight        = stateIn->GIFS_iHeight;
    img->IMG_iChannels      = IMG_CHANNELS_RGBA;
    img->IMG_iBitsPerSample = IMG_BITS_8;
    img->IMG_pSamples8      = pSamples;
    img->IMG_pSamples16     = NULL;

    if (!IMG_TryValidate(img, sReason))
    {   /* The canvas and the declared geometry disagree -- possible only   */
        /* in a caller's own state, or through an internal bug.             */
        IMG_Release(&img);
        return(FALSE);
    }

    /* Handed to the caller only now that it has validated. */
    (*ppImgOut) = img;

    /* A complete RGBA image of the logical screen. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryMeasureDecode:                                                      */
/*                                                                            */
/* Reads a GIF's header and says the size of the picture GIF_TryDecodeInto    */
/* fills: the logical screen's width and height, the picture always RGBA      */
/* at 8 bits.  The header's refusals, and the screen's -- a side of zero, a   */
/* canvas past two gigabytes -- are made here in the decoder's words.  It     */
/* allocates nothing: the header walk's color tables are this call's own,     */
/* on its stack.  The frames are not read.                                    */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData : Caller-owned buffer holding the file.  A null pointer is    */
/*                refused.                                                    */
/*     iOffset  : Index of the file's first byte within mbufData.             */
/*     iLength  : Length of the file in bytes.                                */
/*     piWidth  : Receives the screen's width; 0 on failure.  A null          */
/*                pointer is refused.                                         */
/*     piHeight : Receives the screen's height; 0 on failure.  A null         */
/*                pointer is refused.                                         */
/*     sReason  : Receives "" on success, or a short human-readable cause.    */
/*                                                                            */
/* Returns:                                                                   */
/*     int      : TRUE when the header is sound and both sizes stand.         */
/*----------------------------------------------------------------------------*/

int GIF_TryMeasureDecode(IMG_strctBytes mbufData, int iOffset, int iLength,
    int *piWidth, int *piHeight, char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    BYTER_strctReader readerRecord;
    GIFS_strctDecodeState stateRecord;
    GIFH_strctHeader hdr;
    uint8_t arrPalettes[2 * GIF_DECODE_PALETTE_BYTES];
    BYTER_strctReader *rdr;
    GIFS_strctDecodeState *state;
    int64_t lBytes;
    int bOk;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    /* The two size pointers checked first, before either is written. */
    if (piWidth == NULL || piHeight == NULL)
    {   /* The sizes have nowhere to go. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: size output is null");
        return(FALSE);
    }

    /* Fail closed: no size unless the header is sound. */
    *piWidth = 0;
    *piHeight = 0;

    /* A fresh reader and state for this one walk, and no reason yet. */
    rdr = &readerRecord;
    state = &stateRecord;
    BYTER_Release(rdr);
    GIFS_Init(state);
    bOk = FALSE;
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    if (pData == NULL)
    {   /* A null buffer is a CALLER bug, not malformed image data. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: null arrData argument");
        goto GIF_TryMeasureDecode_cleanup;
    }

    if (!IMGDEC_TryValidateWindow(IMG_Bytes(pData, iDataLength), iOffset, iLength, sReason))
    {   /* The offset and length do not describe a region of the array. */
        goto GIF_TryMeasureDecode_cleanup;
    }

    if (!BYTER_Init(rdr, IMG_Bytes(pData, iDataLength), iOffset, iLength))
    {   /* The checked source window could not be bound. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid source window");
        goto GIF_TryMeasureDecode_cleanup;
    }

    /* The header walk's two color tables, this call's own on its stack,   */
    /* attached to the state, so the walk allocates none.                  */
    state->GIFS_pGlobalPalette = arrPalettes;
    state->GIFS_iGlobalPaletteLength = GIF_PALETTE_ENTRIES * GIF_PALETTE_STRIDE;
    state->GIFS_bOwnGlobalPalette = FALSE;
    state->GIFS_pLocalPalette = arrPalettes + (GIF_PALETTE_ENTRIES * GIF_PALETTE_STRIDE);
    state->GIFS_iLocalPaletteLength = GIF_PALETTE_ENTRIES * GIF_PALETTE_STRIDE;
    state->GIFS_bOwnLocalPalette = FALSE;

    if (!GIF_TryParseHeader(rdr, state, &hdr, sReason))
    {   /* The preamble or global table was refused. */
        goto GIF_TryMeasureDecode_cleanup;
    }

    if (state->GIFS_iWidth < 1 || state->GIFS_iHeight < 1)
    {   /* A side of zero, which the header parse has already refused:   */
        /* a guard, in the canvas set-up's words.                        */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        goto GIF_TryMeasureDecode_cleanup;
    }

    /* The canvas's bytes, worked in 64 bits as the canvas set-up works them. */
    lBytes = (int64_t)state->GIFS_iWidth * (int64_t)state->GIFS_iHeight * (int64_t)GIF_CHANNELS;

    if (lBytes > (int64_t)INT_MAX)
    {   /* The canvas's bytes cannot be addressed by an int. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF: a logical screen of %dx%d needs more than two gigabytes of canvas",
            state->GIFS_iWidth, state->GIFS_iHeight);
        goto GIF_TryMeasureDecode_cleanup;
    }

    /* The screen's size: the picture the decode fills. */
    *piWidth = state->GIFS_iWidth;
    *piHeight = state->GIFS_iHeight;
    bOk = TRUE;

    /* The shared exit: the stack's tables are not freed (the state did   */
    /* not make them), and nothing here was allocated.                    */
GIF_TryMeasureDecode_cleanup:
    GIFS_Release(state);
    BYTER_Release(rdr);

    /* TRUE only when the header is sound and both sizes stand. */
    return(bOk);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryDecodeInto:                                                         */
/*                                                                            */
/* Decodes a GIF's first frame, composited onto the logical screen, into a    */
/* picture the caller passes in -- RGBA, 8-bit, exactly the screen's size     */
/* (GIF_TryMeasureDecode gives it), its array that size or larger -- with     */
/* the caller's scratch: the history (a byte a pixel), the global and local   */
/* color tables (GIF_DECODE_PALETTE_BYTES each), the LZW prefix table         */
/* (GIF_LZW_MAX_CODES entries) and the first, suffix and emit-stack tables    */
/* (GIF_DECODE_CODE_TABLE_BYTES each).  Each is attached to the decoder as    */
/* the caller's and cleared as a fresh one would be, so nothing is            */
/* allocated -- with one exception the caller chooses: a frame asking for     */
/* disposal 3 needs a snapshot of the canvas, which is mbufRestore when it is */
/* given (the canvas's size or more), and otherwise is made and freed here.   */
/* Every buffer stays the caller's.                                           */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData          : The file.  A null pointer here, in imgOut or in    */
/*                         any scratch table but mbufRestore is refused.      */
/*     iOffset           : Index of the file's first byte within mbufData.    */
/*     iLength           : Length of the file in bytes.                       */
/*     mbufHistory       : History scratch, a byte a pixel or more.           */
/*     mbufRestore       : Disposal-3 snapshot, the canvas's bytes or more;   */
/*                         or null, for one made only if a frame asks.        */
/*     mbufGlobalPalette : The global color table's scratch,                  */
/*                         GIF_DECODE_PALETTE_BYTES or more.                  */
/*     mbufLocalPalette  : The local color table's scratch, likewise.         */
/*     mbufCodePrefix    : The LZW prefix table's scratch, GIF_LZW_MAX_CODES  */
/*                         entries or more.                                   */
/*     mbufCodeFirst     : The dictionary's first-character table's scratch,  */
/*                         GIF_DECODE_CODE_TABLE_BYTES or more.               */
/*     mbufCodeSuffix    : The dictionary's suffix table's scratch, likewise. */
/*     mbufEmitStack     : The decoder's emit stack's scratch, likewise.      */
/*     imgOut            : The caller's picture, exactly the screen's shape.  */
/*     sReason           : Receives "" on success, or a short human-readable  */
/*                         cause.                                             */
/*                                                                            */
/* Returns:                                                                   */
/*     int               : TRUE when the first frame is in the picture.       */
/*                         FALSE leaves every buffer's contents undefined.    */
/*----------------------------------------------------------------------------*/

int GIF_TryDecodeInto(IMG_strctBytes mbufData, int iOffset, int iLength,
    IMG_strctBytes mbufHistory, IMG_strctBytes mbufRestore,
    IMG_strctBytes mbufGlobalPalette, IMG_strctBytes mbufLocalPalette, IMG_strctShorts mbufCodePrefix,
    IMG_strctBytes mbufCodeFirst, IMG_strctBytes mbufCodeSuffix, IMG_strctBytes mbufEmitStack,
    IMG_strctBuffer *imgOut, char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    uint8_t *pHistory;
    int iHistoryLength;
    uint8_t *pRestore;
    int iRestoreLength;
    uint8_t *pGlobalPalette;
    int iGlobalPaletteLength;
    uint8_t *pLocalPalette;
    int iLocalPaletteLength;
    int16_t *pCodePrefix;
    int iCodePrefixLength;
    uint8_t *pCodeFirst;
    int iCodeFirstLength;
    uint8_t *pCodeSuffix;
    int iCodeSuffixLength;
    uint8_t *pEmitStack;
    int iEmitStackLength;
    BYTER_strctReader readerRecord;
    GIFS_strctDecodeState stateRecord;
    GIFH_strctHeader hdr;
    BYTER_strctReader *rdr;
    GIFS_strctDecodeState *state;
    int iPixels;
    int bOk;
    int bEnded;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;
    pHistory = mbufHistory.IMGBY_pData;
    iHistoryLength = mbufHistory.IMGBY_iCount;
    pRestore = mbufRestore.IMGBY_pData;
    iRestoreLength = mbufRestore.IMGBY_iCount;
    pGlobalPalette = mbufGlobalPalette.IMGBY_pData;
    iGlobalPaletteLength = mbufGlobalPalette.IMGBY_iCount;
    pLocalPalette = mbufLocalPalette.IMGBY_pData;
    iLocalPaletteLength = mbufLocalPalette.IMGBY_iCount;
    pCodePrefix = mbufCodePrefix.IMGSH_pData;
    iCodePrefixLength = mbufCodePrefix.IMGSH_iCount;
    pCodeFirst = mbufCodeFirst.IMGBY_pData;
    iCodeFirstLength = mbufCodeFirst.IMGBY_iCount;
    pCodeSuffix = mbufCodeSuffix.IMGBY_pData;
    iCodeSuffixLength = mbufCodeSuffix.IMGBY_iCount;
    pEmitStack = mbufEmitStack.IMGBY_pData;
    iEmitStackLength = mbufEmitStack.IMGBY_iCount;

    /* A fresh reader and state for this one decode. */
    rdr = &readerRecord;
    state = &stateRecord;
    BYTER_Release(rdr);
    GIFS_Init(state);
    bOk = FALSE;
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    if (pData == NULL || imgOut == NULL || pHistory == NULL ||
        pGlobalPalette == NULL || pLocalPalette == NULL || pCodePrefix == NULL ||
        pCodeFirst == NULL || pCodeSuffix == NULL || pEmitStack == NULL)
    {   /* A missing argument, not malformed image data. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: arrData, imgOut and every scratch table but the restore must be given");
        goto GIF_TryDecodeInto_cleanup;
    }

    if (!IMGDEC_TryValidateWindow(IMG_Bytes(pData, iDataLength), iOffset, iLength, sReason))
    {   /* The offset and length do not describe a region of the array --   */
        /* tested before the tables.                                        */
        goto GIF_TryDecodeInto_cleanup;
    }

    if (iGlobalPaletteLength < GIF_DECODE_PALETTE_BYTES || iLocalPaletteLength < GIF_DECODE_PALETTE_BYTES)
    {   /* A color table shorter than the decoder needs. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF decode: each color table must be %d bytes or longer",
            GIF_DECODE_PALETTE_BYTES);
        goto GIF_TryDecodeInto_cleanup;
    }

    if (iCodePrefixLength < GIF_LZW_MAX_CODES || iCodeFirstLength < GIF_DECODE_CODE_TABLE_BYTES ||
        iCodeSuffixLength < GIF_DECODE_CODE_TABLE_BYTES || iEmitStackLength < GIF_DECODE_CODE_TABLE_BYTES)
    {   /* A code table shorter than the decoder needs: a refusal of   */
        /* its own, apart from the color tables'.                      */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF decode: the prefix table must be %d entries and each code table %d bytes or longer",
            GIF_LZW_MAX_CODES, GIF_DECODE_CODE_TABLE_BYTES);
        goto GIF_TryDecodeInto_cleanup;
    }

    if (!BYTER_Init(rdr, IMG_Bytes(pData, iDataLength), iOffset, iLength))
    {   /* The checked source window could not be bound. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid source window");
        goto GIF_TryDecodeInto_cleanup;
    }

    /* The two color tables, the caller's, cleared first: the header walk   */
    /* fills them and, with them attached, makes none of its own -- so      */
    /* they start as zeroed as fresh ones, and an index past a file's       */
    /* table reads the same zero it would from a fresh table.               */
    memset(pGlobalPalette, 0, (size_t)GIF_DECODE_PALETTE_BYTES);
    memset(pLocalPalette, 0, (size_t)GIF_DECODE_PALETTE_BYTES);
    state->GIFS_pGlobalPalette = pGlobalPalette;
    state->GIFS_iGlobalPaletteLength = GIF_PALETTE_ENTRIES * GIF_PALETTE_STRIDE;
    state->GIFS_bOwnGlobalPalette = FALSE;
    state->GIFS_pLocalPalette = pLocalPalette;
    state->GIFS_iLocalPaletteLength = GIF_PALETTE_ENTRIES * GIF_PALETTE_STRIDE;
    state->GIFS_bOwnLocalPalette = FALSE;

    if (!GIF_TryParseHeader(rdr, state, &hdr, sReason))
    {   /* The preamble or global table was refused. */
        goto GIF_TryDecodeInto_cleanup;
    }

    if (imgOut->IMG_iWidth != state->GIFS_iWidth || imgOut->IMG_iHeight != state->GIFS_iHeight ||
        imgOut->IMG_iChannels != GIF_CHANNELS || imgOut->IMG_iBitsPerSample != IMG_BITS_8)
    {   /* The picture is not exactly the screen's shape: refused, the   */
        /* shape tested before the validation.                           */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF decode: the picture must be %dx%d, 4 channels, 8 bits",
            state->GIFS_iWidth, state->GIFS_iHeight);
        goto GIF_TryDecodeInto_cleanup;
    }

    if (!IMG_TryValidate(imgOut, sReason))
    {   /* Its array shorter than its shape: the validator's reason,   */
        /* handed back as it is.                                       */
        goto GIF_TryDecodeInto_cleanup;
    }

    /* The picture validated, so its pixel count fits an int. */
    iPixels = state->GIFS_iWidth * state->GIFS_iHeight;

    if (iHistoryLength < iPixels ||
        (pRestore != NULL && iRestoreLength < iPixels * GIF_CHANNELS))
    {   /* The history, or a restore given, shorter than the screen needs. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF: the history needs %d bytes and a restore buffer %d",
            iPixels, iPixels * GIF_CHANNELS);
        goto GIF_TryDecodeInto_cleanup;
    }

    /* The canvas is the caller's picture, and the history and the   */
    /* dictionary its scratch -- each the caller's; the canvas       */
    /* set-up keeps and clears them in place of allocating.          */
    state->GIFS_pOut = imgOut->IMG_pSamples8;
    state->GIFS_iOutLength = imgOut->IMG_iSamples8Length;
    state->GIFS_bOwnOut = FALSE;
    state->GIFS_pHistory = pHistory;
    state->GIFS_iHistoryLength = iHistoryLength;
    state->GIFS_bOwnHistory = FALSE;
    state->GIFS_piCodePrefix = pCodePrefix;
    state->GIFS_iCodePrefixLength = iCodePrefixLength;
    state->GIFS_bOwnCodePrefix = FALSE;
    state->GIFS_pCodeFirst = pCodeFirst;
    state->GIFS_iCodeFirstLength = GIF_LZW_MAX_CODES;
    state->GIFS_bOwnCodeFirst = FALSE;
    state->GIFS_pCodeSuffix = pCodeSuffix;
    state->GIFS_iCodeSuffixLength = GIF_LZW_MAX_CODES;
    state->GIFS_bOwnCodeSuffix = FALSE;
    state->GIFS_pEmitStack = pEmitStack;
    state->GIFS_iEmitStackLength = GIF_LZW_MAX_CODES;
    state->GIFS_bOwnEmitStack = FALSE;

    if (pRestore != NULL)
    {   /* The caller's snapshot buffer, used if a frame asks for disposal 3. */
        state->GIFS_pRestore = pRestore;
        state->GIFS_iRestoreLength = iRestoreLength;
        state->GIFS_bOwnRestore = FALSE;
    }

    if (!GIF_TryAllocateCanvas(state, sReason))
    {   /* The screen geometry, or a caller's buffer, was refused. */
        goto GIF_TryDecodeInto_cleanup;
    }

    /* The first frame only; the rest of the file is never read. */
    if (!GIF_TryDecodeNextFrame(rdr, state, TRUE, &bEnded, sReason))
    {   /* The frame walk refused the data, the state or its storage. */
        goto GIF_TryDecodeInto_cleanup;
    }

    if (bEnded)
    {   /* A structurally valid GIF that carries no image at all.     */
        /* There is nothing to return, and returning a blank canvas   */
        /* would be a picture we invented.                            */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the stream ended without any image descriptor");
        goto GIF_TryDecodeInto_cleanup;
    }

    /* The first frame is in the caller's picture. */
    bOk = TRUE;

    /* Only what the state made is freed -- at most a restore buffer a     */
    /* disposal-3 frame made; every buffer the caller gave stays theirs.   */
GIF_TryDecodeInto_cleanup:
    GIFS_Release(state);
    BYTER_Release(rdr);

    /* TRUE only when the first frame is in the caller's picture. */
    return(bOk);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryDecode:                                                             */
/*                                                                            */
/* THE PUBLIC ENTRY POINT.  Decodes a GIF's first frame, composited           */
/* onto the logical screen.                                                   */
/*                                                                            */
/* AN ANIMATED GIF DECODES TO ITS FIRST FRAME HERE, which is what a           */
/* caller that does not care about animation wants.                           */
/* GIF_TryDecodeFrames is the call that returns all of them.                  */
/*                                                                            */
/* THE ALLOCATING FORM, kept for every existing caller: GIF_TryMeasureDecode  */
/* gives the logical screen's size, this makes the picture (RGBA, 8-bit) and  */
/* the scratch -- the history, the color tables and the LZW dictionary --     */
/* and GIF_TryDecodeInto, the one implementation, decodes into them; the      */
/* picture is handed back and the scratch freed.  No restore buffer is made   */
/* up front: the decode makes one only if the frame asks for disposal 3.      */
/* Every allocation sized by the file answers out-of-memory FALSE.            */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData : Caller-owned buffer holding the file.  Not modified.  A     */
/*                null pointer is refused.                                    */
/*     iOffset  : Index of the file's first byte within mbufData.             */
/*     iLength  : Length of the file in bytes.                                */
/*     ppImgOut : Receives the decoded image, or null on failure.  A null     */
/*                pointer is refused.                                         */
/*     sReason  : Receives "" on success, or a short human-readable           */
/*                cause.  For a log line, never for a caller to parse.        */
/*                                                                            */
/* Returns:                                                                   */
/*     int      : TRUE when the first frame decoded.                          */
/*----------------------------------------------------------------------------*/

int GIF_TryDecode(IMG_strctBytes mbufData, int iOffset, int iLength,
    IMG_strctBuffer **ppImgOut, char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    IMG_strctBuffer *imgNew;
    uint8_t *pHistory;
    uint8_t *pPalettes;
    int16_t *piCodePrefix;
    uint8_t *pCodeTables;
    int iWidth;
    int iHeight;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    /* The output pointer checked first, before anything is written to it. */
    if (ppImgOut == NULL)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Fail closed: no image unless the last lines are reached, and   */
    /* nothing made yet.                                              */
    (*ppImgOut) = NULL;
    imgNew = NULL;
    pHistory = NULL;
    pPalettes = NULL;
    piCodePrefix = NULL;
    pCodeTables = NULL;

    /* The screen's size, from a header walk that allocates nothing and   */
    /* makes the header's and the screen's refusals in the decoder's      */
    /* words.                                                             */
    if (!GIF_TryMeasureDecode(IMG_Bytes(pData, iDataLength), iOffset, iLength, &iWidth,
                              &iHeight, sReason))
    {   /* The file is refused; the walk's reason stands. */
        return(FALSE);
    }

    /* The picture, RGBA 8-bit at the screen's size, and the scratch:   */
    /* the history a byte a pixel, both color tables, the dictionary.   */
    if (!IMG_TryAllocate(iWidth, iHeight, GIF_CHANNELS, IMG_BITS_8, &imgNew,
                         sReason))
    {   /* The picture could not be made; the allocator says why. */
        goto GIF_TryDecode_error_cleanup;
    }

    /* The scratch: the history, the two color tables end to end, the   */
    /* prefix table, and the first, suffix and emit-stack tables end    */
    /* to end.                                                          */
    pHistory = Gif_Allocate(iWidth * iHeight, 1);
    pPalettes = Gif_Allocate(2 * GIF_DECODE_PALETTE_BYTES, 1);
    piCodePrefix = Gif_Allocate(GIF_LZW_MAX_CODES, sizeof(*piCodePrefix));
    pCodeTables = Gif_Allocate(3 * GIF_DECODE_CODE_TABLE_BYTES, 1);

    if (pHistory == NULL || pPalettes == NULL || piCodePrefix == NULL || pCodeTables == NULL)
    {   /* Not enough memory for the decode's scratch: refused. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF: a logical screen of %dx%d needs more memory than is available",
            iWidth, iHeight);
        goto GIF_TryDecode_error_cleanup;
    }

    /* The one implementation, into those buffers; no restore buffer,   */
    /* so the decode makes one only if the frame asks for disposal 3.   */
    if (!GIF_TryDecodeInto(IMG_Bytes(pData, iDataLength), iOffset, iLength,
                           IMG_Bytes(pHistory, iWidth * iHeight), IMG_Bytes(NULL, 0),
                           IMG_Bytes(pPalettes, GIF_DECODE_PALETTE_BYTES),
                           IMG_Bytes(pPalettes + GIF_DECODE_PALETTE_BYTES, GIF_DECODE_PALETTE_BYTES),
                           IMG_Shorts(piCodePrefix, GIF_LZW_MAX_CODES),
                           IMG_Bytes(pCodeTables, GIF_DECODE_CODE_TABLE_BYTES),
                           IMG_Bytes(pCodeTables + GIF_DECODE_CODE_TABLE_BYTES, GIF_DECODE_CODE_TABLE_BYTES),
                           IMG_Bytes(pCodeTables + (2 * GIF_DECODE_CODE_TABLE_BYTES), GIF_DECODE_CODE_TABLE_BYTES),
                           imgNew, sReason))
    {   /* The frame is refused; its reason stands. */
        goto GIF_TryDecode_error_cleanup;
    }

    /* The scratch has done its work; only the picture is handed over. */
    free(pHistory);
    free(pPalettes);
    free(piCodePrefix);
    free(pCodeTables);
    (*ppImgOut) = imgNew;

    /* The first frame, composited onto the logical screen. */
    return(TRUE);

    /* A refusal: everything this cover made is freed; the caller's   */
    /* input is untouched.                                            */
GIF_TryDecode_error_cleanup:
    free(pHistory);
    free(pPalettes);
    free(piCodePrefix);
    free(pCodeTables);
    IMG_Release(&imgNew);

    /* No image escapes a failed decode. */
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryMeasureDecodeFrames:                                                */
/*                                                                            */
/* Reads a GIF's header and walks its blocks, saying the size of the frame    */
/* set a frame decode fills: the logical screen's width and height (every     */
/* frame RGBA at 8 bits) and how many frames the file holds.  The walk is     */
/* the frame decode's own dispatch -- the same descriptor, rectangle,         */
/* color-table and extension helpers making the same refusals -- with each    */
/* frame's LZW data stepped over rather than decoded, so a file whose         */
/* compressed data is damaged passes here and is refused by the decode.       */
/* More frames than FRM_MAX_FRAMES are refused, as the decode refuses them.   */
/* It allocates nothing: the color tables are this call's own, on its stack,  */
/* and no canvas exists.                                                      */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData : Caller-owned buffer holding the file.  A null pointer is    */
/*                refused.                                                    */
/*     iOffset  : Index of the file's first byte within mbufData.             */
/*     iLength  : Length of the file in bytes.                                */
/*     piWidth  : Receives the screen's width; 0 on failure.  A null          */
/*                pointer is refused, as for the next two.                    */
/*     piHeight : Receives the screen's height; 0 on failure.                 */
/*     piFrames : Receives the frame count; 0 on failure.                     */
/*     sReason  : Receives "" on success, or a short human-readable cause.    */
/*                                                                            */
/* Returns:                                                                   */
/*     int      : TRUE when the file's structure is sound, at least one       */
/*                frame is present, and the three sizes stand.                */
/*----------------------------------------------------------------------------*/

int GIF_TryMeasureDecodeFrames(IMG_strctBytes mbufData, int iOffset,
    int iLength, int *piWidth, int *piHeight, int *piFrames, char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    BYTER_strctReader readerRecord;
    GIFS_strctDecodeState stateRecord;
    GIFH_strctHeader hdr;
    uint8_t arrPalettes[2 * GIF_DECODE_PALETTE_BYTES];
    BYTER_strctReader *rdr;
    GIFS_strctDecodeState *state;
    int iTag;
    int iLabel;
    int iLeft;
    int iTop;
    int iWidth;
    int iHeight;
    int iFlags;
    int iEntries;
    int iFrames;
    int bOk;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    /* The three size pointers checked first, before any is written. */
    if (piWidth == NULL || piHeight == NULL || piFrames == NULL)
    {   /* The sizes have nowhere to go. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: size output is null");
        return(FALSE);
    }

    /* Fail closed: no size unless the walk reaches the trailer. */
    *piWidth = 0;
    *piHeight = 0;
    *piFrames = 0;

    /* A fresh reader and state for this one walk, no frame counted yet,   */
    /* and no reason.                                                      */
    rdr = &readerRecord;
    state = &stateRecord;
    BYTER_Release(rdr);
    GIFS_Init(state);
    bOk = FALSE;
    iFrames = 0;
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    if (pData == NULL)
    {   /* A null buffer is a CALLER bug, not malformed image data. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: null arrData argument");
        goto GIF_TryMeasureDecodeFrames_cleanup;
    }

    if (!IMGDEC_TryValidateWindow(IMG_Bytes(pData, iDataLength), iOffset, iLength, sReason))
    {   /* The offset and length do not describe a region of the array. */
        goto GIF_TryMeasureDecodeFrames_cleanup;
    }

    if (!BYTER_Init(rdr, IMG_Bytes(pData, iDataLength), iOffset, iLength))
    {   /* The checked source window could not be bound. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid source window");
        goto GIF_TryMeasureDecodeFrames_cleanup;
    }

    /* The header walk's two color tables, this call's own on its stack,   */
    /* attached to the state, so neither the header nor a local table      */
    /* allocates.                                                          */
    state->GIFS_pGlobalPalette = arrPalettes;
    state->GIFS_iGlobalPaletteLength = GIF_PALETTE_ENTRIES * GIF_PALETTE_STRIDE;
    state->GIFS_bOwnGlobalPalette = FALSE;
    state->GIFS_pLocalPalette = arrPalettes + (GIF_PALETTE_ENTRIES * GIF_PALETTE_STRIDE);
    state->GIFS_iLocalPaletteLength = GIF_PALETTE_ENTRIES * GIF_PALETTE_STRIDE;
    state->GIFS_bOwnLocalPalette = FALSE;

    if (!GIF_TryParseHeader(rdr, state, &hdr, sReason))
    {   /* The preamble or global table was refused. */
        goto GIF_TryMeasureDecodeFrames_cleanup;
    }

    if (state->GIFS_iWidth < 1 || state->GIFS_iHeight < 1)
    {   /* A side of zero, which the header parse has already refused:   */
        /* a guard, in the canvas set-up's words.                        */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        goto GIF_TryMeasureDecodeFrames_cleanup;
    }

    if ((int64_t)state->GIFS_iWidth * (int64_t)state->GIFS_iHeight * (int64_t)GIF_CHANNELS > (int64_t)INT_MAX)
    {   /* The canvas's bytes cannot be addressed by an int. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF: a logical screen of %dx%d needs more than two gigabytes of canvas",
            state->GIFS_iWidth, state->GIFS_iHeight);
        goto GIF_TryMeasureDecodeFrames_cleanup;
    }

    for (;;)
    {   /* One block per iteration, until the trailer. */
        if (!BYTER_TryReadU8(rdr, &iTag))
        {   /* The file ended between blocks, before its trailer: refused   */
            /* in the words of this file's own frame decode.                */
            Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file ends without a trailer block");
            goto GIF_TryMeasureDecodeFrames_cleanup;
        }

        if (iTag == GIF_BLOCK_TRAILER)
        {   /* The end of the stream: every frame counted. */
            break;
        }

        if (iTag == GIF_BLOCK_EXTENSION)
        {   /* An extension: the frame decode's own parsers, which only   */
            /* set state fields, or its skip.                             */
            if (!BYTER_TryReadU8(rdr, &iLabel))
            {   /* Truncated at the extension label. */
                Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file ends at an extension label");
                goto GIF_TryMeasureDecodeFrames_cleanup;
            }

            if (iLabel == GIF_EXT_GRAPHIC_CONTROL)
            {   /* Frame control: parsed, as its truncation is a refusal. */
                if (!GIF_TryParseGraphicControl(rdr, state, sReason))
                {   /* Truncated inside it. */
                    goto GIF_TryMeasureDecodeFrames_cleanup;
                }
            }
            else if (iLabel == GIF_EXT_APPLICATION)
            {   /* Application data, parsed for its refusals. */
                if (!GIF_TryParseApplicationExtension(rdr, state, sReason))
                {   /* The application payload was refused. */
                    goto GIF_TryMeasureDecodeFrames_cleanup;
                }
            }
            else if (!GIF_TrySkipSubBlockChain(rdr, 0, sReason))
            {   /* Comment, plain text or another extension, truncated. */
                goto GIF_TryMeasureDecodeFrames_cleanup;
            }

            /* On to the next block. */
            continue;
        }

        if (iTag != GIF_BLOCK_IMAGE)
        {   /* Neither an image, an extension nor the trailer: refused. */
            Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: 0x%02X is not a known block introducer",
                (unsigned int)(iTag));
            goto GIF_TryMeasureDecodeFrames_cleanup;
        }

        /* An image descriptor: one frame.  Its fields, as the decode   */
        /* reads them.                                                  */
        if (!BYTER_TryReadU16LE(rdr, &iLeft) ||
            !BYTER_TryReadU16LE(rdr, &iTop) ||
            !BYTER_TryReadU16LE(rdr, &iWidth) ||
            !BYTER_TryReadU16LE(rdr, &iHeight) ||
            !BYTER_TryReadU8(rdr, &iFlags))
        {   /* Truncated inside the descriptor. */
            Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file ends inside an image descriptor");
            goto GIF_TryMeasureDecodeFrames_cleanup;
        }

        /* The descriptor's flags kept where the frame walk reads them; then   */
        /* the rectangle, checked against the screen only.                     */
        state->GIFS_iLocalFlags = iFlags;

        if (!GIF_TrySetUpFrameWalk(state, iLeft, iTop, iWidth, iHeight, sReason))
        {   /* The frame does not fit the logical screen. */
            goto GIF_TryMeasureDecodeFrames_cleanup;
        }

        if ((iFlags & GIF_FLAG_COLOR_TABLE) != 0)
        {   /* A local table: read into this call's own, for its refusals. */
            iEntries = 2 << (iFlags & GIF_FLAG_TABLE_SIZE);

            if (!GIF_TryParseColorTable(rdr, IMG_Bytes(state->GIFS_pLocalPalette, state->GIFS_iLocalPaletteLength), iEntries,
                state->GIFS_iTransparentIndex, sReason))
            {   /* The local table was refused. */
                goto GIF_TryMeasureDecodeFrames_cleanup;
            }
        }
        else if ((state->GIFS_iFlags & GIF_FLAG_COLOR_TABLE) == 0)
        {   /* Neither table exists: the decode's own refusal. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF: the frame has no local color table and the file has no global one");
            goto GIF_TryMeasureDecodeFrames_cleanup;
        }

        /* The raster: its minimum code size, then its sub-blocks, both   */
        /* stepped over -- the decode checks what they hold.              */
        if (!BYTER_TrySkip(rdr, 1) ||
            !GIF_TrySkipSubBlockChain(rdr, 0, sReason))
        {   /* Truncated inside the frame's image data. */
            Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file ends inside a frame's image data");
            goto GIF_TryMeasureDecodeFrames_cleanup;
        }

        /* One more frame counted. */
        iFrames = iFrames + 1;

        /* THE FRAME-COUNT LIMIT, which bounds the work: a small file   */
        /* can declare an enormous canvas and then repeat a tiny        */
        /* frame, so the cost is frames times canvas rather than        */
        /* anything the file's own size bounds.  FRM_strctFrameSet      */
        /* caps what it will validate; refusing here, while only        */
        /* counting, means no picture is ever made for such a file.     */
        if (iFrames > FRM_MAX_FRAMES)
        {   /* More frames than any set may hold: refused. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF: the stream declares more than %d frames", FRM_MAX_FRAMES);
            goto GIF_TryMeasureDecodeFrames_cleanup;
        }
    }

    if (iFrames < 1)
    {   /* A structurally valid GIF carrying no image at all. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the stream ended without any image descriptor");
        goto GIF_TryMeasureDecodeFrames_cleanup;
    }

    /* The screen's size and the frame count. */
    *piWidth = state->GIFS_iWidth;
    *piHeight = state->GIFS_iHeight;
    *piFrames = iFrames;
    bOk = TRUE;

    /* The shared exit: the stack's tables are not freed (the state did   */
    /* not make them), and nothing here was allocated.                    */
GIF_TryMeasureDecodeFrames_cleanup:
    GIFS_Release(state);
    BYTER_Release(rdr);

    /* TRUE only when the walk reached the trailer with a frame counted. */
    return(bOk);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryDecodeFramesInto:                                                   */
/*                                                                            */
/* Decodes every frame of a GIF, each composited onto the logical screen,     */
/* into a frame set the caller passes in: as many pictures as the file has    */
/* frames (GIF_TryMeasureDecodeFrames gives the count and the screen's        */
/* size), each RGBA, 8-bit, exactly the screen's shape and its array that     */
/* size or larger, and a delay array of the same count.  The pictures'        */
/* samples, the delays and the set's loop count are written; the set's        */
/* ownership flags are not touched, so every buffer stays the caller's.       */
/*                                                                            */
/* The decode draws on a CANVAS of the caller's (the screen's bytes or        */
/* more), not on the pictures: each frame is drawn over what the frames       */
/* before it left, and every finished frame is copied out into its own        */
/* picture.  The scratch is GIF_TryDecodeInto's -- the history, the two       */
/* color tables, the LZW prefix table and the other three dictionary          */
/* tables, each the caller's, cleared as a fresh buffer would be -- with the  */
/* same one exception: with no mbufRestore, a frame asking for disposal 3     */
/* makes and frees its own snapshot of the canvas.                            */
/*                                                                            */
/* A file holding more or fewer frames than the set is refused, as is any     */
/* frame the decoder refuses, with the decoder's own reason; the frames       */
/* written before a refusal stay written.  The canvas, the scratch and the    */
/* pictures must not overlap one another.                                     */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData          : The file.  A null pointer here, in frmIo, in the   */
/*                         canvas or in any scratch table but mbufRestore is  */
/*                         refused.                                           */
/*     iOffset           : Index of the file's first byte within mbufData.    */
/*     iLength           : Length of the file in bytes.                       */
/*     mbufCanvas        : The canvas, the screen's bytes (4 a pixel) or      */
/*                         more.                                              */
/*     mbufHistory       : History scratch, a byte a pixel or more.           */
/*     mbufRestore       : Disposal-3 snapshot, the canvas's bytes or more;   */
/*                         or null, for one made only if a frame asks.        */
/*     mbufGlobalPalette : The global color table's scratch,                  */
/*                         GIF_DECODE_PALETTE_BYTES or more.                  */
/*     mbufLocalPalette  : The local color table's scratch, likewise.         */
/*     mbufCodePrefix    : The LZW prefix table's scratch, GIF_LZW_MAX_CODES  */
/*                         entries or more.                                   */
/*     mbufCodeFirst     : The dictionary's first-character table's scratch,  */
/*                         GIF_DECODE_CODE_TABLE_BYTES or more.               */
/*     mbufCodeSuffix    : The dictionary's suffix table's scratch, likewise. */
/*     mbufEmitStack     : The decoder's emit stack's scratch, likewise.      */
/*     frmIo             : The caller's set: its pictures, delays and counts  */
/*                         are read; the pictures, delays and loop count are  */
/*                         written.                                           */
/*     sReason           : Receives "" on success, or a short human-readable  */
/*                         cause.                                             */
/*                                                                            */
/* Returns:                                                                   */
/*     int               : TRUE when every frame is in the set.  FALSE leaves */
/*                         the canvas's and the scratch's contents undefined. */
/*----------------------------------------------------------------------------*/

int GIF_TryDecodeFramesInto(IMG_strctBytes mbufData, int iOffset, int iLength,
    IMG_strctBytes mbufCanvas, IMG_strctBytes mbufHistory,
    IMG_strctBytes mbufRestore, IMG_strctBytes mbufGlobalPalette, IMG_strctBytes mbufLocalPalette,
    IMG_strctShorts mbufCodePrefix, IMG_strctBytes mbufCodeFirst, IMG_strctBytes mbufCodeSuffix,
    IMG_strctBytes mbufEmitStack, FRM_strctFrameSet *frmIo, char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    uint8_t *pCanvas;
    int iCanvasLength;
    uint8_t *pHistory;
    int iHistoryLength;
    uint8_t *pRestore;
    int iRestoreLength;
    uint8_t *pGlobalPalette;
    int iGlobalPaletteLength;
    uint8_t *pLocalPalette;
    int iLocalPaletteLength;
    int16_t *pCodePrefix;
    int iCodePrefixLength;
    uint8_t *pCodeFirst;
    int iCodeFirstLength;
    uint8_t *pCodeSuffix;
    int iCodeSuffixLength;
    uint8_t *pEmitStack;
    int iEmitStackLength;
    BYTER_strctReader readerRecord;
    GIFS_strctDecodeState stateRecord;
    GIFH_strctHeader hdr;
    BYTER_strctReader *rdr;
    GIFS_strctDecodeState *state;
    IMG_strctBuffer *imgFrame;
    int iPixels;
    int iFrame;
    int bOk;
    int bEnded;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;
    pCanvas = mbufCanvas.IMGBY_pData;
    iCanvasLength = mbufCanvas.IMGBY_iCount;
    pHistory = mbufHistory.IMGBY_pData;
    iHistoryLength = mbufHistory.IMGBY_iCount;
    pRestore = mbufRestore.IMGBY_pData;
    iRestoreLength = mbufRestore.IMGBY_iCount;
    pGlobalPalette = mbufGlobalPalette.IMGBY_pData;
    iGlobalPaletteLength = mbufGlobalPalette.IMGBY_iCount;
    pLocalPalette = mbufLocalPalette.IMGBY_pData;
    iLocalPaletteLength = mbufLocalPalette.IMGBY_iCount;
    pCodePrefix = mbufCodePrefix.IMGSH_pData;
    iCodePrefixLength = mbufCodePrefix.IMGSH_iCount;
    pCodeFirst = mbufCodeFirst.IMGBY_pData;
    iCodeFirstLength = mbufCodeFirst.IMGBY_iCount;
    pCodeSuffix = mbufCodeSuffix.IMGBY_pData;
    iCodeSuffixLength = mbufCodeSuffix.IMGBY_iCount;
    pEmitStack = mbufEmitStack.IMGBY_pData;
    iEmitStackLength = mbufEmitStack.IMGBY_iCount;

    /* A fresh reader and state for this one decode. */
    rdr = &readerRecord;
    state = &stateRecord;
    BYTER_Release(rdr);
    GIFS_Init(state);
    bOk = FALSE;
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    if (pData == NULL || frmIo == NULL || pCanvas == NULL || pHistory == NULL ||
        pGlobalPalette == NULL || pLocalPalette == NULL || pCodePrefix == NULL ||
        pCodeFirst == NULL || pCodeSuffix == NULL || pEmitStack == NULL)
    {   /* A missing argument, not malformed image data. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: arrData, the frame set, the canvas and every scratch table but the restore must be given");
        goto GIF_TryDecodeFramesInto_cleanup;
    }

    if (frmIo->FRM_ppFrames == NULL || frmIo->FRM_piDelaysMs == NULL ||
        frmIo->FRM_iFrameCount < 1 || frmIo->FRM_iDelayCount < frmIo->FRM_iFrameCount)
    {   /* The set cannot take frames: no arrays, no frames, or fewer      */
        /* delay slots than frames -- a longer delay array is taken, the   */
        /* size needed or larger.                                          */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF decode: the frame set needs at least one picture and a delay for each");
        goto GIF_TryDecodeFramesInto_cleanup;
    }

    if (iGlobalPaletteLength < GIF_DECODE_PALETTE_BYTES || iLocalPaletteLength < GIF_DECODE_PALETTE_BYTES ||
        iCodePrefixLength < GIF_LZW_MAX_CODES || iCodeFirstLength < GIF_DECODE_CODE_TABLE_BYTES ||
        iCodeSuffixLength < GIF_DECODE_CODE_TABLE_BYTES || iEmitStackLength < GIF_DECODE_CODE_TABLE_BYTES)
    {   /* A fixed-size table shorter than the decoder needs. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the color tables need %d bytes, the prefix table %d entries and the code tables %d bytes",
            GIF_DECODE_PALETTE_BYTES, GIF_LZW_MAX_CODES, GIF_DECODE_CODE_TABLE_BYTES);
        goto GIF_TryDecodeFramesInto_cleanup;
    }

    if (!IMGDEC_TryValidateWindow(IMG_Bytes(pData, iDataLength), iOffset, iLength, sReason))
    {   /* The offset and length do not describe a region of the array. */
        goto GIF_TryDecodeFramesInto_cleanup;
    }

    if (!BYTER_Init(rdr, IMG_Bytes(pData, iDataLength), iOffset, iLength))
    {   /* The checked source window could not be bound. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid source window");
        goto GIF_TryDecodeFramesInto_cleanup;
    }

    /* The two color tables, the caller's, cleared first, exactly as       */
    /* GIF_TryDecodeInto attaches them: the header walk and each frame's   */
    /* local table fill them, and an index past a file's table reads the   */
    /* zero a fresh table would hold.                                      */
    memset(pGlobalPalette, 0, (size_t)GIF_DECODE_PALETTE_BYTES);
    memset(pLocalPalette, 0, (size_t)GIF_DECODE_PALETTE_BYTES);
    state->GIFS_pGlobalPalette = pGlobalPalette;
    state->GIFS_iGlobalPaletteLength = GIF_PALETTE_ENTRIES * GIF_PALETTE_STRIDE;
    state->GIFS_bOwnGlobalPalette = FALSE;
    state->GIFS_pLocalPalette = pLocalPalette;
    state->GIFS_iLocalPaletteLength = GIF_PALETTE_ENTRIES * GIF_PALETTE_STRIDE;
    state->GIFS_bOwnLocalPalette = FALSE;

    if (!GIF_TryParseHeader(rdr, state, &hdr, sReason))
    {   /* The preamble or global table was refused. */
        goto GIF_TryDecodeFramesInto_cleanup;
    }

    /* Every picture of the set checked before any frame is decoded, so   */
    /* a wrong one refuses the call before work is done on it.            */
    for (i = 0; i < frmIo->FRM_iFrameCount; i++)
    {   /* One picture of the set per iteration. */
        imgFrame = frmIo->FRM_ppFrames[i];

        if (imgFrame == NULL)
        {   /* A frame slot with no picture in it. */
            Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: frame %d of the set given is null", i);
            goto GIF_TryDecodeFramesInto_cleanup;
        }

        if (!IMG_TryValidate(imgFrame, sReason))
        {   /* The picture is not a consistent buffer at all. */
            Gif_PrefixReason(sReason, IMG_REASON_BYTES, "GIF: a picture of the set given: ");
            goto GIF_TryDecodeFramesInto_cleanup;
        }

        if (imgFrame->IMG_iWidth != state->GIFS_iWidth || imgFrame->IMG_iHeight != state->GIFS_iHeight ||
            imgFrame->IMG_iChannels != GIF_CHANNELS || imgFrame->IMG_iBitsPerSample != IMG_BITS_8)
        {   /* The picture is not exactly the screen's shape: refused. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF: frame %d of the set given is %dx%d, %d channels at %d bits; the screen is %dx%d, 4 channels at 8 bits",
                i, imgFrame->IMG_iWidth, imgFrame->IMG_iHeight, imgFrame->IMG_iChannels,
                imgFrame->IMG_iBitsPerSample, state->GIFS_iWidth, state->GIFS_iHeight);
            goto GIF_TryDecodeFramesInto_cleanup;
        }
    }

    /* The first picture validated at the screen's shape, so the pixel   */
    /* count and the canvas's bytes fit an int.                          */
    iPixels = state->GIFS_iWidth * state->GIFS_iHeight;

    if (iCanvasLength < iPixels * GIF_CHANNELS || iHistoryLength < iPixels ||
        (pRestore != NULL && iRestoreLength < iPixels * GIF_CHANNELS))
    {   /* The canvas, the history, or a restore given, shorter than the   */
        /* screen needs.                                                   */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF: the canvas needs %d bytes, the history %d and a restore buffer %d",
            iPixels * GIF_CHANNELS, iPixels, iPixels * GIF_CHANNELS);
        goto GIF_TryDecodeFramesInto_cleanup;
    }

    /* The canvas, the history and the dictionary -- each the caller's;   */
    /* the canvas set-up keeps and clears them in place of allocating.    */
    state->GIFS_pOut = pCanvas;
    state->GIFS_iOutLength = iCanvasLength;
    state->GIFS_bOwnOut = FALSE;
    state->GIFS_pHistory = pHistory;
    state->GIFS_iHistoryLength = iHistoryLength;
    state->GIFS_bOwnHistory = FALSE;
    state->GIFS_piCodePrefix = pCodePrefix;
    state->GIFS_iCodePrefixLength = iCodePrefixLength;
    state->GIFS_bOwnCodePrefix = FALSE;
    state->GIFS_pCodeFirst = pCodeFirst;
    state->GIFS_iCodeFirstLength = GIF_LZW_MAX_CODES;
    state->GIFS_bOwnCodeFirst = FALSE;
    state->GIFS_pCodeSuffix = pCodeSuffix;
    state->GIFS_iCodeSuffixLength = GIF_LZW_MAX_CODES;
    state->GIFS_bOwnCodeSuffix = FALSE;
    state->GIFS_pEmitStack = pEmitStack;
    state->GIFS_iEmitStackLength = GIF_LZW_MAX_CODES;
    state->GIFS_bOwnEmitStack = FALSE;

    if (pRestore != NULL)
    {   /* The caller's snapshot buffer, used if a frame asks for disposal 3. */
        state->GIFS_pRestore = pRestore;
        state->GIFS_iRestoreLength = iRestoreLength;
        state->GIFS_bOwnRestore = FALSE;
    }

    if (!GIF_TryAllocateCanvas(state, sReason))
    {   /* The screen geometry, or a caller's buffer, was refused. */
        goto GIF_TryDecodeFramesInto_cleanup;
    }

    /* Frames are drawn and copied out in file order; only the first   */
    /* gets the background fill.                                       */
    iFrame = 0;
    for (;;)
    {   /* One frame of the file per iteration, until the trailer. */
        if (!GIF_TryDecodeNextFrame(rdr, state, (iFrame == 0), &bEnded, sReason))
        {   /* The frame walk refused the data; its reason stands. */
            goto GIF_TryDecodeFramesInto_cleanup;
        }

        if (bEnded)
        {   /* The trailer: every frame the file holds is decoded. */
            break;
        }

        if (iFrame >= frmIo->FRM_iFrameCount)
        {   /* One frame more than the set has pictures for. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF: the file holds more than the %d frames of the set given",
                frmIo->FRM_iFrameCount);
            goto GIF_TryDecodeFramesInto_cleanup;
        }

        /* COPIED, because the canvas goes on being drawn on: the        */
        /* picture keeps this frame while the next is drawn over it.     */
        /* Only the screen's bytes are copied, however long the canvas   */
        /* or the picture's array is.                                    */
        memmove(frmIo->FRM_ppFrames[iFrame]->IMG_pSamples8, pCanvas,
                (size_t)iPixels * (size_t)GIF_CHANNELS);

        /* The delay this frame's graphic control extension gave it. */
        frmIo->FRM_piDelaysMs[iFrame] = state->GIFS_iDelayMs;

        /* On to the set's next picture. */
        iFrame++;
    }

    if (iFrame < 1)
    {   /* A structurally valid GIF carrying no image at all. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the stream ended without any image descriptor");
        goto GIF_TryDecodeFramesInto_cleanup;
    }

    if (iFrame != frmIo->FRM_iFrameCount)
    {   /* The file ended with pictures of the set still unfilled. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the file holds %d frames; the set given holds %d",
            iFrame, frmIo->FRM_iFrameCount);
        goto GIF_TryDecodeFramesInto_cleanup;
    }

    /* NO NETSCAPE EXTENSION MEANS PLAY ONCE, which is not the same as    */
    /* a loop count of zero -- zero means forever.  A file that says      */
    /* nothing gets 1, and only a file that asked for endless play gets   */
    /* FRM_LOOP_FOREVER; a file's own count of 1 reads the same as no     */
    /* extension.  The extension may come after any frame, so the count   */
    /* is read only once the trailer is reached.                          */
    if (state->GIFS_bHasLoopCount)
    {   /* The file said how many times. */
        frmIo->FRM_iLoopCount = state->GIFS_iLoopCount;
    }
    else
    {   /* No extension: the default is a single play. */
        frmIo->FRM_iLoopCount = 1;
    }

    /* Every frame, composited, in order, with its delay. */
    bOk = TRUE;

    /* Only what the state made is freed -- at most a restore buffer a     */
    /* disposal-3 frame made; every buffer the caller gave stays theirs.   */
GIF_TryDecodeFramesInto_cleanup:
    GIFS_Release(state);
    BYTER_Release(rdr);

    /* TRUE only when every frame is in the caller's set. */
    return(bOk);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryDecodeFrames:                                                       */
/*                                                                            */
/* THE ANIMATION ENTRY POINT.  Decodes every frame of a GIF, each one fully   */
/* composited onto the logical screen, into an FRM_strctFrameSet.             */
/*                                                                            */
/* THE FRAMES ARE PRE-COMPOSITED AND THAT IS THE WHOLE VALUE OF THIS          */
/* CALL.  A GIF frame on the wire is a PATCH: a rectangle somewhere           */
/* on the canvas, possibly with holes, whose meaning depends on what          */
/* the frames before it left behind and on their disposal methods.            */
/* Handing a caller the raw patches would make them reimplement half          */
/* a GIF decoder to display anything.  This library's contract is             */
/* complete images of identical size, and that is what comes back.            */
/*                                                                            */
/* A STILL GIF IS A ONE-FRAME ANIMATION here, not an error.  Nothing          */
/* in the format distinguishes them -- a still image is simply a              */
/* stream with one image descriptor -- so a caller that always uses           */
/* this entry point never has to ask which kind it has.                       */
/*                                                                            */
/* THE ALLOCATING FORM, kept for every existing caller:                       */
/* GIF_TryMeasureDecodeFrames gives the screen's size and the frame count     */
/* (refusing a damaged structure, or more than FRM_MAX_FRAMES frames, before  */
/* anything is made), this makes the set -- every picture, RGBA 8-bit -- and  */
/* the scratch, and GIF_TryDecodeFramesInto, the one implementation, decodes  */
/* into them; the set is handed back and the scratch freed.  Damaged LZW      */
/* data passes the walk and is refused by the decode, in the decoder's        */
/* words; a file cut short inside a frame's image data is refused by the      */
/* walk, in its own ("the file ends inside a frame's image data"), since the  */
/* walk steps over that data without decoding it.  Every allocation sized by  */
/* the file answers out-of-memory FALSE.                                      */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData : Caller-owned buffer holding the file.  Not modified.  A     */
/*                null pointer is refused.                                    */
/*     iOffset  : Index of the file's first byte within mbufData.             */
/*     iLength  : Length of the file in bytes.                                */
/*     ppFrmOut : Receives the frame set, or null on failure.  A null         */
/*                pointer is refused.                                         */
/*     sReason  : Receives "" on success, or a short human-readable cause.    */
/*                                                                            */
/* Returns:                                                                   */
/*     int      : TRUE when at least one frame decoded.                       */
/*----------------------------------------------------------------------------*/

int GIF_TryDecodeFrames(IMG_strctBytes mbufData, int iOffset, int iLength,
    FRM_strctFrameSet **ppFrmOut, char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    FRM_strctFrameSet *frm;
    uint8_t *pCanvas;
    uint8_t *pHistory;
    uint8_t *pPalettes;
    int16_t *piCodePrefix;
    uint8_t *pCodeTables;
    int iWidth;
    int iHeight;
    int iFrames;
    int i;
    char sReplayReason[GIF_REPLAY_REASON_BYTES];

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    /* The output pointer checked first, before anything is written to it. */
    if (ppFrmOut == NULL)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Fail closed: no set unless the last lines are reached, and   */
    /* nothing made yet.                                            */
    (*ppFrmOut) = NULL;
    frm = NULL;
    pCanvas = NULL;
    pHistory = NULL;
    pPalettes = NULL;
    piCodePrefix = NULL;
    pCodeTables = NULL;

    /* The screen's size and the frame count, from a block walk that     */
    /* allocates nothing and makes the structure's refusals -- and the   */
    /* frame-count ceiling, FRM_MAX_FRAMES -- before anything is made.   */
    /* That ceiling bounds the work: a small file can declare an         */
    /* enormous screen and repeat a tiny frame, so the cost is frames    */
    /* times screen, which the file's own size does not bound.           */
    if (!GIF_TryMeasureDecodeFrames(IMG_Bytes(pData, iDataLength), iOffset, iLength, &iWidth,
                                    &iHeight, &iFrames, sReason))
    {   /* Refused.  THE MEASURE'S WORDS ARE NOT NECESSARILY THE           */
        /* DECODER'S: the measure parses every frame's blocks before any   */
        /* raster is decoded, while the decoder decodes each frame         */
        /* before reading the next, so it refuses a cut or damaged         */
        /* raster in its own words.  The decoder's walk is replayed        */
        /* into a buffer of its own; when it refuses, its reason           */
        /* replaces the measure's, which otherwise stands.                 */
        if (!Gif_TryReplayFrameWalk(IMG_Bytes(pData, iDataLength), iOffset, iLength,
                                    sReplayReason))
        {   /* The decoder's refusal replaces the measure's. */
            Gif_SetReason(sReason, IMG_REASON_BYTES, "%s", sReplayReason);
        }
        return(FALSE);
    }

    /* The set's record and its two arrays, the arrays cleared, so a      */
    /* release part way through frees exactly the pictures made so far.   */
    frm = malloc(sizeof(*frm));

    if (frm == NULL)
    {   /* Not even the record could be made. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: not enough memory for a frame-set record");
        goto GIF_TryDecodeFrames_error_cleanup;
    }

    FRM_Init(frm);
    frm->FRM_bOwnsRecord = TRUE;

    /* THE ALLOCATIONS COME IN A FIXED ORDER, EACH REFUSED IN ITS OWN     */
    /* WORDS, and both are kept for the callers' sake: the canvas and     */
    /* its scratch first (the screen's words), then the set's frame and   */
    /* delay arrays, then each frame's picture ("copy a frame").          */

    /* The scratch: the canvas the frames are drawn on (the measure     */
    /* proved its bytes fit an int), the history a byte a pixel, both   */
    /* color tables and the dictionary.                                 */
    pCanvas = Gif_Allocate(iWidth * iHeight * GIF_CHANNELS, 1);
    pHistory = Gif_Allocate(iWidth * iHeight, 1);
    pPalettes = Gif_Allocate(2 * GIF_DECODE_PALETTE_BYTES, 1);
    piCodePrefix = Gif_Allocate(GIF_LZW_MAX_CODES, sizeof(*piCodePrefix));
    pCodeTables = Gif_Allocate(3 * GIF_DECODE_CODE_TABLE_BYTES, 1);

    if (pCanvas == NULL || pHistory == NULL || pPalettes == NULL || piCodePrefix == NULL ||
        pCodeTables == NULL)
    {   /* Not enough memory for the decode's scratch: refused. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF: a logical screen of %dx%d needs more memory than is available",
            iWidth, iHeight);
        goto GIF_TryDecodeFrames_error_cleanup;
    }

    /* The set's frame and delay arrays. */
    frm->FRM_ppFrames = Gif_Allocate(iFrames, sizeof(*frm->FRM_ppFrames));
    frm->FRM_piDelaysMs = Gif_Allocate(iFrames, sizeof(*frm->FRM_piDelaysMs));
    frm->FRM_bOwnsFrames = TRUE;
    frm->FRM_bOwnsDelays = TRUE;
    frm->FRM_bOwnsImages = TRUE;

    if (frm->FRM_ppFrames == NULL || frm->FRM_piDelaysMs == NULL)
    {   /* The arrays could not be made; the record is released below. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: not enough memory for frame-set arrays");
        goto GIF_TryDecodeFrames_error_cleanup;
    }

    /* The counts are set only once both arrays exist, so the release   */
    /* walks the frame array only when there is one.                    */
    frm->FRM_iFrameCount = iFrames;
    frm->FRM_iDelayCount = iFrames;

    for (i = 0; i < iFrames; i++)
    {   /* One picture per iteration, RGBA 8-bit at the screen's size,   */
        /* the set's from the moment it is made, freed with it.  The     */
        /* measure has checked the geometry, so a refusal here is        */
        /* memory.                                                       */
        if (!IMG_TryAllocate(iWidth, iHeight, GIF_CHANNELS, IMG_BITS_8, &frm->FRM_ppFrames[i],
                             sReason))
        {   /* A picture could not be made: refused, saying how large. */
            Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: no memory for a %lld-byte frame copy",
                          (long long)iWidth * (long long)iHeight * GIF_CHANNELS);
            goto GIF_TryDecodeFrames_error_cleanup;
        }
    }

    /* The one implementation, into the set and that scratch; no      */
    /* restore buffer, so the decode makes one only if a frame asks   */
    /* for disposal 3.                                                */
    if (!GIF_TryDecodeFramesInto(IMG_Bytes(pData, iDataLength), iOffset, iLength,
                                 IMG_Bytes(pCanvas, iWidth * iHeight * GIF_CHANNELS),
                                 IMG_Bytes(pHistory, iWidth * iHeight), IMG_Bytes(NULL, 0),
                                 IMG_Bytes(pPalettes, GIF_DECODE_PALETTE_BYTES),
                                 IMG_Bytes(pPalettes + GIF_DECODE_PALETTE_BYTES, GIF_DECODE_PALETTE_BYTES),
                                 IMG_Shorts(piCodePrefix, GIF_LZW_MAX_CODES),
                                 IMG_Bytes(pCodeTables, GIF_DECODE_CODE_TABLE_BYTES),
                                 IMG_Bytes(pCodeTables + GIF_DECODE_CODE_TABLE_BYTES, GIF_DECODE_CODE_TABLE_BYTES),
                                 IMG_Bytes(pCodeTables + (2 * GIF_DECODE_CODE_TABLE_BYTES), GIF_DECODE_CODE_TABLE_BYTES),
                                 frm, sReason))
    {   /* A frame is refused; its reason stands. */
        goto GIF_TryDecodeFrames_error_cleanup;
    }

    /* The scratch has done its work. */
    free(pCanvas);
    free(pHistory);
    free(pPalettes);
    free(piCodePrefix);
    free(pCodeTables);
    pCanvas = NULL;
    pHistory = NULL;
    pPalettes = NULL;
    piCodePrefix = NULL;
    pCodeTables = NULL;

    if (!FRM_TryValidate(frm, sReason))
    {   /* The set is internally inconsistent, which would be a   */
        /* defect in this file rather than in the GIF.            */
        goto GIF_TryDecodeFrames_error_cleanup;
    }

    /* Handed to the caller only now that it has validated. */
    (*ppFrmOut) = frm;

    /* Every frame, composited, in order, with its delay. */
    return(TRUE);

    /* Everything this cover made is freed -- the set with every picture   */
    /* made so far, and the scratch; the caller's input is untouched.      */
GIF_TryDecodeFrames_error_cleanup:
    free(pCanvas);
    free(pHistory);
    free(pPalettes);
    free(piCodePrefix);
    free(pCodeTables);
    FRM_Release(&frm);

    /* No set escapes a failed decode. */
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* Gif_TryReplayFrameWalk:                                                    */
/*                                                                            */
/* Finds the refusal the frame decode's own walk makes on a malformed file,   */
/* when GIF_TryMeasureDecodeFrames has refused the file in its own words.     */
/* It runs the decoder's frame walk -- the header, the canvas set-up, each    */
/* frame decoded in turn, the frame-count limit after each, the no-image      */
/* refusal at the end -- keeping no frame, so the first refusal reached is    */
/* the one GIF_TryDecodeFrames gives its caller.  It runs only on a refusal   */
/* path, so the canvas and dictionary the state makes for itself cost         */
/* nothing on a good file; they are freed before it returns.                  */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData        : The file's buffer, as the caller gave it.            */
/*     iOffset         : Index of the file's first byte within mbufData.      */
/*     iLength         : Length of the file in bytes.                         */
/*     sReason         : Receives the decoder's refusal; "" if none.          */
/*                                                                            */
/* Returns:                                                                   */
/*     int             : FALSE with the decoder's reason when the walk        */
/*                       refuses the file; TRUE when it does not, leaving the */
/*                       measure's reason to stand.                           */
/*----------------------------------------------------------------------------*/

static int Gif_TryReplayFrameWalk(IMG_strctBytes mbufData, int iOffset, int iLength,
                                  char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    BYTER_strctReader readerRecord;
    GIFS_strctDecodeState stateRecord;
    GIFH_strctHeader hdr;
    int bOk;
    int bFirst;
    int bEnded;
    int iCount;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    /* The reader and state on this stack, empty, so the one release at   */
    /* the end is right whichever step refuses.                           */
    BYTER_Release(&readerRecord);
    GIFS_Init(&stateRecord);
    bOk = FALSE;
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    /* The window, the reader over it, the header and the canvas, as the   */
    /* decode sets them up.                                                */
    if (!IMGDEC_TryValidateWindow(IMG_Bytes(pData, iDataLength), iOffset, iLength, sReason))
    {   /* The window describes no region of the buffer. */
        goto Gif_TryReplayFrameWalk_Done;
    }

    if (!BYTER_Init(&readerRecord, IMG_Bytes(pData, iDataLength), iOffset, iLength))
    {   /* The checked window could not be bound: the decode's words. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid source window");
        goto Gif_TryReplayFrameWalk_Done;
    }

    if (!GIF_TryParseHeader(&readerRecord, &stateRecord, &hdr, sReason))
    {   /* Not a GIF, or a GIF whose screen makes no sense. */
        goto Gif_TryReplayFrameWalk_Done;
    }

    if (!GIF_TryAllocateCanvas(&stateRecord, sReason))
    {   /* The screen geometry or its storage was refused. */
        goto Gif_TryReplayFrameWalk_Done;
    }

    /* Each frame decoded in turn; nothing kept. */
    bFirst = TRUE;
    iCount = 0;
    for (;;)
    {   /* One frame per iteration until the trailer. */
        if (!GIF_TryDecodeNextFrame(&readerRecord, &stateRecord, bFirst, &bEnded, sReason))
        {   /* Malformed somewhere in this frame: the decoder's words. */
            goto Gif_TryReplayFrameWalk_Done;
        }

        if (bEnded)
        {   /* The trailer: the walk accepted every frame. */
            break;
        }

        /* Only the first frame gets the background fill. */
        bFirst = FALSE;

        /* The frame-count limit, after the frame. */
        iCount = iCount + 1;

        if (iCount > FRM_MAX_FRAMES)
        {   /* More frames than any set may hold. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF: the stream declares more than %d frames", FRM_MAX_FRAMES);
            goto Gif_TryReplayFrameWalk_Done;
        }
    }

    if (iCount < 1)
    {   /* A structurally valid GIF carrying no image at all. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: the stream ended without any image descriptor");
        goto Gif_TryReplayFrameWalk_Done;
    }

    /* The walk refused nothing: the measure's reason stands. */
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");
    bOk = TRUE;

Gif_TryReplayFrameWalk_Done:
    /* The state's own canvas, history, tables and dictionary freed, the   */
    /* reader cleared; both are repeat-safe on an empty record.            */
    GIFS_Release(&stateRecord);
    BYTER_Release(&readerRecord);

    /* FALSE when the decoder's walk refused the file, its reason given;   */
    /* TRUE when it refused nothing.                                       */
    return(bOk);
}

/*----------------------------------------------------------------------------*/
/* GIF_DefaultEncodeOptions:                                                  */
/*                                                                            */
/* The options a caller gets by passing null: the largest table the           */
/* format allows, no dithering, the frame set's animation loop count, and     */
/* transparency decided from the image rather than by the caller.             */
/*                                                                            */
/* THE PALETTE DEFAULT IS 256 RATHER THAN SOMETHING SMALLER because           */
/* it is the only value that never sends an image to the quantiser            */
/* that could have been written exactly.  In this library only this file      */
/* calls it -- both Sizes functions and both Into forms, for null options.    */
/* Public surface, documented for callers outside the library.                */
/*                                                                            */
/* Arguments:                                                                 */
/*     None.                                                                  */
/*                                                                            */
/* Returns:                                                                   */
/*     GIFOPT_strctEncodeOptions : A fresh instance, never shared, so a       */
/*                               caller may modify it without                 */
/*                               affecting anyone else's defaults.            */
/*----------------------------------------------------------------------------*/

GIFOPT_strctEncodeOptions GIF_DefaultEncodeOptions(void)
{
    GIFOPT_strctEncodeOptions optNew;

    /* Every field zero first, so none is left unset. */
    memset(&optNew, 0, sizeof(optNew));

    /* Each field set by name, the options a null options argument selects;   */
    /* a zero palette size is the value GIF_TryResolveTableSize refuses.      */
    optNew.GIFOPT_iPaletteSize  = GIF_PALETTE_ENTRIES;
    optNew.GIFOPT_bDither       = FALSE;
    optNew.GIFOPT_iLoopCount    = GIFOPT_LOOP_FROM_FRAMES;
    optNew.GIFOPT_iTransparency = GIF_TRANSPARENCY_AUTO;

    /* The new value, the caller's to use as it stands. */
    return(optNew);
}

/*------------------------------------------------------------------------------*/
/* GIF_TryResolveTableSize:                                                     */
/*                                                                              */
/* Turns the caller's requested palette size into the entry count the           */
/* color table will actually carry, which the format constrains to a            */
/* power of two from 2 to 256.                                                  */
/*                                                                              */
/* ROUNDING IS UPWARDS, WHICH IS THE ONLY SAFE DIRECTION.  Rounding down        */
/* would refuse images the caller's own number permits.  Rounding up costs      */
/* three bytes per unused entry and refuses nothing, and it means the request   */
/* is not a strict cap: the table holds the rounded count, so a request for 3   */
/* admits 4 colors.                                                             */
/*                                                                              */
/* ZERO IS REFUSED RATHER THAN TREATED AS A DEFAULT.  The range is 2            */
/* to 256 with no sentinel, so a zeroed options record                          */
/* is a caller mistake worth saying out loud -- exactly as                      */
/* BMPOPT_iBitsPerPixel treats zero.  Passing null, or calling                  */
/* GIF_DefaultEncodeOptions, is how a caller asks for the defaults.             */
/*                                                                              */
/* Arguments:                                                                   */
/*     iRequested   : The caller's GIFOPT_iPaletteSize.                         */
/*     piEntriesOut : Receives the power-of-two entry count to write.  A null   */
/*                    pointer is refused.                                       */
/*     sReason      : Receives "" or why the request was refused.               */
/*                                                                              */
/* Returns:                                                                     */
/*     int          : TRUE when the request names a writable table.             */
/*------------------------------------------------------------------------------*/

int GIF_TryResolveTableSize(int iRequested, int *piEntriesOut, char sReason[])
{
    int iEntries;

    /* The output pointer checked first, before anything is written to it. */
    if (piEntriesOut == NULL)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Fail closed: no size until the last lines. */
    (*piEntriesOut) = 0;
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    if (iRequested < GIF_PALETTE_MINIMUM || iRequested > GIF_PALETTE_ENTRIES)
    {   /* Outside the range, which includes the zero a zeroed options   */
        /* record carries.                                               */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: a palette size of %d is outside the permitted range %d to %d; pass null options for the defaults",
            iRequested, GIF_PALETTE_MINIMUM, GIF_PALETTE_ENTRIES);
        return(FALSE);
    }

    /* The smallest table the format can name, doubled from there. */
    iEntries = GIF_PALETTE_MINIMUM;

    while (iEntries < iRequested)
    {   /* One doubling per iteration, at most seven, from 2 to 256. */
        iEntries = iEntries * 2;
    }

    /* The rounded-up size is the caller's. */
    (*piEntriesOut) = iEntries;

    /* A legal table size the three-bit size field can express. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryClassifyAlpha:                                                      */
/*                                                                            */
/* Decides whether an RGBA image carries transparency GIF can express         */
/* and refuses the kind it cannot.                                            */
/*                                                                            */
/* GIF HAS EXACTLY ONE BIT OF TRANSPARENCY: a pixel either names the          */
/* transparent index and is not drawn at all, or it names a color             */
/* and is fully opaque.  There is no partial alpha anywhere in the            */
/* format.  So a source carrying an alpha of, say, 128 cannot be              */
/* written without deciding on the caller's behalf whether that pixel         */
/* vanishes or becomes solid, and either answer changes the picture.          */
/* THAT IS REFUSED, on the same line BMP draws when asked to drop an          */
/* alpha channel and JPEG draws when handed one.                              */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn         : Source, 8-bit RGBA.  Not modified.  A null pointer,    */
/*                     or a picture of another shape, is refused.             */
/*     pbHasHolesOut : Receives TRUE when at least one pixel is fully         */
/*                     transparent.  A null pointer is refused.               */
/*     sReason       : Receives "" or which pixel was refused.                */
/*                                                                            */
/* Returns:                                                                   */
/*     int           : TRUE when every pixel is fully opaque or fully         */
/*                     transparent.                                           */
/*----------------------------------------------------------------------------*/

int GIF_TryClassifyAlpha(const IMG_strctBuffer *imgIn, int *pbHasHolesOut, char sReason[])
{
    int iPixels;
    int iAlpha;
    int i;

    /* The picture checked first: present, RGBA, 8-bit and consistent. */
    if (imgIn == NULL ||
        imgIn->IMG_iChannels != IMG_CHANNELS_RGBA ||
        imgIn->IMG_iBitsPerSample != IMG_BITS_8 ||
        !IMG_TryValidate(imgIn, sReason))
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* And the output pointer, before it is written. */
    if (pbHasHolesOut == NULL)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* No holes and no reason, until a pixel below says otherwise. */
    (*pbHasHolesOut) = FALSE;
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    /* The whole image, and it stops at the first partial alpha. */
    iPixels = imgIn->IMG_iWidth * imgIn->IMG_iHeight;

    for (i = 0; i < iPixels; i++)
    {   /* One pixel per iteration, reading only its alpha sample. */
        iAlpha = (int)imgIn->IMG_pSamples8[(i * GIF_CHANNELS) + 3];

        if (iAlpha == 0)
        {   /* Fully transparent: this image needs an index reserved. */
            (*pbHasHolesOut) = TRUE;
        }
        else if (iAlpha != IMG_OPAQUE_8)
        {   /* Partial alpha, which the format cannot carry.  The     */
            /* pixel is named so the caller can find it rather than   */
            /* having to search an image for the one bad sample.      */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF encode: pixel (%d, %d) has alpha %d, and GIF carries only fully opaque or fully transparent pixels",
                (i % imgIn->IMG_iWidth), (i / imgIn->IMG_iWidth), iAlpha);
            return(FALSE);
        }
    }

    /* Every pixel is one GIF can represent exactly. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryResolveTransparency:                                                */
/*                                                                            */
/* Applies the GIFOPT_iTransparency tri-state to what the image               */
/* actually contains, and says whether a table entry is reserved.             */
/*                                                                            */
/* THE ONE CASE WORTH READING TWICE IS "NONE" AGAINST AN IMAGE WITH           */
/* HOLES, and it is a refusal rather than an override.  The caller            */
/* has asked for something that cannot be done without inventing a            */
/* color for pixels that have none; saying no is the only answer              */
/* that does not silently change their picture.  AUTO exists so that          */
/* a caller who has not thought about any of this never meets that            */
/* refusal, because AUTO asks the image instead of the caller.                */
/*                                                                            */
/* Arguments:                                                                 */
/*     iRequested   : The caller's GIFOPT_iTransparency.                      */
/*     bHasHoles    : Whether the source has fully transparent pixels,        */
/*                    as GIF_TryClassifyAlpha determined.                     */
/*     pbReserveOut : Receives TRUE when index 0 is to be reserved as         */
/*                    the transparent index.  A null pointer is refused.      */
/*     sReason      : Receives "" or why the request was refused.             */
/*                                                                            */
/* Returns:                                                                   */
/*     int          : TRUE when the request and the image agree.              */
/*----------------------------------------------------------------------------*/

int GIF_TryResolveTransparency(int iRequested, int bHasHoles, int *pbReserveOut, char sReason[])
{
    /* The output pointer checked first, before anything is written to it. */
    if (pbReserveOut == NULL)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Nothing reserved and no reason, until a branch says otherwise. */
    (*pbReserveOut) = FALSE;
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    if (iRequested == GIF_TRANSPARENCY_AUTO)
    {   /* Ask the image.  A source with holes needs an index; one   */
        /* without one gains nothing from spending an entry on it.   */
        (*pbReserveOut) = bHasHoles;

        /* The default, and the answer that is right without being   */
        /* asked for.                                                */
        return(TRUE);
    }

    if (iRequested == GIF_TRANSPARENCY_NONE)
    {   /* The caller wants every entry to be a color. */
        if (bHasHoles)
        {   /* It cannot be done without turning transparent pixels   */
            /* into an opaque color we would have to invent.          */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF encode: transparency was disabled but the image has fully transparent pixels, which would have to become an opaque color; use GIF_TRANSPARENCY_AUTO");
            return(FALSE);
        }

        /* An opaque image, so nothing is lost by declaring nothing. */
        return(TRUE);
    }

    if (iRequested == GIF_TRANSPARENCY_RESERVE)
    {   /* Always reserve, even for an image with no holes at all,   */
        /* at the cost of one table entry.                           */
        (*pbReserveOut) = TRUE;

        /* Reserved on the caller's say-so rather than the image's. */
        return(TRUE);
    }

    /* Not one of the three constants this file names. */
    Gif_SetReason(sReason, IMG_REASON_BYTES,
        "GIF encode: transparency mode %d is not one of GIF_TRANSPARENCY_AUTO, _NONE or _RESERVE",
        iRequested);
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryBuildExactPalette:                                                  */
/*                                                                            */
/* THE ALLOCATING FORM of GIF_TryBuildExactPaletteInto, kept for every        */
/* existing caller: makes the table, the indices and the colors-seen map,     */
/* collects the palette through the one implementation, frees the map and     */
/* hands back the table and the indices.  Only a palette overflow sets        */
/* *pbTooManyOut; running out of memory does not.                             */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn           : Source, 8-bit RGBA, already checked by               */
/*                       GIF_TryClassifyAlpha.  Not modified.  A null         */
/*                       pointer, or a picture of another shape, is refused   */
/*                       by the one implementation.                           */
/*     iTableEntries   : How many entries the table will carry, 2 to 256      */
/*                       (refused otherwise, likewise).                       */
/*     bReserve        : TRUE when index 0 is the transparent index           */
/*                       and colors therefore start at 1.                     */
/*     ppTableOut      : Receives iTableEntries * 3 bytes, R, G and B         */
/*                       per entry, ready to write.  Unused entries           */
/*                       are left zero.  A null pointer is refused, as for    */
/*                       the next three.                                      */
/*     piColorCountOut : Receives how many distinct colors were used.         */
/*     ppIndicesOut    : Receives one table index per pixel.                  */
/*     pbTooManyOut    : Receives TRUE only for palette overflow; running     */
/*                       out of memory leaves it FALSE.                       */
/*     sReason         : Receives "" or why the image was refused.            */
/*                                                                            */
/* Returns:                                                                   */
/*     int             : TRUE when the image fits the table.                  */
/*----------------------------------------------------------------------------*/

int GIF_TryBuildExactPalette(const IMG_strctBuffer *imgIn, int iTableEntries, int bReserve,
    uint8_t **ppTableOut, int *piColorCountOut, uint8_t **ppIndicesOut, int *pbTooManyOut,
    char sReason[])
{
    GIFD_strctEntry arrRefusalSeen[1];
    uint8_t arrRefusal[1];
    uint8_t *pTable;
    uint8_t *pIndices;
    GIFD_strctEntry *pSeen;
    int iPixels;

    /* A refused call must never leave a stale quantisation signal. */
    if (pbTooManyOut != NULL)
    {   /* Only the one implementation's overflow branch may set this TRUE. */
        *pbTooManyOut = FALSE;
    }

    /* The four output pointers checked first, before any is written. */
    if (ppTableOut == NULL || piColorCountOut == NULL || ppIndicesOut == NULL || pbTooManyOut == NULL)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Fail closed: nothing handed back until every pixel has an index,   */
    /* and nothing made yet.                                              */
    (*ppTableOut)      = NULL;
    (*piColorCountOut) = 0;
    (*ppIndicesOut)    = NULL;
    pTable = NULL;
    pIndices = NULL;
    pSeen = NULL;

    /* The picture and the table must be sound before they can size     */
    /* anything.  When they are not, the one implementation is handed   */
    /* one-element buffers so that IT makes the refusal; it refuses     */
    /* such input before it writes any of them.                         */
    if (imgIn == NULL || imgIn->IMG_iChannels != IMG_CHANNELS_RGBA ||
        imgIn->IMG_iBitsPerSample != IMG_BITS_8 || !IMG_TryValidate(imgIn, NULL) ||
        iTableEntries < 2 || iTableEntries > GIF_PALETTE_ENTRIES)
    {   /* Handed to the one implementation, which says why. */
        GIF_TryBuildExactPaletteInto(imgIn, iTableEntries, bReserve, IMG_Bytes(arrRefusal, 1),
                                     IMG_Bytes(arrRefusal, 1), GIF_Entries(arrRefusalSeen, 1), piColorCountOut,
                                     pbTooManyOut, sReason);
        return(FALSE);
    }

    /* A table sized for the depth; one index per pixel; and the colors   */
    /* seen so far.  A validated picture's pixel count fits an int.       */
    iPixels = imgIn->IMG_iWidth * imgIn->IMG_iHeight;
    pTable = Gif_Allocate(iTableEntries * GIF_RGB_STRIDE, sizeof(*pTable));
    pIndices = Gif_Allocate(iPixels, sizeof(*pIndices));
    pSeen = Gif_Allocate(GIF_EXACT_SEEN_ENTRIES, sizeof(*pSeen));

    if (pTable == NULL || pIndices == NULL || pSeen == NULL)
    {   /* Not enough memory: refused, *pbTooManyOut left FALSE -- running   */
        /* out of memory is no overflow the quantiser could help.            */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: not enough memory for an exact palette");
        goto GIF_TryBuildExactPalette_error_cleanup;
    }

    /* The one implementation, into those buffers. */
    if (!GIF_TryBuildExactPaletteInto(imgIn, iTableEntries, bReserve,
                                      IMG_Bytes(pTable, iTableEntries * GIF_RGB_STRIDE), IMG_Bytes(pIndices, iPixels),
                                      GIF_Entries(pSeen, GIF_EXACT_SEEN_ENTRIES), piColorCountOut,
                                      pbTooManyOut, sReason))
    {   /* Too many colors (*pbTooManyOut says so), or refused. */
        goto GIF_TryBuildExactPalette_error_cleanup;
    }

    /* The map has done its work; the table and indices are handed over. */
    free(pSeen);
    (*ppTableOut)   = pTable;
    (*ppIndicesOut) = pIndices;

    /* Every drawn pixel names its exact RGB entry; holes name the reserved index. */
    return(TRUE);

    /* Everything this cover made is freed. */
GIF_TryBuildExactPalette_error_cleanup:
    free(pTable);
    free(pIndices);
    free(pSeen);
    (*piColorCountOut) = 0;

    /* Refused: the table and index outputs stay null, the count zero. */
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryBuildExactPaletteInto:                                              */
/*                                                                            */
/* Collects the distinct colors of an RGBA image into a color table           */
/* and produces the per-pixel index array that names them -- into buffers     */
/* the caller passes in: the table (entries x 3 bytes, cleared over the       */
/* entries first, the bytes past them left alone), the indices (a byte a      */
/* pixel) and the colors-seen map (GIF_EXACT_SEEN_ENTRIES slots, an           */
/* open-addressed map (Gif_MapFind) twice the colors it can hold, so never    */
/* more than half full), each that size or longer, so nothing is              */
/* allocated.  GIF_TryBuildExactPalette is the allocating cover.              */
/*                                                                            */
/* EXACT, NEVER QUANTISED.  Every drawn pixel gets an entry holding its own   */
/* color (a fully transparent pixel's RGB is ignored, below), so the          */
/* encoding is LOSSLESS and an image with more colors than the table can      */
/* hold is REFUSED rather than reduced.  That is the same line BMP and PNG    */
/* draw at their own palettised outputs, where the refusal is final; here it  */
/* leads the encoders on to the GIF quantiser, where GIFOPT_iPaletteSize and  */
/* GIFOPT_bDither control the reduction.                                      */
/*                                                                            */
/* COLORS ARE NUMBERED IN THE ORDER THEY ARE FIRST ENCOUNTERED,               */
/* scanning top-left to bottom-right, which is arbitrary but                  */
/* deterministic: the same image always produces the same file.               */
/*                                                                            */
/* A FULLY TRANSPARENT PIXEL'S COLOR IS IGNORED, and it must be.              */
/* Such a pixel is never drawn, so its RGB carries no information --          */
/* but a source can easily hold hundreds of DIFFERENT fully                   */
/* transparent RGB values (a PNG's fully transparent regions often            */
/* do), and treating each as a distinct color would exhaust the               */
/* table on pixels nobody will ever see.                                      */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn           : Source, 8-bit RGBA, already checked by               */
/*                       GIF_TryClassifyAlpha.  Not modified.  A null         */
/*                       pointer, or a picture of another shape, is refused.  */
/*     iTableEntries   : How many entries the table will carry, 2 to 256,     */
/*                       refused outside that.                                */
/*     bReserve        : TRUE when index 0 is the transparent index           */
/*                       and colors therefore start at 1.                     */
/*     mbufTable       : Receives iTableEntries * 3 bytes, R, G and B         */
/*                       per entry, ready to write.  Unused entries           */
/*                       are left zero.  A null pointer is refused, as for    */
/*                       the next three.                                      */
/*     mbufIndices     : Receives one table index per pixel.                  */
/*     mbufSeen        : The colors-seen map, GIF_EXACT_SEEN_ENTRIES slots    */
/*                       or more, emptied here before use.  A null pointer    */
/*                       is refused.                                          */
/*     piColorCountOut : Receives how many distinct colors were used.         */
/*     pbTooManyOut    : Receives TRUE only for palette overflow, the case    */
/*                       the quantiser can help; a short or missing buffer    */
/*                       is refused with it FALSE.  A null pointer is         */
/*                       refused.                                             */
/*     sReason         : Receives "" or why the image was refused.            */
/*                                                                            */
/* Returns:                                                                   */
/*     int             : TRUE when the image fits the table.  FALSE leaves    */
/*                       every buffer's contents undefined.                   */
/*----------------------------------------------------------------------------*/

int GIF_TryBuildExactPaletteInto(const IMG_strctBuffer *imgIn, int iTableEntries, int bReserve,
    IMG_strctBytes mbufTable, IMG_strctBytes mbufIndices,
    GIF_strctEntries mbufSeen, int *piColorCountOut, int *pbTooManyOut,
    char sReason[])
{
    uint8_t *pTable;
    int iTableLength;
    uint8_t *pIndices;
    int iIndicesLength;
    GIFD_strctEntry *pSeen;
    int iSeenLength;
    int bOk;
    int iPixels;
    int iUsable;
    int iFirst;
    int iCount;
    int iKey;
    int iIndex;
    int iSrc;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pTable = mbufTable.IMGBY_pData;
    iTableLength = mbufTable.IMGBY_iCount;
    pIndices = mbufIndices.IMGBY_pData;
    iIndicesLength = mbufIndices.IMGBY_iCount;
    pSeen = mbufSeen.GIFEN_pData;
    iSeenLength = mbufSeen.GIFEN_iCount;

    /* A refused call must never leave a stale quantisation signal. */
    if (pbTooManyOut != NULL)
    {   /* Only the explicit palette-overflow branch may set this TRUE. */
        *pbTooManyOut = FALSE;
    }

    /* The picture, the table size and the overflow flag checked first. */
    if (imgIn == NULL ||
        imgIn->IMG_iChannels != IMG_CHANNELS_RGBA ||
        imgIn->IMG_iBitsPerSample != IMG_BITS_8 ||
        iTableEntries < 2 ||
        iTableEntries > GIF_PALETTE_ENTRIES ||
        pbTooManyOut == NULL ||
        !IMG_TryValidate(imgIn, sReason))
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* And the count pointer and the three buffers, before any is used. */
    if (piColorCountOut == NULL || pTable == NULL || pIndices == NULL || pSeen == NULL)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Fail closed: FALSE, no overflow and no colors until the walk          */
    /* finishes.  The buffers are the caller's, used as given, so there is   */
    /* nothing to release on the way out.                                    */
    bOk = FALSE;
    *pbTooManyOut = FALSE;
    (*piColorCountOut) = 0;
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    /* The picture validated, so its pixel count fits an int. */
    iPixels = imgIn->IMG_iWidth * imgIn->IMG_iHeight;

    if (iTableLength < iTableEntries * GIF_RGB_STRIDE || iIndicesLength < iPixels ||
        iSeenLength < GIF_EXACT_SEEN_ENTRIES)
    {   /* A buffer shorter than the table, the picture or the map needs.      */
        /* Not an overflow: the quantiser would not help.  The map is          */
        /* counted in entries; a null buffer has the separate refusal above.   */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: the exact palette needs a %d-byte table, an index array of %d bytes and a colors-seen map of %d entries or more",
            iTableEntries * GIF_RGB_STRIDE, iPixels, GIF_EXACT_SEEN_ENTRIES);
        goto GIF_TryBuildExactPaletteInto_cleanup;
    }

    /* The table cleared over its entries -- an unused entry is written   */
    /* as zero, as a fresh table holds.                                   */
    memset(pTable, 0, (size_t)iTableEntries * GIF_RGB_STRIDE);

    /* The map emptied -- its empty key, -1, is distinct from every packed   */
    /* 24-bit RGB color -- and no color numbered yet.                        */
    Gif_MapClear(pSeen, GIF_EXACT_SEEN_ENTRIES);
    iCount = 0;

    if (bReserve)
    {   /* Entry 0 belongs to transparency, so real colors begin at   */
        /* 1 and one fewer of them will fit.                          */
        iFirst  = 1;
        iUsable = iTableEntries - 1;
    }
    else
    {   /* Every entry is a color. */
        iFirst  = 0;
        iUsable = iTableEntries;
    }

    for (i = 0; i < iPixels; i++)
    {   /* One pixel per iteration, in reading order, four samples each. */
        iSrc = i * GIF_CHANNELS;

        if (bReserve && imgIn->IMG_pSamples8[iSrc + 3] == 0)
        {   /* Fully transparent: it names the reserved index and its   */
            /* color plays no part, which is what stops a hundred       */
            /* invisible RGB values eating the table.                   */
            pIndices[i] = 0;
            continue;
        }

        /* Pack the three channels into one int so the dictionary has   */
        /* a cheap key.  Alpha is deliberately absent: it is known to   */
        /* be fully opaque here, every other case having been either    */
        /* handled above or refused by GIF_TryClassifyAlpha.            */
        iKey = ((int)imgIn->IMG_pSamples8[iSrc] << 16) |
               ((int)imgIn->IMG_pSamples8[iSrc + 1] << 8) |
               (int)imgIn->IMG_pSamples8[iSrc + 2];

        if (!Gif_MapFind(pSeen, GIF_EXACT_SEEN_ENTRIES, iKey, &iIndex))
        {   /* A color not seen before; give it the next slot. */
            if (iCount >= iUsable)
            {   /* Out of table entries.  This is NOT an error for a       */
                /* caller of GIF_TryEncode -- it is the signal that        */
                /* sends it to the quantiser instead.  Argument and        */
                /* buffer refusals are separate and must not select that   */
                /* fallback; pbTooManyOut identifies palette overflow.     */
                Gif_SetReason(sReason, IMG_REASON_BYTES,
                    "GIF encode: the image has more than %d distinct colors, which a palette of %d entries cannot hold exactly; it needs quantising",
                    iUsable, iTableEntries);
                *pbTooManyOut = TRUE;
                goto GIF_TryBuildExactPaletteInto_cleanup;
            }

            /* Numbered by first appearance, remembered for later pixels. */
            iIndex = iFirst + iCount;
            Gif_MapInsert(pSeen, GIF_EXACT_SEEN_ENTRIES, iKey, iIndex);

            /* The table is R, G, B on the wire already. */
            pTable[(iIndex * GIF_RGB_STRIDE)]     = imgIn->IMG_pSamples8[iSrc];
            pTable[(iIndex * GIF_RGB_STRIDE) + 1] = imgIn->IMG_pSamples8[iSrc + 1];
            pTable[(iIndex * GIF_RGB_STRIDE) + 2] = imgIn->IMG_pSamples8[iSrc + 2];

            /* One more slot taken. */
            iCount = iCount + 1;
        }

        /* iIndex is the new slot, or the one the exact-key lookup found. */
        pIndices[i] = (uint8_t)iIndex;
    }

    /* The count, now that the walk has finished; the table and the   */
    /* indices are already in the caller's buffers.                   */
    (*piColorCountOut) = iCount;

    /* Every drawn pixel names its exact RGB entry; holes name the reserved index. */
    bOk = TRUE;

    /* Nothing to release: every buffer is the caller's. */
GIF_TryBuildExactPaletteInto_cleanup:
    return(bOk);
}

/*----------------------------------------------------------------------------*/
/* GIF_EncodeInitLzw:                                                         */
/*                                                                            */
/* Prepares a GIFE_strctEncodeState to write one raster: the bit              */
/* accumulator, the sub-block buffer and an empty dictionary.  A sub-block    */
/* buffer or dictionary the caller attached (its own flag FALSE, long         */
/* enough) is kept and cleared; one not attached is made here and freed by    */
/* GIFE_Release.  A short caller's dictionary is refused.                     */
/*                                                                            */
/* Arguments:                                                                 */
/*     stateIo      : Receives the initialised state.  A null pointer is      */
/*                    refused.                                                */
/*     bwOut        : Where finished sub-blocks are written.  Held by         */
/*                    reference, never freed here.  A null pointer is         */
/*                    refused.                                                */
/*     iMinCodeSize : The LZW minimum code size for this raster,              */
/*                    GIF_ENCODE_MIN_WIDTH to GIF_ENCODE_MAX_WIDTH; another   */
/*                    is refused.                                             */
/*                                                                            */
/* Returns:                                                                   */
/*     int          : TRUE when the state is ready to write a raster; FALSE   */
/*                    when an argument is refused, the state still holds a    */
/*                    live buffer it made, a caller's dictionary is shorter   */
/*                    than GIF_DICTIONARY_SLOTS, or an allocation fails --    */
/*                    the state may then be partly set and is released by     */
/*                    its holder.                                             */
/*----------------------------------------------------------------------------*/

int GIF_EncodeInitLzw(GIFE_strctEncodeState *stateIo, BYTEW_strctWriter *bwOut, int iMinCodeSize)
{
    /* The arguments, and the state's own buffers, checked first. */
    if (stateIo == NULL ||
        bwOut == NULL ||
        iMinCodeSize < GIF_ENCODE_MIN_WIDTH ||
        iMinCodeSize > GIF_ENCODE_MAX_WIDTH ||
        (stateIo->GIFE_pPending != NULL && stateIo->GIFE_bOwnPending) ||
        (stateIo->GIFE_pStrings != NULL && stateIo->GIFE_bOwnStrings))
    {   /* Refused before any array is indexed: a live buffer the state   */
        /* made must be released first; one the caller attached is kept   */
        /* below.                                                         */
        return(FALSE);
    }

    /* The writer, held by reference, then the sub-block buffer, which   */
    /* the allocator keeps when the caller attached one, or makes.       */
    stateIo->GIFE_bwOut = bwOut;

    if (!Gif_AllocateByteVector(&stateIo->GIFE_pPending,
        &stateIo->GIFE_iPendingLength,
        &stateIo->GIFE_bOwnPending, GIF_SUB_BLOCK_MAX, 1))
    {   /* No memory for the sub-block buffer: FALSE.  The state, partly   */
        /* set, is released by its owner.                                  */
        return(FALSE);
    }

    /* The empty sub-block and bit buffers, and the two reserved codes   */
    /* just above the alphabet.  The clear and end codes are fixed       */
    /* for the raster; the reset below sets everything that is not.      */
    stateIo->GIFE_iPendingLen  = 0;
    stateIo->GIFE_iBits        = 0;
    stateIo->GIFE_iValidBits   = 0;
    stateIo->GIFE_iMinCodeSize = iMinCodeSize;
    stateIo->GIFE_iClear       = 1 << iMinCodeSize;
    stateIo->GIFE_iEnd         = stateIo->GIFE_iClear + 1;

    /* The bounded dictionary holds learned strings, never the root     */
    /* alphabet.  One the caller attached is kept when it holds every   */
    /* slot (the reset below clears it); otherwise one is made here,    */
    /* the state's to free.                                             */
    if (stateIo->GIFE_pStrings != NULL)
    {   /* The caller's: kept if long enough. */
        if (stateIo->GIFE_iStringsLength < GIF_DICTIONARY_SLOTS)
        {   /* Too short to hold the dictionary: refused. */
            return(FALSE);
        }
    }
    else
    {   /* None attached: made here, freed by GIFE_Release. */
        stateIo->GIFE_pStrings = Gif_Allocate(GIF_DICTIONARY_SLOTS,
            sizeof(*stateIo->GIFE_pStrings));

        if (stateIo->GIFE_pStrings == NULL)
        {   /* No memory for the dictionary: FALSE.  The sub-block buffer   */
            /* made above stays the state's, freed by its release.          */
            return(FALSE);
        }

        /* One bounded map can hold every learnable twelve-bit string. */
        stateIo->GIFE_iStringsLength = GIF_DICTIONARY_SLOTS;
        stateIo->GIFE_bOwnStrings = TRUE;
    }

    /* Width and dictionary start where a clear code would put them. */
    return(GIF_ResetLzwDictionary(stateIo));
}

/*-----------------------------------------------------------------------------*/
/* GIF_ResetLzwDictionary:                                                     */
/*                                                                             */
/* Returns the dictionary and the code width to their post-clear               */
/* state, which is exactly what the decoder does when it reads a               */
/* clear code.                                                                 */
/*                                                                             */
/* THE FIRST LEARNABLE SLOT IS clear + 2 BECAUSE THE TWO CODES ABOVE           */
/* THE ALPHABET ARE RESERVED -- the clear code itself and the end-of-          */
/* information code.  GIF_TryDecodeLzwRaster seeds its own avail to            */
/* the same value for the same reason, and the two must agree or               */
/* every code after the first learned string is off by one.                    */
/*                                                                             */
/* Arguments:                                                                  */
/*     stateIo : The encoder state to reset.  Its clear and end                */
/*               codes and its minimum code size are left alone.  A null       */
/*               pointer, or a state without a full dictionary or with a       */
/*               minimum code size out of range, is refused.  Every slot of a  */
/*               longer caller's dictionary is cleared.                        */
/*                                                                             */
/* Returns:                                                                    */
/*     int     : TRUE when the dictionary and the width are reset; FALSE when  */
/*               the state is refused.                                         */
/*-----------------------------------------------------------------------------*/

int GIF_ResetLzwDictionary(GIFE_strctEncodeState *stateIo)
{
    /* The state, its dictionary and its minimum code size checked first. */
    if (stateIo == NULL ||
        stateIo->GIFE_pStrings == NULL ||
        stateIo->GIFE_iStringsLength < GIF_DICTIONARY_SLOTS ||
        stateIo->GIFE_iMinCodeSize < GIF_ENCODE_MIN_WIDTH ||
        stateIo->GIFE_iMinCodeSize > GIF_ENCODE_MAX_WIDTH)
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    /* The starting width, and the first learnable slot. */
    stateIo->GIFE_iCodeSize = stateIo->GIFE_iMinCodeSize + 1;
    stateIo->GIFE_iCodeMask = (1 << stateIo->GIFE_iCodeSize) - 1;
    stateIo->GIFE_iNext     = stateIo->GIFE_iClear + 2;

    /* Every learned string forgotten; the single characters are   */
    /* never in here, being named by their own value.              */
    Gif_MapClear(stateIo->GIFE_pStrings, stateIo->GIFE_iStringsLength);

    /* The dictionary and the width are as a clear code leaves them. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Gif_MapClear:                                                              */
/*                                                                            */
/* Empties a map: every slot's key set to -1, the empty mark, and its value   */
/* to 0, the storage kept for the next use.                                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     pEntries : The map's slots.                                            */
/*     iSlots   : How many slots it has.                                      */
/*                                                                            */
/* Returns:                                                                   */
/*     void     : Every slot is empty.                                        */
/*----------------------------------------------------------------------------*/
static void Gif_MapClear(GIFD_strctEntry *pEntries, int iSlots)
{
    int i;

    /* Every legitimate key is nonnegative, including packed black RGB zero. */
    for (i = 0; i < iSlots; i++)
    {   /* One hash slot per iteration. */
        pEntries[i].GIFD_iKey = -1;
        pEntries[i].GIFD_iValue = 0;
    }
}

/*----------------------------------------------------------------------------*/
/* Gif_MapFind:                                                               */
/*                                                                            */
/* Finds a packed key in a map by linear probing from its hash slot.  The     */
/* number found is the one the caller gave the key, so the slot a key sits    */
/* in never decides a palette entry or a code.  The callers keep a map at     */
/* most half full, so a probe always ends at an empty slot; the walk is       */
/* bounded by the slot count all the same.                                    */
/*                                                                            */
/* Arguments:                                                                 */
/*     pEntries : The map, cleared or filled by Gif_MapInsert.                */
/*     iSlots   : How many slots it has, more than zero.                      */
/*     iKey     : The key, zero or more: a packed RGB color, or a prefix      */
/*                code and a byte.                                            */
/*     piValue  : Receives the key's number on a match; untouched otherwise.  */
/*                                                                            */
/* Returns:                                                                   */
/*     int      : TRUE for a match, FALSE when the key is not there.          */
/*----------------------------------------------------------------------------*/
static int Gif_MapFind(const GIFD_strctEntry *pEntries, int iSlots,
    int iKey, int *piValue)
{
    uint32_t uHash;
    unsigned int uAt;
    int i;

    /* The key's high bits folded down and mixed, so keys that differ only    */
    /* high up still spread over the slots, then taken modulo the slot        */
    /* count -- any count: a caller's dictionary may be longer than           */
    /* GIF_DICTIONARY_SLOTS.  The slot decides only where the probe starts;   */
    /* the number found is the one stored with the key.                       */
    uHash = (uint32_t)iKey;
    uHash ^= uHash >> 16;
    uHash *= GIF_HASH_MULTIPLIER;
    uHash ^= uHash >> 16;
    uAt = uHash % (unsigned int)iSlots;

    for (i = 0; i < iSlots; i++)
    {   /* One candidate slot per iteration, stopping at the first empty slot. */
        if (pEntries[uAt].GIFD_iKey == -1)
        {   /* No later slot in this probe chain can contain the key. */
            return(FALSE);
        }

        if (pEntries[uAt].GIFD_iKey == iKey)
        {   /* The key: its number handed back -- the one the caller stored   */
            /* with it, whatever slot it sits in.                             */
            *piValue = pEntries[uAt].GIFD_iValue;
            return(TRUE);
        }

        /* Another key here, a collision: on to the next slot. */
        uAt++;

        if (uAt == (unsigned int)iSlots)
        {   /* Past the last slot: back to the first, so the probe stays   */
            /* inside the map.                                             */
            uAt = 0;
        }
    }

    /* Every slot full and none the key: absent.  The bound above, which   */
    /* the callers' half-full maps never reach.                            */
    return(FALSE);
}

/*-----------------------------------------------------------------------------*/
/* Gif_MapInsert:                                                              */
/*                                                                             */
/* Records a key and the number the caller gave it, in the slot Gif_MapFind's  */
/* probe for that key will reach.  The callers keep a map at most half full,   */
/* so a free slot always exists and the probe ends.                            */
/*                                                                             */
/* Arguments:                                                                  */
/*     pEntries : The map, with room for this key.                             */
/*     iSlots   : How many slots it has, more than zero.                       */
/*     iKey     : The packed key, zero or more.                                */
/*     iValue   : The code or palette number the caller chose for it.          */
/*                                                                             */
/* Returns:                                                                    */
/*     void     : The key and its number are in the map.                       */
/*-----------------------------------------------------------------------------*/
static void Gif_MapInsert(GIFD_strctEntry *pEntries, int iSlots,
    int iKey, int iValue)
{
    uint32_t uHash;
    unsigned int uAt;

    /* The lookup and insertion use exactly the same hash and collision walk. */
    uHash = (uint32_t)iKey;
    uHash ^= uHash >> 16;
    uHash *= GIF_HASH_MULTIPLIER;
    uHash ^= uHash >> 16;
    uAt = uHash % (unsigned int)iSlots;

    while (pEntries[uAt].GIFD_iKey != -1 && pEntries[uAt].GIFD_iKey != iKey)
    {   /* One occupied nonmatching bucket per iteration; a free slot exists. */
        uAt++;

        if (uAt == (unsigned int)iSlots)
        {   /* Past the last slot: back to the first. */
            uAt = 0;
        }
    }

    /* The key and its number stored.  The caller assigns numbers by   */
    /* encounter order, never hash-table order.                        */
    pEntries[uAt].GIFD_iKey = iKey;
    pEntries[uAt].GIFD_iValue = iValue;
}

/*----------------------------------------------------------------------------*/
/* GIF_FlushLzwSubBlock:                                                      */
/*                                                                            */
/* Writes whatever bytes are pending as one length-prefixed                   */
/* sub-block, and empties the buffer.  Writes nothing at all when             */
/* nothing is pending, which matters: a zero-length sub-block is the          */
/* chain TERMINATOR, so emitting one here would end the raster early.         */
/*                                                                            */
/* Arguments:                                                                 */
/*     stateIo : Encoder state whose pending buffer is written out to its     */
/*               writer.  A null pointer is refused.                          */
/*                                                                            */
/* Returns:                                                                   */
/*     int     : TRUE when the pending bytes were written, or there were      */
/*               none; FALSE when the state is null or the writer refused     */
/*               them.  A failed write leaves the raster unfinished, to be    */
/*               abandoned.                                                   */
/*----------------------------------------------------------------------------*/

int GIF_FlushLzwSubBlock(GIFE_strctEncodeState *stateIo)
{
    /* The state checked first. */
    if (stateIo == NULL)
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    if (stateIo->GIFE_iPendingLen < 1)
    {   /* Nothing buffered.  Returning early is not an optimisation   */
        /* here -- writing a zero length would terminate the chain.    */
        return(TRUE);
    }

    /* One sub-block: its length, then its bytes. */
    if (!BYTEW_WriteU8(stateIo->GIFE_bwOut, stateIo->GIFE_iPendingLen) ||
        !BYTEW_WriteBytes(stateIo->GIFE_bwOut, IMG_Bytes(stateIo->GIFE_pPending, stateIo->GIFE_iPendingLength), 0, stateIo->GIFE_iPendingLen))
    {   /* The writer refused the sub-block: the flush fails. */
        return(FALSE);
    }

    /* The buffer is empty again. */
    stateIo->GIFE_iPendingLen = 0;

    /* One sub-block written. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* GIF_PushLzwByte:                                                           */
/*                                                                            */
/* Adds one finished byte to the pending sub-block, flushing it when          */
/* it reaches the 255 bytes a length prefix can describe.                     */
/*                                                                            */
/* Arguments:                                                                 */
/*     stateIo : Encoder state holding the pending buffer.  A null pointer,   */
/*               or a state with no room in its pending buffer, is refused.   */
/*     iByte   : The byte to append; only its low eight bits are used.        */
/*                                                                            */
/* Returns:                                                                   */
/*     int     : TRUE when the byte is held, or held and the full sub-block   */
/*               flushed; FALSE when the state is refused or the flush        */
/*               fails, leaving the raster unfinished, to be abandoned.       */
/*----------------------------------------------------------------------------*/

int GIF_PushLzwByte(GIFE_strctEncodeState *stateIo, int iByte)
{
    /* The state and its pending buffer's fill checked first. */
    if (stateIo == NULL ||
        stateIo->GIFE_pPending == NULL ||
        stateIo->GIFE_iPendingLen < 0 ||
        stateIo->GIFE_iPendingLen >= stateIo->GIFE_iPendingLength ||
        stateIo->GIFE_iPendingLen >= GIF_SUB_BLOCK_MAX)
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    /* The state is sound: the append itself, its failure the flush's. */
    return(Gif_PushLzwByteAt(stateIo, iByte));
}

/*----------------------------------------------------------------------------*/
/* Gif_PushLzwByteAt:                                                         */
/*                                                                            */
/* GIF_PushLzwByte's work without its entry test, for the library's own LZW   */
/* writer: GIF_EncodeInitLzw has attached a pending buffer of at least        */
/* GIF_SUB_BLOCK_MAX bytes, and the flush below keeps the fill under that,    */
/* so the public function's five tests can only repeat what the raster's set- */
/* up already made true -- and they would run on every byte of every raster.  */
/*                                                                            */
/* Arguments:                                                                 */
/*     stateIo : Encoder state holding the pending buffer, set up by          */
/*               GIF_EncodeInitLzw.                                           */
/*     iByte   : The byte to append; only its low eight bits are used.        */
/*                                                                            */
/* Returns:                                                                   */
/*     int     : TRUE when the byte is held or flushed; FALSE when a full     */
/*               sub-block could not be written to the caller's writer.       */
/*----------------------------------------------------------------------------*/

static int Gif_PushLzwByteAt(GIFE_strctEncodeState *stateIo, int iByte)
{
    /* The byte appended.  The flush below keeps this index under the   */
    /* array's length.                                                  */
    stateIo->GIFE_pPending[stateIo->GIFE_iPendingLen] = (uint8_t)(iByte & 0xFF);
    stateIo->GIFE_iPendingLen = stateIo->GIFE_iPendingLen + 1;

    if (stateIo->GIFE_iPendingLen >= GIF_SUB_BLOCK_MAX)
    {   /* Full: a length prefix cannot describe more than this. */
        if (!GIF_FlushLzwSubBlock(stateIo))
        {   /* The writer refused the full sub-block. */
            return(FALSE);
        }
    }

    /* The byte is held, or held and flushed. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* GIF_EmitLzwCode:                                                           */
/*                                                                            */
/* Writes one LZW code at the current width into the bit stream.              */
/*                                                                            */
/* LEAST SIGNIFICANT BIT FIRST, which is the mirror of what                   */
/* GIF_TryDecodeLzwRaster does when it reads: the code goes ABOVE the         */
/* bits already buffered and whole bytes come off the BOTTOM.  Filling the    */
/* accumulator the other way round produces a stream that is a plausible GIF  */
/* and decodes to noise -- or names a code no entry defines and is refused    */
/* -- which is the failure this pairing exists to avoid.                      */
/*                                                                            */
/* THE ACCUMULATOR CANNOT OVERFLOW an int: it holds under eight live          */
/* bits between codes, and the widest code is twelve, so nineteen             */
/* bits is the most that is ever in flight.                                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     stateIo : Encoder state carrying the accumulator and width.  A null    */
/*               pointer, or a width or accumulator out of range, is          */
/*               refused.                                                     */
/*     iCode   : The code to write, which must fit the current width.         */
/*                                                                            */
/* Returns:                                                                   */
/*     int     : TRUE when the code's finished bytes are held or flushed      */
/*               through the pending sub-block; FALSE when the state is       */
/*               refused or a flush fails, leaving the raster unfinished, to  */
/*               be abandoned.                                                */
/*----------------------------------------------------------------------------*/

int GIF_EmitLzwCode(GIFE_strctEncodeState *stateIo, int iCode)
{
    /* The state, its code width and its accumulator checked first. */
    if (stateIo == NULL ||
        stateIo->GIFE_iCodeSize < 1 ||
        stateIo->GIFE_iCodeSize > 12 ||
        stateIo->GIFE_iValidBits < 0 ||
        stateIo->GIFE_iValidBits > 7)
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    /* The state is sound: the emit itself, its failure the append's. */
    return(Gif_EmitLzwCodeAt(stateIo, iCode));
}

/*----------------------------------------------------------------------------*/
/* Gif_EmitLzwCodeAt:                                                         */
/*                                                                            */
/* GIF_EmitLzwCode's work without its entry test, for the library's own LZW   */
/* writer, which calls it for every code of every raster: there the code      */
/* width starts at the minimum code size plus one, already checked, and never */
/* passes twelve (the dictionary is cleared first), and the accumulator holds */
/* under eight live bits between codes by the loop below -- so the public     */
/* function's tests only repeat facts the writer keeps true.  Its bytes go    */
/* through Gif_PushLzwByteAt for the same reason.                             */
/*                                                                            */
/* Arguments:                                                                 */
/*     stateIo : Encoder state carrying the accumulator and width, set up by  */
/*               GIF_EncodeInitLzw.                                           */
/*     iCode   : The code to write, which fits the current width.             */
/*                                                                            */
/* Returns:                                                                   */
/*     int     : TRUE when the code's finished bytes are held or flushed;     */
/*               FALSE when a full sub-block could not be written.            */
/*----------------------------------------------------------------------------*/

static int Gif_EmitLzwCodeAt(GIFE_strctEncodeState *stateIo, int iCode)
{
    /* The code goes above the bits already waiting. */
    stateIo->GIFE_iBits = Gif_Signed32((uint32_t)stateIo->GIFE_iBits |
        ((uint32_t)iCode << stateIo->GIFE_iValidBits));
    stateIo->GIFE_iValidBits = stateIo->GIFE_iValidBits + stateIo->GIFE_iCodeSize;

    while (stateIo->GIFE_iValidBits >= 8)
    {   /* A whole byte is ready at the bottom of the accumulator. */
        if (!Gif_PushLzwByteAt(stateIo, stateIo->GIFE_iBits & 0xFF))
        {   /* The byte's flush was refused by the writer. */
            return(FALSE);
        }

        /* Those eight bits are gone from the accumulator. */
        stateIo->GIFE_iBits      = Gif_ArithmeticShift32(stateIo->GIFE_iBits, 8);
        stateIo->GIFE_iValidBits = stateIo->GIFE_iValidBits - 8;
    }

    /* The code is in the accumulator, its whole bytes passed on. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* GIF_FinishLzwRaster:                                                       */
/*                                                                            */
/* Closes a raster: pads the last partial byte, writes the final              */
/* sub-block and terminates the chain.                                        */
/*                                                                            */
/* THE PADDING BITS ARE ZERO AND ARE NEVER READ.  The end-of-                 */
/* information code has already been emitted, at the width the decoder        */
/* reads it at, so a decoder stops before it reaches them -- but the byte     */
/* still has to be written, because a sub-block carries whole bytes and the   */
/* bits below the pad are real.                                               */
/*                                                                            */
/* Arguments:                                                                 */
/*     stateIo : Encoder state to close out.  A null pointer is refused.      */
/*                                                                            */
/* Returns:                                                                   */
/*     int     : TRUE when the raster's chain is closed on the state's        */
/*               writer; FALSE when the state is null or the writer refused   */
/*               a byte, leaving the raster unfinished, to be abandoned.      */
/*----------------------------------------------------------------------------*/

int GIF_FinishLzwRaster(GIFE_strctEncodeState *stateIo)
{
    /* The state checked first. */
    if (stateIo == NULL)
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    if (stateIo->GIFE_iValidBits > 0)
    {   /* A partial byte: write it, zero-padded at the top. */
        if (!GIF_PushLzwByte(stateIo, stateIo->GIFE_iBits & 0xFF))
        {   /* The last byte was refused. */
            return(FALSE);
        }

        /* Nothing is left in the accumulator. */
        stateIo->GIFE_iBits      = 0;
        stateIo->GIFE_iValidBits = 0;
    }

    /* Whatever the last sub-block holds, then the zero that ends the chain. */
    if (!GIF_FlushLzwSubBlock(stateIo) ||
        !BYTEW_WriteU8(stateIo->GIFE_bwOut, GIF_BLOCK_TERMINATOR))
    {   /* The last sub-block or the terminator was refused. */
        return(FALSE);
    }

    /* The raster's chain is closed. */
    return(TRUE);
}

/*-------------------------------------------------------------------------------*/
/* GIF_TryEncodeLzwRaster:                                                       */
/*                                                                               */
/* THE ALLOCATING FORM of GIF_TryEncodeLzwRasterInto, kept for every existing    */
/* caller: passes no buffers, so the one implementation makes the pending        */
/* sub-block and the dictionary and frees them.                                  */
/*                                                                               */
/* Arguments:                                                                    */
/*     bwOut        : Destination.  Advanced past the whole raster.  A null      */
/*                    pointer is refused.                                        */
/*     mbufIndices  : One palette index per pixel, in reading order.  A null     */
/*                    pointer, or no pixel at all, is refused.                   */
/*     iMinCodeSize : The LZW minimum code size, 2 to 8 here.                    */
/*     sReason      : Receives "" or why the raster was refused.                 */
/*                                                                               */
/* Returns:                                                                      */
/*     int          : TRUE when the raster was written.                          */
/*-------------------------------------------------------------------------------*/

int GIF_TryEncodeLzwRaster(BYTEW_strctWriter *bwOut, IMG_strctBytes mbufIndices, int iMinCodeSize, char sReason[])
{
    uint8_t *pIndices;
    int iIndicesLength;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pIndices = mbufIndices.IMGBY_pData;
    iIndicesLength = mbufIndices.IMGBY_iCount;

    /* The one implementation, making its own buffers. */
    return(GIF_TryEncodeLzwRasterInto(bwOut, IMG_Bytes(pIndices, iIndicesLength), iMinCodeSize,
                                      IMG_Bytes(NULL, 0), GIF_Entries(NULL, 0), sReason));
}

/*-------------------------------------------------------------------------------*/
/* GIF_TryEncodeLzwRasterInto:                                                   */
/*                                                                               */
/* Writes a whole raster: the minimum code size byte, the LZW code               */
/* stream packed into sub-blocks, and the chain terminator.  The encoder's       */
/* two buffers -- the pending sub-block (GIF_SUB_BLOCK_MAX bytes) and the        */
/* string dictionary (GIF_DICTIONARY_SLOTS entries) -- are the caller's when     */
/* given, used as given and cleared as fresh ones would be, so nothing is        */
/* allocated; either passed null is made here and freed.                         */
/* GIF_TryEncodeLzwRaster is the allocating cover, passing neither.  This codes  */
/* the whole buffer given.                                                       */
/*                                                                               */
/* PUBLIC so a caller can feed it index arrays built by hand and read            */
/* the bytes that come out back through GIF_TryDecodeLzwRaster.                  */
/*                                                                               */
/* THIS IS THE DECODER RUN BACKWARDS AND THE TWO MUST AGREE ON THREE             */
/* THINGS OR THE STREAM DESYNCHRONISES -- producing a wrong picture              */
/* or invalid codes that a decoder can refuse.  They are worth                   */
/* naming, because each is an off-by-one waiting to happen:                      */
/*                                                                               */
/*   1. THE FIRST LEARNABLE SLOT IS clear + 2, the two codes above               */
/*      the alphabet being reserved.  GIF_ResetLzwDictionary and the             */
/*      decoder's avail agree on this.                                           */
/*                                                                               */
/*   2. DURING ORDINARY LEARNING THE ENCODER'S DICTIONARY RUNS ONE ENTRY         */
/*      AHEAD of the decoder's, and that is correct rather than a discrepancy to */
/*      fix.  The encoder learns a string at the moment it emits the             */
/*      code for that string's prefix; the decoder cannot learn it               */
/*      until the NEXT code arrives, because only then does it know              */
/*      the character that extends it.  The gap is what makes the                */
/*      self-referential case exist at all -- the decoder's                      */
/*      "iCode == iEntry" branch is the encoder referring to a string            */
/*      one step before the decoder would otherwise have it.                     */
/*                                                                               */
/*   3. DURING THAT LEARNING THE CODE WIDTH GROWS AT THE SAME EMITTED            */
/*      CODE ON BOTH SIDES, and because of point 2 the two tests LOOK            */
/*      different.  The decoder grows once the entry it just defined is the      */
/*      last the current width can name.  The encoder is one ahead, so it        */
/*      grows when the entry it just ASSIGNED is one PAST that -- the            */
/*      comparison against GIFE_iCodeMask + 1 below.  Writing the                */
/*      decoder's test here instead would widen every code one step              */
/*      early and the picture would dissolve partway down.                       */
/*                                                                               */
/* WHEN THE DICTIONARY FILLS, A CLEAR CODE RESETS IT rather than the             */
/* encoder simply stopping learning.  GIF89a allows both; clearing is            */
/* chosen because it goes on learning past 4096 strings, and because             */
/* every decoder must read a clear code wherever it comes (Appendix F),          */
/* where the deferred form is one the GIF89a cover sheet itself warns            */
/* many decoders mishandle -- stb among them, which learns on and refuses        */
/* past 8192 codes.                                                              */
/*                                                                               */
/* Arguments:                                                                    */
/*     bwOut        : Destination.  Advanced past the whole raster.  A null      */
/*                    pointer is refused.                                        */
/*     mbufIndices  : One palette index per pixel, in reading order; each        */
/*                    below 2^iMinCodeSize, or the raster is refused.  A null    */
/*                    pointer, or no pixel at all, is refused.                   */
/*     iMinCodeSize : The LZW minimum code size, 2 to 8 here.                    */
/*     mbufPending  : The pending sub-block's scratch, GIF_SUB_BLOCK_MAX bytes   */
/*                    or more; or null, for one made here and freed.             */
/*     mbufStrings  : The string dictionary's scratch, GIF_DICTIONARY_SLOTS      */
/*                    entries or more; or null, likewise.                        */
/*     sReason      : Receives "" or why the raster was refused.                 */
/*                                                                               */
/* Returns:                                                                      */
/*     int          : TRUE when the raster was written.                          */
/*-------------------------------------------------------------------------------*/

int GIF_TryEncodeLzwRasterInto(BYTEW_strctWriter *bwOut, IMG_strctBytes mbufIndices, int iMinCodeSize, IMG_strctBytes mbufPending,
    GIF_strctEntries mbufStrings, char sReason[])
{
    uint8_t *pIndices;
    int iIndicesLength;
    uint8_t *pPending;
    int iPendingLength;
    GIFD_strctEntry *pStrings;
    int iStringsLength;
    GIFE_strctEncodeState stateRecord;
    int bOk;
    GIFE_strctEncodeState *state;
    int iPrefix;
    int iSuffix;
    int iKey;
    int iFound;
    int iAlphabet;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pIndices = mbufIndices.IMGBY_pData;
    iIndicesLength = mbufIndices.IMGBY_iCount;
    pPending = mbufPending.IMGBY_pData;
    iPendingLength = mbufPending.IMGBY_iCount;
    pStrings = mbufStrings.GIFEN_pData;
    iStringsLength = mbufStrings.GIFEN_iCount;

    /* A fresh encoder state on this stack, owning nothing yet, and the   */
    /* answer FALSE until the raster is written.                          */
    state = &stateRecord;
    GIFE_Init(state);
    bOk = FALSE;

    /* Stays "" unless a refusal below replaces it. */
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    if (bwOut == NULL)
    {   /* A null writer is a CALLER bug, not malformed image data. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: null bwOut argument");
        goto GIF_TryEncodeLzwRasterInto_cleanup;
    }

    if (pIndices == NULL)
    {   /* Likewise -- the caller owns the index array. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: null arrIndices argument");
        goto GIF_TryEncodeLzwRasterInto_cleanup;
    }

    if (iIndicesLength < 1)
    {   /* A frame with no pixels has no raster, and the loop below   */
        /* would read pIndices[0].                                    */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: a raster must carry at least one pixel");
        goto GIF_TryEncodeLzwRasterInto_cleanup;
    }

    /* The two given buffers tested before the code size and the alphabet,    */
    /* each in a refusal of its own (the string table counted in dictionary   */
    /* entries).                                                              */
    if (pStrings != NULL && iStringsLength < GIF_DICTIONARY_SLOTS)
    {   /* A given dictionary too short for the encoder. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: the raster's %d indices need an array that long and a string table of %d entries or more",
            iIndicesLength, GIF_DICTIONARY_SLOTS);
        goto GIF_TryEncodeLzwRasterInto_cleanup;
    }

    if (pPending != NULL && iPendingLength < GIF_SUB_BLOCK_MAX)
    {   /* A given sub-block buffer too short for one sub-block. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: the raster's sub-block buffer needs %d bytes or more",
            GIF_SUB_BLOCK_MAX);
        goto GIF_TryEncodeLzwRasterInto_cleanup;
    }

    if (iMinCodeSize < GIF_ENCODE_MIN_WIDTH || iMinCodeSize > GIF_ENCODE_MAX_WIDTH)
    {   /* Two is the format's floor even for a two-color table, and   */
        /* eight is all a 256-entry table can need.                    */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: an LZW minimum code size of %d is outside the range %d to %d",
            iMinCodeSize, GIF_ENCODE_MIN_WIDTH, GIF_ENCODE_MAX_WIDTH);
        goto GIF_TryEncodeLzwRasterInto_cleanup;
    }

    /* THE ALPHABET: every index must be one of the 2^iMinCodeSize    */
    /* single-character codes.  The clear code and the end code sit   */
    /* just above them, so an index there or higher would be read     */
    /* back as a clear, an end or a dictionary entry -- a legal       */
    /* stream of another picture -- and the raster is refused here,   */
    /* before the caller's writer holds a byte of it.                 */
    iAlphabet = 1 << iMinCodeSize;

    if (iAlphabet <= UINT8_MAX)
    {   /* Below eight bits some byte values lie outside the alphabet,   */
        /* so every index is looked at; at eight every byte is a code    */
        /* and the pass is not made.                                     */
        for (i = 0; i < iIndicesLength; i++)
        {   /* One pixel's index per iteration. */
            if ((int)pIndices[i] >= iAlphabet)
            {   /* Outside the alphabet: refused, naming the pixel. */
                Gif_SetReason(sReason, IMG_REASON_BYTES,
                    "GIF encode: pixel %d's index %d is outside the %d-code alphabet of LZW minimum code size %d",
                    i, (int)pIndices[i], iAlphabet, iMinCodeSize);
                goto GIF_TryEncodeLzwRasterInto_cleanup;
            }
        }
    }

    /* The caller's buffers, attached before the set-up (their own flags   */
    /* FALSE), which keeps and clears them in place of allocating; a       */
    /* buffer not given is made by the set-up, freed by the release at     */
    /* the exit below.                                                     */
    if (pPending != NULL)
    {   /* The caller's pending sub-block. */
        state->GIFE_pPending = pPending;
        state->GIFE_iPendingLength = iPendingLength;
        state->GIFE_bOwnPending = FALSE;
    }

    if (pStrings != NULL)
    {   /* The caller's dictionary. */
        state->GIFE_pStrings = pStrings;
        state->GIFE_iStringsLength = iStringsLength;
        state->GIFE_bOwnStrings = FALSE;
    }

    /* A fresh dictionary and empty buffers for this one raster.  The   */
    /* fresh state record was initialized before the argument checks.   */
    if (!GIF_EncodeInitLzw(state, bwOut, iMinCodeSize))
    {   /* No memory for the pending sub-block or the dictionary: refused   */
        /* (a short one the caller gave was refused above).                 */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: not enough memory for LZW state");
        goto GIF_TryEncodeLzwRasterInto_cleanup;
    }

    /* The minimum code size is a plain byte ahead of the sub-block     */
    /* chain, not part of it, and it is written here so that a caller   */
    /* gets a complete raster from one call.                            */
    if (!BYTEW_WriteU8(bwOut, iMinCodeSize))
    {   /* The writer refused the byte: a full window or no memory, each   */
        /* refused in its own words, saying how far the output got.        */
        if (bwOut->BYTEW_bOverflow)
        {   /* A fixed window with no room left: a larger one would take it. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF encode: no room in the output window for the raster's codes past %d bytes",
                BYTEW_Length(bwOut));
        }
        else
        {   /* A growing writer that could not grow. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF encode: no memory for the raster's codes past %d bytes", BYTEW_Length(bwOut));
        }

        goto GIF_TryEncodeLzwRasterInto_cleanup;
    }

    /* EVERY RASTER OPENS WITH A CLEAR CODE.  This library's decoder    */
    /* refuses a stream that carries data before one, and GIF89a        */
    /* recommends a starting clear, so the writer always supplies it.   */
    if (!Gif_EmitLzwCodeAt(state, state->GIFE_iClear))
    {   /* The writer refused the clear code's bytes: worded by cause, as   */
        /* for the code size above.                                         */
        if (bwOut->BYTEW_bOverflow)
        {   /* A fixed window with no room left. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF encode: no room in the output window for the raster's codes past %d bytes",
                BYTEW_Length(bwOut));
        }
        else
        {   /* A growing writer that could not grow. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF encode: no memory for the raster's codes past %d bytes", BYTEW_Length(bwOut));
        }

        goto GIF_TryEncodeLzwRasterInto_cleanup;
    }

    /* The current string starts as the first pixel's single character,   */
    /* whose code is its own value.                                       */
    iPrefix = (int)pIndices[0];

    for (i = 1; i < iIndicesLength; i++)
    {   /* One pixel per iteration, extending the current string for   */
        /* as long as the dictionary already knows the result.         */

        /* The key is the current string's code and the next character. */
        iSuffix = (int)pIndices[i];
        iKey    = (iPrefix << 8) | iSuffix;

        if (Gif_MapFind(state->GIFE_pStrings, state->GIFE_iStringsLength, iKey, &iFound))
        {   /* The longer string is already known: say nothing yet   */
            /* and keep growing it, which is the whole of LZW's      */
            /* compression.                                          */
            iPrefix = iFound;
            continue;
        }

        /* The string ends here.  Emit the code for what we had, then   */
        /* learn the one-character-longer string for next time.         */
        if (!Gif_EmitLzwCodeAt(state, iPrefix))
        {   /* The writer refused the code's bytes: worded by cause. */
            if (bwOut->BYTEW_bOverflow)
            {   /* A fixed window with no room left. */
                Gif_SetReason(sReason, IMG_REASON_BYTES,
                    "GIF encode: no room in the output window for the raster's codes past %d bytes",
                    BYTEW_Length(bwOut));
            }
            else
            {   /* A growing writer that could not grow. */
                Gif_SetReason(sReason, IMG_REASON_BYTES,
                    "GIF encode: no memory for the raster's codes past %d bytes", BYTEW_Length(bwOut));
            }

            goto GIF_TryEncodeLzwRasterInto_cleanup;
        }

        if (state->GIFE_iNext > GIF_LZW_CODE_LIMIT)
        {   /* The dictionary is full at twelve bits.  Tell the         */
            /* decoder to forget everything and start again, which is   */
            /* the only way to keep learning.                           */
            if (!Gif_EmitLzwCodeAt(state, state->GIFE_iClear) ||
                !GIF_ResetLzwDictionary(state))
            {   /* The clear code's bytes were refused, worded by cause.  The    */
                /* reset, given the state checked above, cannot fail: a guard.   */
                if (bwOut->BYTEW_bOverflow)
                {   /* A fixed window with no room left. */
                    Gif_SetReason(sReason, IMG_REASON_BYTES,
                        "GIF encode: no room in the output window for the raster's codes past %d bytes",
                        BYTEW_Length(bwOut));
                }
                else
                {   /* A growing writer that could not grow. */
                    Gif_SetReason(sReason, IMG_REASON_BYTES,
                        "GIF encode: no memory for the raster's codes past %d bytes", BYTEW_Length(bwOut));
                }

                goto GIF_TryEncodeLzwRasterInto_cleanup;
            }
        }
        else
        {   /* Room for one more string. */
            Gif_MapInsert(state->GIFE_pStrings, state->GIFE_iStringsLength,
                iKey, state->GIFE_iNext);

            /* POINT 3 OF THE HEADER: one PAST the mask, not the mask   */
            /* itself, because this dictionary runs one entry ahead     */
            /* of the decoder's.  The width cannot pass twelve from     */
            /* here -- at twelve the mask is 4095, so this would need   */
            /* an entry numbered 4096, and the branch above has         */
            /* already cleared the dictionary by then.                  */
            if (state->GIFE_iNext == (state->GIFE_iCodeMask + 1))
            {   /* One more bit per code from here on. */
                state->GIFE_iCodeSize = state->GIFE_iCodeSize + 1;
                state->GIFE_iCodeMask = (1 << state->GIFE_iCodeSize) - 1;
            }

            /* The slot just used is spoken for. */
            state->GIFE_iNext = state->GIFE_iNext + 1;
        }

        /* The next string starts with the character that ended this one. */
        iPrefix = iSuffix;
    }

    /* The last string never met a character that ended it, so it is   */
    /* still unemitted.  Dropping this loses the tail of the image.    */
    if (!Gif_EmitLzwCodeAt(state, iPrefix))
    {   /* The writer refused the last string's code: worded by cause. */
        if (bwOut->BYTEW_bOverflow)
        {   /* A fixed window with no room left. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF encode: no room in the output window for the raster's codes past %d bytes",
                BYTEW_Length(bwOut));
        }
        else
        {   /* A growing writer that could not grow. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF encode: no memory for the raster's codes past %d bytes", BYTEW_Length(bwOut));
        }

        goto GIF_TryEncodeLzwRasterInto_cleanup;
    }

    /* THE DECODER's LAST ENTRY.  A decoder adds an entry for that   */
    /* last code too -- one behind this dictionary, so its next      */
    /* code is now GIFE_iNext -- and widens when that reaches one    */
    /* past the mask, before it reads another code.  The end code    */
    /* is therefore written at the width the decoder will read it    */
    /* at; left at the old one, a strict decoder misreads the end    */
    /* of the raster.  Twelve bits is the ceiling on both sides.     */
    if (state->GIFE_iNext == (state->GIFE_iCodeMask + 1) && state->GIFE_iCodeSize < 12)
    {   /* The decoder widens here: so does the end code. */
        state->GIFE_iCodeSize = state->GIFE_iCodeSize + 1;
        state->GIFE_iCodeMask = (1 << state->GIFE_iCodeSize) - 1;
    }

    /* The end code, then the padding and the chain's terminator. */
    if (!Gif_EmitLzwCodeAt(state, state->GIFE_iEnd) ||
        !GIF_FinishLzwRaster(state))
    {   /* The end code's bytes, or the raster's close, were refused:   */
        /* worded by cause.                                             */
        if (bwOut->BYTEW_bOverflow)
        {   /* A fixed window with no room left. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF encode: no room in the output window for the raster's codes past %d bytes",
                BYTEW_Length(bwOut));
        }
        else
        {   /* A growing writer that could not grow. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF encode: no memory for the raster's codes past %d bytes", BYTEW_Length(bwOut));
        }

        goto GIF_TryEncodeLzwRasterInto_cleanup;
    }

    /* The raster container is written, its end code at the decoder's width. */
    bOk = TRUE;

GIF_TryEncodeLzwRasterInto_cleanup:
    /* The caller's writer and any buffer it gave stay the caller's, even   */
    /* after a refused write; only what the state made is freed.            */
    GIFE_Release(state);

    /* TRUE only when the whole raster was written. */
    return(bOk);
}

/*----------------------------------------------------------------------------*/
/* GIF_WriteScreenDescriptor:                                                 */
/*                                                                            */
/* Writes the signature and the logical screen descriptor, followed           */
/* by the global color table.                                                 */
/*                                                                            */
/* GIF89a IS WRITTEN UNCONDITIONALLY, rather than 87a for a plain             */
/* still: making the declared revision depend on the PIXELS means a           */
/* rarely-taken branch decides a header field, which is how a file            */
/* that declares 87a while carrying an 89a-only block gets written.           */
/* The revision is a statement about what the file may contain, and           */
/* this encoder may write a Graphic Control Extension.                        */
/*                                                                            */
/* THE BACKGROUND INDEX IS ZERO.  It names the color shown where the first    */
/* frame draws nothing, and the first frame written here always covers the    */
/* whole screen, so no pixel is left undrawn for it.  A viewer can still      */
/* show its own idea of the background through a transparent pixel or where   */
/* disposal 2 clears -- readers differ there, and this library's decoder      */
/* leaves such pixels transparent -- and index zero is what it would take.    */
/*                                                                            */
/* Arguments:                                                                 */
/*     bwOut         : Destination.  Advanced past the table.  A null         */
/*                     pointer is refused.                                    */
/*     iWidth        : Logical screen width in pixels.                        */
/*     iHeight       : Logical screen height in pixels.                       */
/*     iTableEntries : Entries in the global color table; a power of          */
/*                     two from 2 to 256, or it is refused.                   */
/*     mbufTableIn   : iTableEntries * 3 bytes, R, G and B per entry.  A      */
/*                     null or shorter table is refused by the writer.        */
/*                                                                            */
/* Returns:                                                                   */
/*     int           : TRUE when the descriptor and the table were written    */
/*                     to bwOut; FALSE when an argument is refused or the     */
/*                     writer refused a byte, leaving the file unfinished,    */
/*                     to be abandoned.                                       */
/*----------------------------------------------------------------------------*/

int GIF_WriteScreenDescriptor(BYTEW_strctWriter *bwOut, int iWidth, int iHeight,
    int iTableEntries, IMG_strctBytes mbufTableIn)
{
    uint8_t *pTableIn;
    int iTableLength;
    int iExponent;
    int iPacked;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pTableIn = mbufTableIn.IMGBY_pData;
    iTableLength = mbufTableIn.IMGBY_iCount;

    /* The writer and the table size checked first. */
    if (bwOut == NULL || iTableEntries < GIF_PALETTE_MINIMUM ||
        iTableEntries > GIF_PALETTE_ENTRIES ||
        (iTableEntries & (iTableEntries - 1)) != 0)
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    /* The six-byte signature. */
    if (!BYTEW_WriteU8(bwOut, (int)'G') ||
        !BYTEW_WriteU8(bwOut, (int)'I') ||
        !BYTEW_WriteU8(bwOut, (int)'F') ||
        !BYTEW_WriteU8(bwOut, (int)'8') ||
        !BYTEW_WriteU8(bwOut, (int)'9') ||
        !BYTEW_WriteU8(bwOut, (int)'a'))
    {   /* The writer refused the signature. */
        return(FALSE);
    }

    /* EVERY MULTI-BYTE FIELD IN A GIF IS LITTLE-ENDIAN.  Writing these   */
    /* big-endian would produce a plausible wrong size rather than a      */
    /* failure, so the LE form is deliberate at every call.               */
    if (!BYTEW_WriteU16LE(bwOut, iWidth) ||
        !BYTEW_WriteU16LE(bwOut, iHeight))
    {   /* The writer refused the screen's size. */
        return(FALSE);
    }

    /* The size field is an EXPONENT: the table holds 2 << n entries,   */
    /* so n counts the doublings above two.                             */
    iExponent = 0;

    while ((GIF_PALETTE_MINIMUM << iExponent) < iTableEntries)
    {   /* One doubling per iteration, at most seven, from 2 to 256. */
        iExponent = iExponent + 1;
    }

    /* The flags, the background index (zero, as the header says) and   */
    /* the pixel aspect ratio (zero: not specified).                    */
    iPacked = GIF_FLAG_COLOR_TABLE | GIF_COLOR_RESOLUTION | iExponent;

    if (!BYTEW_WriteU8(bwOut, iPacked) ||
        !BYTEW_WriteU8(bwOut, 0) ||
        !BYTEW_WriteU8(bwOut, 0))
    {   /* The writer refused the flags, the index or the ratio. */
        return(FALSE);
    }

    /* The global table, whose presence the flag above has declared. */
    if (!BYTEW_WriteBytes(bwOut, IMG_Bytes(pTableIn, iTableLength), 0, iTableEntries * GIF_RGB_STRIDE))
    {   /* The writer refused the table, or the table is null or   */
        /* shorter than its entries need.                          */
        return(FALSE);
    }

    /* The signature, the screen descriptor and the global table written. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* GIF_WriteGraphicControl:                                                   */
/*                                                                            */
/* Writes the Graphic Control Extension that declares which palette           */
/* index is transparent.                                                      */
/*                                                                            */
/* WITHOUT THIS BLOCK A RESERVED INDEX IS JUST A COLOR.  Reserving            */
/* an entry and failing to declare it would produce a file whose              */
/* transparent pixels came back as whatever RGB the unused entry              */
/* happened to hold -- black, here -- which is exactly the silent             */
/* wrong picture the refusals elsewhere in this encoder exist to              */
/* prevent.  The two always travel together.                                  */
/*                                                                            */
/* Arguments:                                                                 */
/*     bwOut             : Destination.  Advanced past the block.  A null     */
/*                         pointer is refused.                                */
/*     iTransparentIndex : The palette index that is not drawn.               */
/*                                                                            */
/* Returns:                                                                   */
/*     int               : TRUE when the block was written to bwOut; FALSE    */
/*                         when the writer is null or refused a byte,         */
/*                         leaving the file unfinished, to be abandoned.      */
/*----------------------------------------------------------------------------*/

int GIF_WriteGraphicControl(BYTEW_strctWriter *bwOut, int iTransparentIndex)
{
    /* The writer checked first. */
    if (bwOut == NULL)
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    /* The introducer, the label and the fixed block size. */
    if (!BYTEW_WriteU8(bwOut, GIF_BLOCK_EXTENSION) ||
        !BYTEW_WriteU8(bwOut, GIF_EXT_GRAPHIC_CONTROL) ||
        !BYTEW_WriteU8(bwOut, GIF_GCE_PAYLOAD_SIZE))
    {   /* The writer refused the block's opening. */
        return(FALSE);
    }

    /* The packed byte: disposal in bits 4-2, a user-input flag in   */
    /* bit 1 that is never set here, and the transparency flag in    */
    /* bit 0.  A still image specifies no disposal, so only the      */
    /* low bit is set.                                               */
    if (!BYTEW_WriteU8(bwOut, GIF_STILL_DISPOSAL | GIF_FLAG_TRANSPARENT))
    {   /* The writer refused the packed byte. */
        return(FALSE);
    }

    /* No delay, the index the flag declares, and the terminator. */
    if (!BYTEW_WriteU16LE(bwOut, GIF_STILL_DELAY) ||
        !BYTEW_WriteU8(bwOut, iTransparentIndex) ||
        !BYTEW_WriteU8(bwOut, GIF_BLOCK_TERMINATOR))
    {   /* The writer refused the block's rest. */
        return(FALSE);
    }

    /* The Graphic Control Extension written. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* GIF_WriteImageDescriptor:                                                  */
/*                                                                            */
/* Writes the image descriptor for a frame filling the whole screen,          */
/* carrying no local color table and not interlaced.                          */
/*                                                                            */
/* THE RASTER IS NOT INTERLACED: the options record has no field to ask       */
/* for it.  This file's decoder reads interlaced files all the same.          */
/*                                                                            */
/* THERE IS NO LOCAL COLOR TABLE EITHER: the file header says why.            */
/*                                                                            */
/* Arguments:                                                                 */
/*     bwOut   : Destination.  Advanced past the descriptor.  A null pointer  */
/*               is refused.                                                  */
/*     iWidth  : Frame width in pixels.                                       */
/*     iHeight : Frame height in pixels.                                      */
/*                                                                            */
/* Returns:                                                                   */
/*     int     : TRUE when the descriptor was written to bwOut; FALSE when    */
/*               the writer is null or refused a byte, leaving the file       */
/*               unfinished, to be abandoned.                                 */
/*----------------------------------------------------------------------------*/

int GIF_WriteImageDescriptor(BYTEW_strctWriter *bwOut, int iWidth, int iHeight)
{
    /* The writer checked first. */
    if (bwOut == NULL)
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    /* The introducer. */
    if (!BYTEW_WriteU8(bwOut, GIF_BLOCK_IMAGE))
    {   /* The writer refused the introducer. */
        return(FALSE);
    }

    /* Left and top edge at the origin, then the frame's size. */
    if (!BYTEW_WriteU16LE(bwOut, 0) ||
        !BYTEW_WriteU16LE(bwOut, 0) ||
        !BYTEW_WriteU16LE(bwOut, iWidth) ||
        !BYTEW_WriteU16LE(bwOut, iHeight))
    {   /* The writer refused the frame's position or size. */
        return(FALSE);
    }

    /* The packed byte: no local table, not interlaced, not sorted. */
    if (!BYTEW_WriteU8(bwOut, 0))
    {   /* The writer refused the packed byte. */
        return(FALSE);
    }

    /* The image descriptor written. */
    return(TRUE);
}

/*------------------------------------------------------------------------------*/
/*  ADAPTIVE QUANTISATION                                                       */
/*                                                                              */
/*  Transcoded from gif-h (charlietangora/gif-h, commit 70b64528),              */
/*  its GifSplitPalette / GifMakePalette / GifGetClosestPaletteColor            */
/*  / GifDitherImage / GifThresholdImage group; the file header gives           */
/*  its licence and why it was chosen.  Structure and variable roles            */
/*  are kept so this can be diffed against the source when it                   */
/*  misbehaves.  NOTHING IN THIS LIBRARY REACHES THE QUANTISER: only the        */
/*  encoders call it, and nothing in this library calls the encoders.           */
/*                                                                              */
/*  NOTHING HERE CALLS ITSELF, where gif-h's three tree routines do.            */
/*  GIF_QuantPartitionByMedian is a loop over the narrowing range:              */
/*  gif-h's version recurses into the side holding its target, with             */
/*  whatever value sits there as the pivot, so its depth would depend           */
/*  on the pixels and could grow with their count, exhausting the call          */
/*  stack.  The loop uses constant stack space, as the LZW prefix walk          */
/*  does.  GIF_QuantSplitPalette and GIF_FindClosestPaletteColor                */
/*  walk the tree from explicit stacks of GIF_QUANT_STACK_DEPTH                 */
/*  entries, visiting its nodes in the order gif-h's recursion does,            */
/*  so the same image gives the same palette and each pixel the same            */
/*  entry.                                                                      */
/*                                                                              */
/*  THREE DEVIATIONS FROM THE SOURCE: GIF_QuantSwapPixels's alpha, in           */
/*  this file's header, the median partition's loop, and the tree's             */
/*  two walks, above.                                                           */
/*------------------------------------------------------------------------------*/

/*------------------------------------------------------------------------------*/
/* GIF_QuantSwapPixels:                                                         */
/*                                                                              */
/* Exchanges two pixels in the destroyable scratch copy.                        */
/*                                                                              */
/* gif-h reads the SECOND pixel's alpha from the FIRST pixel here;              */
/* this file does not (see this file's header).                                 */
/*                                                                              */
/* Arguments:                                                                   */
/*     mbufIo : The scratch image, four bytes per pixel.  A null pointer is     */
/*              refused.                                                        */
/*     iPixA  : Index of the first pixel, in PIXELS not bytes.                  */
/*     iPixB  : Index of the second.  A pixel outside the buffer is refused.    */
/*                                                                              */
/* Returns:                                                                     */
/*     int    : TRUE when the two pixels were exchanged in place; FALSE when    */
/*              the buffer is null or a pixel lies outside it.                  */
/*------------------------------------------------------------------------------*/

int GIF_QuantSwapPixels(IMG_strctBytes mbufIo, int iPixA, int iPixB)
{
    uint8_t *pIo;
    int iArrayLength;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pIo = mbufIo.IMGBY_pData;
    iArrayLength = mbufIo.IMGBY_iCount;

    /* The buffer and both pixel indices checked first. */
    if (pIo == NULL ||
        iPixA < 0 ||
        iPixB < 0 ||
        iArrayLength < 4 ||
        iPixA > (iArrayLength - 4) / 4 ||
        iPixB > (iArrayLength - 4) / 4)
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    /* Both pixels lie inside the array: the exchange itself. */
    Gif_QuantSwapPixelsAt(pIo, iPixA, iPixB);

    /* The two pixels exchanged. */
    return(TRUE);
}

/*------------------------------------------------------------------------------*/
/* Gif_QuantSwapPixelsAt:                                                       */
/*                                                                              */
/* GIF_QuantSwapPixels's exchange without its entry test, for the two           */
/* partitions, which call it for nearly every pixel they move: every index they */
/* pass lies in a range their own entry test has already held inside the        */
/* array, so the public function's six tests would only repeat it.              */
/*                                                                              */
/* Arguments:                                                                   */
/*     arrIo  : The scratch image, four bytes per pixel.                        */
/*     iPixA  : Index of the first pixel, in PIXELS not bytes, inside arrIo.    */
/*     iPixB  : Index of the second, likewise.                                  */
/*                                                                              */
/* Returns:                                                                     */
/*     void : arrIo is modified in place; nothing here can fail.                */
/*------------------------------------------------------------------------------*/

static void Gif_QuantSwapPixelsAt(uint8_t arrIo[], int iPixA, int iPixB)
{
    uint8_t bRedA;
    uint8_t bGreenA;
    uint8_t bBlueA;
    uint8_t bAlphaA;

    /* Pixel A's four samples set aside.  B's alpha is read from B below,   */
    /* where gif-h reads A's (the file header's deviation).                 */
    bRedA   = arrIo[(iPixA * 4)];
    bGreenA = arrIo[(iPixA * 4) + 1];
    bBlueA  = arrIo[(iPixA * 4) + 2];
    bAlphaA = arrIo[(iPixA * 4) + 3];

    /* Pixel B copied over A. */
    arrIo[(iPixA * 4)]     = arrIo[(iPixB * 4)];
    arrIo[(iPixA * 4) + 1] = arrIo[(iPixB * 4) + 1];
    arrIo[(iPixA * 4) + 2] = arrIo[(iPixB * 4) + 2];
    arrIo[(iPixA * 4) + 3] = arrIo[(iPixB * 4) + 3];

    /* The saved A over B, completing the exchange. */
    arrIo[(iPixB * 4)]     = bRedA;
    arrIo[(iPixB * 4) + 1] = bGreenA;
    arrIo[(iPixB * 4) + 2] = bBlueA;
    arrIo[(iPixB * 4) + 3] = bAlphaA;
}

/*------------------------------------------------------------------------------*/
/* GIF_QuantPartition:                                                          */
/*                                                                              */
/* One quicksort partition step over a half-open pixel range, keyed             */
/* on a single color axis.                                                      */
/*                                                                              */
/* THE ALTERNATING "split" FLAG IS NOT DECORATION.  Pixels EQUAL to             */
/* the pivot are sent left and right alternately rather than all one            */
/* way, which keeps the partition balanced on an image with a large             */
/* flat region.  Sending every equal pixel one way could make repeated median   */
/* partitions remove only one pixel at a time, giving quadratic work on a flat  */
/* range.                                                                       */
/*                                                                              */
/* Arguments:                                                                   */
/*     mbufIo   : The scratch image, four bytes per pixel.  A null pointer is   */
/*                refused.                                                      */
/*     iLeft    : First pixel of the range.                                     */
/*     iRight   : One past the last pixel of the range.  A range outside the    */
/*                buffer is refused.                                            */
/*     iElt     : The axis to compare on: 0 red, 1 green, 2 blue; another is    */
/*                refused.                                                      */
/*     iPivot   : The value to partition around.                                */
/*                                                                              */
/* Returns:                                                                     */
/*     int      : The boundary after the values below the pivot and the equals  */
/*                sent left; -1 when an argument is refused.                    */
/*------------------------------------------------------------------------------*/

int GIF_QuantPartition(IMG_strctBytes mbufIo, int iLeft, int iRight, int iElt, int iPivot)
{
    uint8_t *pIo;
    int iArrayLength;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pIo = mbufIo.IMGBY_pData;
    iArrayLength = mbufIo.IMGBY_iCount;

    /* The buffer, the range and the axis checked first. */
    if (pIo == NULL ||
        iArrayLength < 0 ||
        iLeft < 0 ||
        iRight < iLeft ||
        iRight > iArrayLength / 4 ||
        iElt < 0 ||
        iElt > 2)
    {   /* Refused before any array is indexed. */
        return(-1);
    }

    /* The range lies inside the array: the partition itself. */
    return(Gif_QuantPartitionAt(pIo, iLeft, iRight, iElt, iPivot));
}

/*------------------------------------------------------------------------------*/
/* Gif_QuantPartitionAt:                                                        */
/*                                                                              */
/* GIF_QuantPartition's step without its entry test, for                        */
/* GIF_QuantPartitionByMedian, which runs it once a narrowing on a range its    */
/* own entry test has already held inside the array (the parked pivot's slot    */
/* left out), with an axis it has already checked.  Its swaps go through        */
/* Gif_QuantSwapPixelsAt for the same reason: i and the store index both stay   */
/* inside [iLeft, iRight).                                                      */
/*                                                                              */
/* Arguments:                                                                   */
/*     arrIo  : The scratch image, four bytes per pixel.                        */
/*     iLeft  : First pixel of the range, inside arrIo.                         */
/*     iRight : One past the last pixel of the range, inside arrIo.             */
/*     iElt   : The axis to compare on: 0 red, 1 green, 2 blue.                 */
/*     iPivot : The value to partition around.                                  */
/*                                                                              */
/* Returns:                                                                     */
/*     int    : The boundary after the values below the pivot and the equals    */
/*              sent left, from iLeft to iRight; it cannot fail.                */
/*------------------------------------------------------------------------------*/

static int Gif_QuantPartitionAt(uint8_t arrIo[], int iLeft, int iRight, int iElt, int iPivot)
{
    int iStore;
    int iValue;
    int bSplit;
    int i;

    /* The left part starts empty, and the first equal pixel goes right. */
    iStore = iLeft;
    bSplit = FALSE;

    for (i = iLeft; i < iRight; i++)
    {   /* One pixel per iteration; only the one axis is compared. */
        iValue = (int)arrIo[(i * 4) + iElt];

        if (iValue < iPivot)
        {   /* Below the pivot: it belongs on the left. */
            Gif_QuantSwapPixelsAt(arrIo, i, iStore);

            /* The next selected pixel belongs in the following left-hand slot. */
            iStore = iStore + 1;
        }
        else if (iValue == iPivot)
        {   /* Exactly the pivot: alternate, so a flat region does   */
            /* not all pile up on one side.                          */
            if (bSplit)
            {   /* This one's turn to go left. */
                Gif_QuantSwapPixelsAt(arrIo, i, iStore);

                /* The next selected pixel belongs in the following left-hand   */
                /* slot.                                                        */
                iStore = iStore + 1;
            }

            /* The next equal pixel takes the other side. */
            bSplit = !bSplit;
        }
    }

    /* Everything below iStore is below the pivot or an equal sent left. */
    return(iStore);
}

/*------------------------------------------------------------------------------*/
/* GIF_QuantPartitionByMedian:                                                  */
/*                                                                              */
/* An INCOMPLETE sort that puts the pixel at iNeededCenter where it             */
/* would be if the range were sorted on one axis, with everything               */
/* smaller before it and everything larger after.                               */
/*                                                                              */
/* IT ONLY SORTS THE HALF THAT CONTAINS THE TARGET, which is why it             */
/* is a quickselect rather than a quicksort: after each partition               */
/* only the side holding iNeededCenter is partitioned further.  A               */
/* full sort would cost more and the palette build does not need one            */
/* -- all it wants is the median to split at.  Written as a loop over           */
/* the narrowing range, where gif-h recurses, so it needs no stack              */
/* however many steps the pixels' arrangement takes.                            */
/*                                                                              */
/* Arguments:                                                                   */
/*     mbufIo        : The scratch image, four bytes per pixel.  A null         */
/*                     pointer is refused.                                      */
/*     iLeft         : First pixel of the range.                                */
/*     iRight        : One past the last pixel.  A range outside the buffer     */
/*                     is refused.                                              */
/*     iCom          : The axis to sort on, 0 to 2; another is refused.         */
/*     iNeededCenter : The index whose sorted occupant is wanted; outside a     */
/*                     non-empty range it is refused.                           */
/*                                                                              */
/* Returns:                                                                     */
/*     int           : TRUE when the target is in its sorted place, the range   */
/*                     reordered around it; FALSE when an argument is refused.  */
/*------------------------------------------------------------------------------*/

int GIF_QuantPartitionByMedian(IMG_strctBytes mbufIo, int iLeft, int iRight,
    int iCom, int iNeededCenter)
{
    uint8_t *pIo;
    int iArrayLength;
    int iPivotValue;
    int iPivotIndex;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pIo = mbufIo.IMGBY_pData;
    iArrayLength = mbufIo.IMGBY_iCount;

    /* The buffer, the range, the axis and the target checked first. */
    if (pIo == NULL ||
        iArrayLength < 0 ||
        iLeft < 0 ||
        iRight < iLeft ||
        iRight > iArrayLength / 4 ||
        iCom < 0 ||
        iCom > 2 ||
        (iRight > iLeft &&
        (iNeededCenter < iLeft ||
        iNeededCenter >= iRight)))
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    while (iLeft < (iRight - 1))
    {   /* One partition per iteration of the range still holding the   */
        /* target, while it holds more than one pixel; each narrows     */
        /* the range to the side holding iNeededCenter, where gif-h     */
        /* recurses into that side.                                     */

        /* The target's own value is the pivot, parked at the range's   */
        /* end while the rest is partitioned around it.                 */
        iPivotValue = (int)pIo[(iNeededCenter * 4) + iCom];

        /* Parked, through the unchecked exchange: the entry test above holds   */
        /* the range, and so iNeededCenter and iRight - 1, inside the array.    */
        Gif_QuantSwapPixelsAt(pIo, iNeededCenter, iRight - 1);

        /* Exclude the parked pivot from the partition that selects its final   */
        /* slot; the narrowed range is inside the checked one, so the           */
        /* unchecked step serves, and its answer lies in [iLeft, iRight - 1].   */
        iPivotIndex = Gif_QuantPartitionAt(pIo, iLeft, iRight - 1, iCom, iPivotValue);

        /* The pivot goes to the place the partition left for it. */
        Gif_QuantSwapPixelsAt(pIo, iPivotIndex, iRight - 1);

        if (iPivotIndex == iNeededCenter)
        {   /* The pivot landed on the target's place: it is where a   */
            /* sort would put it, and nothing more is needed.          */
            break;
        }

        if (iPivotIndex > iNeededCenter)
        {   /* The target is in the left part; only that side needs   */
            /* sorting further.                                       */
            iRight = iPivotIndex;
        }
        else
        {   /* The target is in the right part. */
            iLeft = iPivotIndex + 1;
        }
    }

    /* The target pixel is where a sort would put it. */
    return(TRUE);
}

/*------------------------------------------------------------------------------*/
/* GIF_QuantPartitionByMean:                                                    */
/*                                                                              */
/* Partitions around a GIVEN value rather than around the median, and           */
/* reports where the split fell.                                                */
/*                                                                              */
/* WHY THE PALETTE BUILDER EVER WANTS THIS instead of the median: a             */
/* median split on an image that is 99 percent sky puts almost every            */
/* subdivision inside the sky and spends the whole palette on shades            */
/* of blue, throwing away every rare color in the picture.  When the            */
/* median turns out to be very lopsided within the axis's range,                */
/* splitting at the RANGE's midpoint instead preserves those rare               */
/* colors at some cost to the common ones.  See the unbalance test              */
/* in Gif_QuantSplitNode. The range's last pixel takes no part,                 */
/* as in gif-h, and so stays on the right whatever its value.                   */
/*                                                                              */
/* Arguments:                                                                   */
/*     mbufIo      : The scratch image, four bytes per pixel.  A null pointer   */
/*                   is refused.                                                */
/*     iLeft       : First pixel of the range.                                  */
/*     iRight      : One past the last pixel.  A range outside the buffer is    */
/*                   refused.                                                   */
/*     iCom        : The axis to compare on, 0 to 2; another is refused.        */
/*     iNeededMean : The value to partition around.                             */
/*                                                                              */
/* Returns:                                                                     */
/*     int         : Where the split fell; -1 when an argument is refused.      */
/*------------------------------------------------------------------------------*/

int GIF_QuantPartitionByMean(IMG_strctBytes mbufIo, int iLeft, int iRight, int iCom,
    int iNeededMean)
{
    uint8_t *pIo;
    int iArrayLength;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pIo = mbufIo.IMGBY_pData;
    iArrayLength = mbufIo.IMGBY_iCount;

    /* The buffer, the range and the axis checked first. */
    if (pIo == NULL ||
        iArrayLength < 0 ||
        iLeft < 0 ||
        iRight < iLeft ||
        iRight > iArrayLength / 4 ||
        iCom < 0 ||
        iCom > 2)
    {   /* Refused before any array is indexed. */
        return(-1);
    }

    if (iLeft < (iRight - 1))
    {   /* More than one pixel: a real partition. */
        return(GIF_QuantPartition(IMG_Bytes(pIo, iArrayLength), iLeft, iRight - 1, iCom, iNeededMean));
    }

    /* Nothing to divide, so the split is at the start of the range. */
    return(iLeft);
}

/*------------------------------------------------------------------------------*/
/* GIF_QuantSplitPalette:                                                       */
/*                                                                              */
/* Builds the palette and its tree by the median split: a block of              */
/* pixels divided along its widest color axis, each half divided                */
/* again, and what reaches the bottom usually averaged into an entry,           */
/* with componentwise extreme entries for dithering -- the quantiser.           */
/* Gif_QuantSplitNode does one node's work; this walks the tree.                */
/*                                                                              */
/* THE WALK IS A LOOP OVER AN EXPLICIT STACK, not a recursion: the              */
/* nodes still to split wait on a stack of GIF_QUANT_STACK_DEPTH                */
/* entries, and an interior node's two halves are pushed right half             */
/* first, so the left half is split before the right, the order                 */
/* gif-h's recursion follows.  Each node owns its own pixels and its            */
/* own palette and tree entries, so the order could change nothing              */
/* in the result; it is kept so the two read alike.                             */
/*                                                                              */
/* Arguments:                                                                   */
/*     mbufIo      : The scratch image, reordered in place.  A null pointer is  */
/*                   refused.                                                   */
/*     iOffset     : First pixel of the starting node's block, in               */
/*                   PIXELS.                                                    */
/*     iNumPixels  : How many pixels the starting node is given.  A block       */
/*                   outside the buffer is refused.                             */
/*     iTreeNode   : The starting node's heap index; callers pass 1,            */
/*                   the root.                                                  */
/*     iTreeLevel  : The starting node's depth; callers pass 0.                 */
/*     bForDither  : TRUE pins componentwise extrema of selected leaf           */
/*                   buckets; Gif_QuantSplitNode explains the choice.           */
/*     palIo       : The palette being filled in.  A null pointer, or one       */
/*                   whose tables do not match its entry count, is refused.     */
/*                                                                              */
/* Returns:                                                                     */
/*     int         : TRUE when the palette and its tree are built, the image    */
/*                   reordered in place; FALSE when an argument is refused or   */
/*                   a split fails, leaving the palette part-built.  The walk's */
/*                   stack is on the call's stack.                              */
/*------------------------------------------------------------------------------*/

int GIF_QuantSplitPalette(IMG_strctBytes mbufIo, int iOffset, int iNumPixels,
    int iTreeNode, int iTreeLevel, int bForDither, GIFQ_strctQuantPalette *palIo)
{
    uint8_t *pIo;
    int iArrayLength;
    int iSplit;
    int aiStackOffset[GIF_QUANT_STACK_DEPTH];
    int aiStackPixels[GIF_QUANT_STACK_DEPTH];
    int aiStackNode[GIF_QUANT_STACK_DEPTH];
    int aiStackLevel[GIF_QUANT_STACK_DEPTH];
    int iTop;
    int iNodeOffset;
    int iNodePixels;
    int iNode;
    int iLevel;
    int iSubPixelsA;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pIo = mbufIo.IMGBY_pData;
    iArrayLength = mbufIo.IMGBY_iCount;

    /* The buffer, the palette, the starting block and the starting node   */
    /* checked first.                                                      */
    if (pIo == NULL ||
        iArrayLength < 0 ||
        !Gif_ValidPalette(palIo) ||
        iOffset < 0 ||
        iNumPixels < 0 ||
        iOffset > iArrayLength / 4 ||
        iNumPixels > iArrayLength / 4 - iOffset ||
        iTreeNode < 1 ||
        iTreeNode >= 2 * palIo->GIFQ_iEntries ||
        iTreeLevel < 0 ||
        iTreeLevel > GIF_ENCODE_MAX_WIDTH)
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    /* The stack of nodes still to split is four parallel arrays, one       */
    /* entry per waiting node, on this call's stack: the walk runs once     */
    /* per palette, so it is not worth keeping on the palette.  It starts   */
    /* with the node the caller names.                                      */
    aiStackOffset[0] = iOffset;
    aiStackPixels[0] = iNumPixels;
    aiStackNode[0]   = iTreeNode;
    aiStackLevel[0]  = iTreeLevel;
    iTop             = 1;

    while (iTop > 0)
    {   /* One node per iteration: the newest on the stack. */

        /* Take it off the stack. */
        iTop        = iTop - 1;
        iNodeOffset = aiStackOffset[iTop];
        iNodePixels = aiStackPixels[iTop];
        iNode       = aiStackNode[iTop];
        iLevel      = aiStackLevel[iTop];

        /* Its work.  A leaf or an empty block is finished there and   */
        /* pushes nothing.                                             */
        iSplit = Gif_QuantSplitNode(IMG_Bytes(pIo, iArrayLength), iNodeOffset, iNodePixels, iNode,
            iLevel, bForDither, palIo, &iSubPixelsA);

        if (iSplit < 0)
        {   /* The node's split was refused: the build fails here, which   */
            /* is not the same as a finished leaf.                         */
            return(FALSE);
        }

        /* A leaf or an empty block pushes nothing; an interior node pushes   */
        /* its two halves, in gif-h's order.                                  */
        if (iSplit)
        {   /* An interior node, split: its first iSubPixelsA pixels    */
            /* are the left child's block and the rest the right's.     */
            /* The right is pushed FIRST, so the left comes off next.   */
            if (iTop > GIF_QUANT_STACK_DEPTH - 2)
            {   /* A guard: a tree within the checked depth always fits   */
                /* the stack.                                             */
                return(FALSE);
            }

            /* The right half pushed first, so the left is visited next. */
            aiStackOffset[iTop] = iNodeOffset + iSubPixelsA;
            aiStackPixels[iTop] = iNodePixels - iSubPixelsA;
            aiStackNode[iTop]   = (iNode * 2) + 1;
            aiStackLevel[iTop]  = iLevel + 1;
            iTop                = iTop + 1;

            /* Then the left half, on top. */
            aiStackOffset[iTop] = iNodeOffset;
            aiStackPixels[iTop] = iSubPixelsA;
            aiStackNode[iTop]   = iNode * 2;
            aiStackLevel[iTop]  = iLevel + 1;
            iTop                = iTop + 1;
        }
    }

    /* Every node is split or filled: the palette and its tree are built. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Gif_QuantSplitNode:                                                        */
/*                                                                            */
/* One node of GIF_QuantSplitPalette's split: a LEAF averages its pixels      */
/* or pins a dither extreme into its palette entry, and an                    */
/* INTERIOR node divides its pixels along their widest color axis             */
/* and records the split, leaving its two halves for the walk to              */
/* take next.                                                                 */
/*                                                                            */
/* HOW IT WORKS, because the heap indexing makes it terse.  Node 1 is         */
/* the root and sees every pixel.  Each interior node measures the            */
/* range of red, green and blue among the pixels it was given, picks          */
/* the WIDEST of the three, usually partitions about its median, with the     */
/* midpoint escape described below, and hands each half to a child.  After    */
/* iBitDepth levels the node number reaches 1 << iBitDepth, which is a LEAF,  */
/* and the pixels that arrived there supply an average or a dither extreme.   */
/* So the palette is drawn from 2^bitDepth adaptively chosen groups of        */
/* pixels, an empty leaf keeping zero.                                        */
/*                                                                            */
/* THE UNBALANCE ESCAPE, and it is the cleverest thing in gif-h.  A           */
/* median split follows the pixel COUNT, so a picture that is mostly          */
/* sky subdivides the sky over and over and spends its whole palette          */
/* there.  When the median sits far from the middle of the axis's             */
/* RANGE, this splits at the range's midpoint instead, which                  */
/* preserves rare colors.  The threshold 1536 >> treeLevel tightens           */
/* with depth, and the unbalance can be 255 at most, so the escape            */
/* cannot fire at the top three levels (1536, 768, 384) and fires             */
/* more readily the deeper the node.  gif-h gives no reason for the           */
/* figure.                                                                    */
/*                                                                            */
/* THE RESERVED-INDEX SPECIAL CASE IS OURS TO CONTROL, and this is            */
/* a deliberate adaptation of gif-h.  gif-h reserves palette                  */
/* entry 0 as transparent UNCONDITIONALLY, because its whole                  */
/* inter-frame delta scheme marks unchanged pixels transparent -- so          */
/* it forces the node whose children are entries 0 and 1 to give ALL          */
/* its pixels to entry 1, leaving entry 0 free.  Right for an                 */
/* animation; for a still image it silently costs a color.  Here it           */
/* happens only when the caller's GIFOPT_iTransparency, or the image          */
/* itself, actually asked for a reserved index.                               */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufIo       : The scratch image, reordered in place.                  */
/*     iOffset      : First pixel of this node's block, in PIXELS.            */
/*     iNumPixels   : How many pixels this node was given.                    */
/*     iTreeNode    : This node's heap index; 1 is the root.                  */
/*     iTreeLevel   : Depth, 0 at the root, used by the unbalance             */
/*                    threshold.                                              */
/*     bForDither   : TRUE pins componentwise extrema of selected leaf        */
/*                    buckets; see the note inside.                           */
/*     palIo        : The palette being filled in.                            */
/*     piSubPixelsA : Receives an interior node's left-half count, the first  */
/*                    that many of its pixels; 0 for a finished leaf or an    */
/*                    empty block; unspecified when refused.  A null pointer  */
/*                    is refused.                                             */
/*                                                                            */
/* Returns:                                                                   */
/*     int          : 1 for an interior node whose two halves are split next; */
/*                    0 for a finished leaf or an empty block; -1 when        */
/*                    piSubPixelsA is null or a partition is refused.  The    */
/*                    palette and the image may already be modified.          */
/*----------------------------------------------------------------------------*/

static int Gif_QuantSplitNode(IMG_strctBytes mbufIo, int iOffset, int iNumPixels,
    int iTreeNode, int iTreeLevel, int bForDither, GIFQ_strctQuantPalette *palIo,
    int *piSubPixelsA)
{
    uint8_t *pIo;
    int iArrayLength;
    int iSplitAt;
    int iEntries;
    int iEntry;
    int iMinRed;
    int iMaxRed;
    int iMinGreen;
    int iMaxGreen;
    int iMinBlue;
    int iMaxBlue;
    int iValue;
    int iSplitCom;
    int iRangeMin;
    int iRangeMax;
    int iSplitValue;
    int iUnbalance;
    int64_t lRed;
    int64_t lGreen;
    int64_t lBlue;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pIo = mbufIo.IMGBY_pData;
    iArrayLength = mbufIo.IMGBY_iCount;

    /* The output pointer checked first; the walk has checked the rest. */
    if (piSubPixelsA == NULL)
    {   /* Refused before any array is indexed. */
        return(-1);
    }

    /* Nothing is split until an interior node below says so. */
    (*piSubPixelsA) = 0;

    if (iNumPixels == 0)
    {   /* An empty block contributes no color, and averaging over   */
        /* zero pixels would divide by zero.                         */
        return(FALSE);
    }

    /* Nodes from this number up are the leaves. */
    iEntries = palIo->GIFQ_iEntries;

    if (iTreeNode >= iEntries)
    {   /* A LEAF: this node IS a palette entry, and the pixels that   */
        /* reached it are the colors it has to represent.              */
        iEntry = iTreeNode - iEntries;

        if (bForDither)
        {   /* DITHERING NEEDS THE EXTREMES PRESENT, and this is the          */
            /* reason rather than a preference.  Floyd-Steinberg              */
            /* pushes each pixel's rounding error into its unwritten          */
            /* neighbours; if the palette holds nothing as dark as            */
            /* the darkest region of the image, every pixel there is          */
            /* quantised upward, the error accumulates in one                 */
            /* direction with nothing to discharge it, and the result         */
            /* is a visible band or a swirl rather than noise.  So            */
            /* the first real entry is pinned to the per-channel minimum of   */
            /* the pixels its own leaf holds, and the last to its leaf's      */
            /* per-channel maximum -- the darkest and lightest in each        */
            /* channel at the split's two ends, which need not be a color     */
            /* the image actually has.                                        */
            if (iEntry == palIo->GIFQ_iFirstEntry)
            {   /* The darkest color in this block, per channel: each   */
                /* starts at the top so the first pixel replaces it.    */
                iMinRed   = 255;
                iMinGreen = 255;
                iMinBlue  = 255;

                for (i = 0; i < iNumPixels; i++)
                {   /* One pixel per iteration. */
                    iValue = (int)pIo[((iOffset + i) * 4)];

                    if (iValue < iMinRed)
                    {   /* A new darkest red. */
                        iMinRed = iValue;
                    }

                    iValue = (int)pIo[((iOffset + i) * 4) + 1];

                    if (iValue < iMinGreen)
                    {   /* A new darkest green. */
                        iMinGreen = iValue;
                    }

                    iValue = (int)pIo[((iOffset + i) * 4) + 2];

                    if (iValue < iMinBlue)
                    {   /* A new darkest blue. */
                        iMinBlue = iValue;
                    }
                }

                /* The entry pinned, and this leaf is finished. */
                palIo->GIFQ_pRed[iEntry]   = (uint8_t)iMinRed;
                palIo->GIFQ_pGreen[iEntry] = (uint8_t)iMinGreen;
                palIo->GIFQ_pBlue[iEntry]  = (uint8_t)iMinBlue;

                /* A finished leaf: no split. */
                return(FALSE);
            }

            if (iEntry == (iEntries - 1))
            {   /* The lightest color in this block, per channel: each   */
                /* starts at zero so the first pixel replaces it.        */
                iMaxRed   = 0;
                iMaxGreen = 0;
                iMaxBlue  = 0;

                for (i = 0; i < iNumPixels; i++)
                {   /* One pixel per iteration. */
                    iValue = (int)pIo[((iOffset + i) * 4)];

                    if (iValue > iMaxRed)
                    {   /* A new lightest red. */
                        iMaxRed = iValue;
                    }

                    iValue = (int)pIo[((iOffset + i) * 4) + 1];

                    if (iValue > iMaxGreen)
                    {   /* A new lightest green. */
                        iMaxGreen = iValue;
                    }

                    iValue = (int)pIo[((iOffset + i) * 4) + 2];

                    if (iValue > iMaxBlue)
                    {   /* A new lightest blue. */
                        iMaxBlue = iValue;
                    }
                }

                /* The entry pinned, and this leaf is finished. */
                palIo->GIFQ_pRed[iEntry]   = (uint8_t)iMaxRed;
                palIo->GIFQ_pGreen[iEntry] = (uint8_t)iMaxGreen;
                palIo->GIFQ_pBlue[iEntry]  = (uint8_t)iMaxBlue;

                /* A finished leaf: no split. */
                return(FALSE);
            }
        }

        /* THE ORDINARY LEAF: the average of the subcube.  Summed in       */
        /* 64 bits because summing 255 per pixel can exceed a 32-bit       */
        /* accumulator even within the accepted RGBA sample-count limit.   */
        lRed   = 0;
        lGreen = 0;
        lBlue  = 0;

        for (i = 0; i < iNumPixels; i++)
        {   /* One pixel per iteration. */
            lRed   = lRed + (int64_t)pIo[((iOffset + i) * 4)];
            lGreen = lGreen + (int64_t)pIo[((iOffset + i) * 4) + 1];
            lBlue  = lBlue + (int64_t)pIo[((iOffset + i) * 4) + 2];
        }

        /* Half the count added before dividing is integer rounding   */
        /* to nearest rather than truncation, which matters: a        */
        /* consistent downward bias across every entry would darken   */
        /* the whole image by up to one count.                        */
        lRed   = (lRed + (int64_t)(iNumPixels / 2)) / (int64_t)iNumPixels;
        lGreen = (lGreen + (int64_t)(iNumPixels / 2)) / (int64_t)iNumPixels;
        lBlue  = (lBlue + (int64_t)(iNumPixels / 2)) / (int64_t)iNumPixels;

        /* An average of bytes fits a byte. */
        palIo->GIFQ_pRed[iEntry]   = (uint8_t)lRed;
        palIo->GIFQ_pGreen[iEntry] = (uint8_t)lGreen;
        palIo->GIFQ_pBlue[iEntry]  = (uint8_t)lBlue;

        /* A finished leaf: no split. */
        return(FALSE);
    }

    /* AN INTERIOR NODE: find the axis with the widest spread. */
    iMinRed   = 255;
    iMaxRed   = 0;
    iMinGreen = 255;
    iMaxGreen = 0;
    iMinBlue  = 255;
    iMaxBlue  = 0;

    for (i = 0; i < iNumPixels; i++)
    {   /* One pixel per iteration, tracking six extremes. */
        iValue = (int)pIo[((iOffset + i) * 4)];

        if (iValue > iMaxRed)
        {   /* A new widest red, upward. */
            iMaxRed = iValue;
        }

        if (iValue < iMinRed)
        {   /* A new widest red, downward. */
            iMinRed = iValue;
        }

        iValue = (int)pIo[((iOffset + i) * 4) + 1];

        if (iValue > iMaxGreen)
        {   /* A new widest green, upward. */
            iMaxGreen = iValue;
        }

        if (iValue < iMinGreen)
        {   /* A new widest green, downward. */
            iMinGreen = iValue;
        }

        iValue = (int)pIo[((iOffset + i) * 4) + 2];

        if (iValue > iMaxBlue)
        {   /* A new widest blue, upward. */
            iMaxBlue = iValue;
        }

        if (iValue < iMinBlue)
        {   /* A new widest blue, downward. */
            iMinBlue = iValue;
        }
    }

    /* GREEN IS THE DEFAULT AND THE TESTS ARE ORDERED, not chained      */
    /* with else.  Blue displaces green only if strictly wider, and     */
    /* red displaces both only if strictly wider than each -- so ties   */
    /* resolve green, then blue, then red, deterministically.  The      */
    /* same image must always produce the same palette.                 */
    iSplitCom = 1;
    iRangeMin = iMinGreen;
    iRangeMax = iMaxGreen;

    if ((iMaxBlue - iMinBlue) > (iMaxGreen - iMinGreen))
    {   /* Blue spreads wider than green. */
        iSplitCom = 2;
        iRangeMin = iMinBlue;
        iRangeMax = iMaxBlue;
    }

    if ((iMaxRed - iMinRed) > (iMaxBlue - iMinBlue) &&
        (iMaxRed - iMinRed) > (iMaxGreen - iMinGreen))
    {   /* Red spreads wider than both. */
        iSplitCom = 0;
        iRangeMin = iMinRed;
        iRangeMax = iMaxRed;
    }

    /* The first half by count, and the value the median left at its    */
    /* boundary, which is where the node splits unless the test below   */
    /* moves it.                                                        */
    (*piSubPixelsA) = iNumPixels / 2;

    if (!GIF_QuantPartitionByMedian(IMG_Bytes(pIo, iArrayLength), iOffset, iOffset + iNumPixels,
        iSplitCom, iOffset + (*piSubPixelsA)))
    {   /* The median partition was refused: the node's split fails. */
        return(-1);
    }

    /* Use the selected median's axis value as the provisional split plane. */
    iSplitValue = (int)pIo[((iOffset + (*piSubPixelsA)) * 4) + iSplitCom];

    /* THE UNBALANCE ESCAPE described in this function's header. */
    iUnbalance = (iSplitValue - iRangeMin) - (iRangeMax - iSplitValue);

    if (iUnbalance < 0)
    {   /* Absolute value, spelled out rather than through a helper. */
        iUnbalance = -iUnbalance;
    }

    if (iUnbalance > (1536 >> (iTreeLevel & 31)))
    {   /* The median is far off the centre of the range, so split at   */
        /* the range's midpoint instead and keep the rare colors.       */
        iSplitValue = iRangeMin + ((iRangeMax - iRangeMin) / 2);

        /* The midpoint partition supplies an absolute boundary for the left count. */
        iSplitAt = GIF_QuantPartitionByMean(IMG_Bytes(pIo, iArrayLength), iOffset,
            iOffset + iNumPixels, iSplitCom, iSplitValue);

        if (iSplitAt < 0)
        {   /* The midpoint partition was refused, which is not the same   */
            /* as a left count of zero.                                    */
            return(-1);
        }

        /* Convert the absolute partition boundary into this node's left count. */
        (*piSubPixelsA) = iSplitAt - iOffset;
    }

    if (palIo->GIFQ_iFirstEntry > 0 && iTreeNode == (iEntries / 2))
    {   /* THE RESERVED INDEX.  This node's children are entries 0     */
        /* and 1, so giving it no left-hand pixels leaves entry 0      */
        /* empty and free to be the transparent index.  Done ONLY      */
        /* when an index is actually being reserved -- gif-h does it   */
        /* unconditionally and a still image pays a color for it.      */
        (*piSubPixelsA) = 0;
        iSplitValue = 0;
    }

    /* The node records where it split, for the search to use. */
    palIo->GIFQ_pSplitElt[iTreeNode]   = (uint8_t)iSplitCom;
    palIo->GIFQ_pSplitValue[iTreeNode] = (uint8_t)iSplitValue;

    /* Split: the first iSubPixelsA pixels are the left child's block   */
    /* and the rest the right's, each its child's to take from here.    */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* GIF_FindClosestPaletteColor:                                               */
/*                                                                            */
/* Walks the k-d tree to pick the palette entry nearest a wanted              */
/* color, improving the caller's running best rather than returning           */
/* an answer outright.  Gif_QuantSearchNode does one node's work; this walks  */
/* the tree.                                                                  */
/*                                                                            */
/* THE WALK IS A LOOP OVER AN EXPLICIT STACK, not a recursion, and it         */
/* keeps gif-h's recursive order and its prune exactly.  An interior          */
/* node's far side is pushed FIRST, with the color's distance to the          */
/* node's plane, and its near side on top, so the near side's whole           */
/* subtree is searched before the far side comes off -- and only then         */
/* is the far side tested against the best distance found by that             */
/* moment, as gif-h's recursion tests it on coming back from the near         */
/* side.  The stack is the palette's own (GIFQ_piSearchNode and               */
/* GIFQ_piSearchDist), made on its first search, since this runs              */
/* once per pixel and a stack made per call would be an allocation            */
/* per pixel.                                                                 */
/*                                                                            */
/* THE DISTANCE IS L1 -- the sum of the three absolute channel                */
/* differences -- and not Euclidean.  That is gif-h's choice kept:            */
/* it needs no multiplies, and the pruning test below is only valid           */
/* for a metric where crossing a split plane costs at least the               */
/* distance to it, which L1 satisfies exactly.                                */
/*                                                                            */
/* THE SEARCH IS APPROXIMATE.  It descends to the near side of each           */
/* split, then visits the far side only if the best distance so far           */
/* exceeds the distance to the plane.  That is the standard                   */
/* exact-search prune -- but it is only sound when every leaf's color         */
/* lies on its own side of every ancestor's plane, and here it need           */
/* not: the mean partition leaves its last pixel on the right regardless of   */
/* value, and an empty leaf keeps a zero color.  Averaging correctly bounded  */
/* pixels alone would preserve their bounds.  So this can miss a nearer       */
/* entry; the file header gives how often.                                    */
/*                                                                            */
/* ANY WANTED COLOR IS TAKEN, and each channel is clamped into 0..255         */
/* before anything is measured.  Under L1 that changes no entry's rank:       */
/* for a channel past 255 every entry's difference grows by the same          */
/* overshoot, and below 0 likewise, so the entry nearest the clamped          */
/* color is the entry nearest the wanted one.  What the clamp buys is a       */
/* bound -- no distance measured can pass 765 -- so the callers'              */
/* GIF_QUANT_WORST_DIFF is beaten by any entry, however far the dither's      */
/* error has carried the color, and no subtraction or sum can wrap,           */
/* however extreme the query.                                                 */
/*                                                                            */
/* Arguments:                                                                 */
/*     palIn      : The palette and its tree.  A null pointer, or one whose   */
/*                  tables do not match its entry count, is refused.          */
/*     iRed       : Wanted red, any int; the dither hands over values         */
/*                  past 0..255 deliberately, and they are clamped here.      */
/*     iGreen     : Wanted green, likewise.                                   */
/*     iBlue      : Wanted blue, likewise.                                    */
/*     piBestInd  : Running best entry; improved in place.  A null pointer    */
/*                  is refused, as for the next.                              */
/*     piBestDiff : Running best distance; improved in place.                 */
/*     iTreeRoot  : Node to search from; callers pass 1, the root.  A node    */
/*                  outside the tree is refused.                              */
/*                                                                            */
/* Returns:                                                                   */
/*     int        : TRUE when the search ran, the running best improved       */
/*                  where an entry was nearer; FALSE when an argument is      */
/*                  refused or the search stack cannot be made.               */
/*----------------------------------------------------------------------------*/

int GIF_FindClosestPaletteColor(GIFQ_strctQuantPalette *palIn, int iRed, int iGreen, int iBlue,
    int *piBestInd, int *piBestDiff, int iTreeRoot)
{
    int *aiNode;
    int *aiDist;
    int iTop;
    int iNode;
    int iPlaneDist;
    int iNearNode;
    int iFarNode;
    int iFarDist;

    /* The palette and the starting node checked first. */
    if (!Gif_ValidPalette(palIn) || iTreeRoot < 1 || iTreeRoot >= 2 * palIn->GIFQ_iEntries)
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    /* And the two running-best pointers, before either is read. */
    if (piBestInd == NULL || piBestDiff == NULL)
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    /* The wanted color clamped into the range every entry lies in,   */
    /* one channel and one side at a time (this function's header     */
    /* says why no entry's rank moves).                               */
    if (iRed < 0)
    {   /* Below the range: measured from 0. */
        iRed = 0;
    }
    else if (iRed > UINT8_MAX)
    {   /* Above the range: measured from 255. */
        iRed = UINT8_MAX;
    }

    if (iGreen < 0)
    {   /* Below the range: measured from 0. */
        iGreen = 0;
    }
    else if (iGreen > UINT8_MAX)
    {   /* Above the range: measured from 255. */
        iGreen = UINT8_MAX;
    }

    if (iBlue < 0)
    {   /* Below the range: measured from 0. */
        iBlue = 0;
    }
    else if (iBlue > UINT8_MAX)
    {   /* Above the range: measured from 255. */
        iBlue = UINT8_MAX;
    }

    if (palIn->GIFQ_piSearchNode == NULL)
    {   /* This palette's first search: its stack is made now and   */
        /* kept for every search after it, one per pixel.           */
        if (!Gif_AllocateIntVector(&palIn->GIFQ_piSearchNode,
            &palIn->GIFQ_iSearchNodeLength,
            &palIn->GIFQ_bOwnSearchNode,
            GIF_QUANT_STACK_DEPTH, sizeof(int)) ||
            !Gif_AllocateIntVector(&palIn->GIFQ_piSearchDist,
            &palIn->GIFQ_iSearchDistLength,
            &palIn->GIFQ_bOwnSearchDist,
            GIF_QUANT_STACK_DEPTH, sizeof(int)))
        {   /* No memory for the search stack: FALSE.  A half made stays   */
            /* the palette's, freed by its release.                        */
            return(FALSE);
        }
    }

    /* A caller's palette may carry a search stack of its own; made here   */
    /* or given, both halves must hold the full depth.                     */
    if (palIn->GIFQ_piSearchDist == NULL ||
        palIn->GIFQ_iSearchNodeLength < GIF_QUANT_STACK_DEPTH ||
        palIn->GIFQ_iSearchDistLength < GIF_QUANT_STACK_DEPTH)
    {   /* A half missing or short: refused before either is written. */
        return(FALSE);
    }

    /* The two halves of each stack entry: the node, and the   */
    /* distance its visit waits on.                            */
    aiNode = palIn->GIFQ_piSearchNode;
    aiDist = palIn->GIFQ_piSearchDist;

    /* The search starts at the node the caller names, visited   */
    /* whatever the best so far.                                 */
    aiNode[0] = iTreeRoot;
    aiDist[0] = GIF_QUANT_VISIT_ALWAYS;
    iTop      = 1;

    while (iTop > 0)
    {   /* One stack entry per iteration, the newest: a node to        */
        /* visit, or a far side whose visit waits on the prune test.   */

        /* Take it off the stack. */
        iTop       = iTop - 1;
        iNode      = aiNode[iTop];
        iPlaneDist = aiDist[iTop];

        if (iPlaneDist != GIF_QUANT_VISIT_ALWAYS && (*piBestDiff) <= iPlaneDist)
        {   /* A far side PRUNED: the best entry found by now is no           */
            /* further from the wanted color than this side's plane, which    */
            /* would bound every entry beyond it in a properly partitioned    */
            /* tree.  The mean partition's last pixel and an empty leaf can   */
            /* break that bound; the prune is gif-h's, kept, and so is its    */
            /* approximate search.                                            */
            continue;
        }

        /* Visit it.  A leaf is compared with the running best there   */
        /* and pushes nothing.                                         */
        if (Gif_QuantSearchNode(palIn, iRed, iGreen, iBlue, &(*piBestInd), &(*piBestDiff),
            iNode, &iNearNode, &iFarNode, &iFarDist))
        {   /* An interior node: its far side pushed FIRST, with its   */
            /* plane's distance, and its near side on top, so the      */
            /* near side's subtree is searched before the far side's   */
            /* prune test is made.                                     */
            if (iTop > GIF_QUANT_STACK_DEPTH - 2)
            {   /* A guard: a tree within the checked depth always fits   */
                /* the stack.                                             */
                return(FALSE);
            }

            /* The far side pushed first, with its plane's distance. */
            aiNode[iTop] = iFarNode;
            aiDist[iTop] = iFarDist;
            iTop         = iTop + 1;

            /* Then the near side, on top, visited whatever the best. */
            aiNode[iTop] = iNearNode;
            aiDist[iTop] = GIF_QUANT_VISIT_ALWAYS;
            iTop         = iTop + 1;
        }
    }

    /* Every side not pruned is searched: the running best is the answer. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Gif_QuantSearchNode:                                                       */
/*                                                                            */
/* One node of GIF_FindClosestPaletteColor's search: a LEAF's entry           */
/* is compared with the running best and kept if nearer, and an               */
/* INTERIOR node names which child lies on the wanted color's side of         */
/* its plane, which on the other side, and how far the color is from          */
/* the plane, for the walk to search and prune by.                            */
/*                                                                            */
/* Arguments:                                                                 */
/*     palIn      : The palette and its tree, already checked by the walk.    */
/*     iRed       : Wanted red, already clamped into 0..255 by                */
/*                  GIF_FindClosestPaletteColor, so every difference          */
/*                  and sum below stays small.                                */
/*     iGreen     : Wanted green, likewise.                                   */
/*     iBlue      : Wanted blue, likewise.                                    */
/*     piBestInd  : Running best entry; improved in place.  A null pointer    */
/*                  is refused, as for every pointer after it.                */
/*     piBestDiff : Running best distance; improved in place.                 */
/*     iTreeRoot  : The node to visit.                                        */
/*     piNearNode : Receives an interior node's child on the color's side     */
/*                  of its plane.                                             */
/*     piFarNode  : Receives its child on the other side.                     */
/*     piFarDist  : Receives the color's distance to the plane, 0 or more;    */
/*                  the far side is worth searching only while the best       */
/*                  distance exceeds it.                                      */
/*                                                                            */
/* Returns:                                                                   */
/*     int        : TRUE for an interior node, whose children the caller      */
/*                  searches; FALSE for a leaf, compared here, or when a      */
/*                  pointer is refused.                                       */
/*----------------------------------------------------------------------------*/

static int Gif_QuantSearchNode(const GIFQ_strctQuantPalette *palIn, int iRed, int iGreen,
    int iBlue, int *piBestInd, int *piBestDiff, int iTreeRoot, int *piNearNode, int *piFarNode,
    int *piFarDist)
{
    int iInd;
    int iRedErr;
    int iGreenErr;
    int iBlueErr;
    int iDiff;
    int iSplitComp;
    int iSplitPos;

    /* The five output pointers checked first; the walk has checked the   */
    /* palette and the node.                                              */
    if (piBestInd == NULL ||
        piBestDiff == NULL ||
        piNearNode == NULL ||
        piFarNode == NULL ||
        piFarDist == NULL)
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    /* No children named until an interior node below names them. */
    (*piNearNode) = 0;
    (*piFarNode)  = 0;
    (*piFarDist)  = GIF_QUANT_VISIT_ALWAYS;

    if (iTreeRoot > (palIn->GIFQ_iEntries - 1))
    {   /* A LEAF: compare this one entry against the running best. */
        iInd = iTreeRoot - palIn->GIFQ_iEntries;

        if (iInd < palIn->GIFQ_iFirstEntry)
        {   /* The reserved transparent index is not a color and   */
            /* must never be chosen for an opaque pixel.           */
            return(FALSE);
        }

        /* The L1 distance, one channel difference at a time; each lies   */
        /* in -255..255, the wanted color being clamped by the caller.    */
        iRedErr   = iRed - (int)palIn->GIFQ_pRed[iInd];
        iGreenErr = iGreen - (int)palIn->GIFQ_pGreen[iInd];
        iBlueErr  = iBlue - (int)palIn->GIFQ_pBlue[iInd];

        if (iRedErr < 0)
        {   /* Absolute value, spelled out. */
            iRedErr = -iRedErr;
        }

        if (iGreenErr < 0)
        {   /* Absolute value, spelled out. */
            iGreenErr = -iGreenErr;
        }

        if (iBlueErr < 0)
        {   /* Absolute value, spelled out. */
            iBlueErr = -iBlueErr;
        }

        /* The sum is what the running best is judged by: 0 to 765. */
        iDiff = iRedErr + iGreenErr + iBlueErr;

        if (iDiff < (*piBestDiff))
        {   /* Nearer than anything seen so far. */
            (*piBestInd)  = iInd;
            (*piBestDiff) = iDiff;
        }

        /* The leaf compared: no children to search. */
        return(FALSE);
    }

    /* An interior node: pick the wanted color's value on this     */
    /* node's axis and compare it against where the node splits.   */
    if (palIn->GIFQ_pSplitElt[iTreeRoot] == 0)
    {   /* This node splits on red. */
        iSplitComp = iRed;
    }
    else if (palIn->GIFQ_pSplitElt[iTreeRoot] == 1)
    {   /* This node splits on green. */
        iSplitComp = iGreen;
    }
    else
    {   /* This node splits on blue. */
        iSplitComp = iBlue;
    }

    /* Where this node's plane sits on that axis. */
    iSplitPos = (int)palIn->GIFQ_pSplitValue[iTreeRoot];

    if (iSplitPos > iSplitComp)
    {   /* The wanted color is on the LEFT of the plane, so that side     */
        /* is searched first -- it holds the likelier answer -- and the   */
        /* right side only while the best so far is further away than     */
        /* the plane is, when it could still hold something nearer.       */
        (*piNearNode) = iTreeRoot * 2;
        (*piFarNode)  = (iTreeRoot * 2) + 1;
        (*piFarDist)  = Gif_Signed32((uint32_t)iSplitPos - (uint32_t)iSplitComp);
    }
    else
    {   /* The wanted color is on the RIGHT of the plane: the right   */
        /* side first, the left on the same test.                     */
        (*piNearNode) = (iTreeRoot * 2) + 1;
        (*piFarNode)  = iTreeRoot * 2;
        (*piFarDist)  = Gif_Signed32((uint32_t)iSplitComp - (uint32_t)iSplitPos);
    }

    /* An interior node: its two children are the walk's to search. */
    return(TRUE);
}

/*------------------------------------------------------------------------------*/
/* GIF_TryBuildQuantPalette:                                                    */
/*                                                                              */
/* THE ALLOCATING FORM of GIF_TryBuildQuantPaletteInto, kept for every          */
/* existing caller: makes a palette record (freed with GIFQ_Release) and the    */
/* scratch (four bytes a pixel), builds the palette through the one             */
/* implementation -- the record's vectors made by it -- frees the scratch, and  */
/* hands the record back.                                                       */
/*                                                                              */
/* Arguments:                                                                   */
/*     imgIn         : Source, 8-bit RGBA.  NOT modified.  Refused as the one   */
/*                     implementation refuses it.                               */
/*     iTableEntries : Entries the table will carry; a power of two from 2      */
/*                     to 256, refused otherwise, likewise.                     */
/*     bReserve      : TRUE when index 0 is the transparent index.              */
/*     bDither       : TRUE builds a palette suited to dithering.               */
/*     ppPalOut      : Receives the palette and its tree, or null on failure.   */
/*                     A null pointer is refused.                               */
/*     sReason       : Receives "" or why it could not be built.                */
/*                                                                              */
/* Returns:                                                                     */
/*     int           : TRUE when ppPalOut holds a usable palette.               */
/*------------------------------------------------------------------------------*/

int GIF_TryBuildQuantPalette(const IMG_strctBuffer *imgIn, int iTableEntries, int bReserve,
    int bDither, GIFQ_strctQuantPalette **ppPalOut, char sReason[])
{
    GIFQ_strctQuantPalette palRefusal;
    uint8_t arrRefusal[GIF_CHANNELS];
    GIFQ_strctQuantPalette *pal;
    uint8_t *pScratch;
    int iScratchLength;

    /* The output pointer checked first. */
    if (ppPalOut == NULL)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Fail closed: no palette handed out until its tree is built, and   */
    /* nothing made yet.                                                 */
    (*ppPalOut) = NULL;
    pal = NULL;
    pScratch = NULL;

    /* The picture must be a readable 8-bit RGBA one before its size can       */
    /* size the scratch.  When it is not, the one implementation is handed     */
    /* a cleared record and a one-pixel scratch so that IT makes the refusal   */
    /* in its own words; it refuses such a picture before it touches           */
    /* either, so neither needs releasing.                                     */
    if (imgIn == NULL || !IMG_TryValidate(imgIn, NULL) ||
        imgIn->IMG_iChannels != IMG_CHANNELS_RGBA || imgIn->IMG_iBitsPerSample != IMG_BITS_8)
    {   /* Handed to the one implementation, which says why. */
        GIFQ_Init(&palRefusal);
        GIF_TryBuildQuantPaletteInto(imgIn, iTableEntries, bReserve, bDither, &palRefusal,
                                     IMG_Bytes(arrRefusal, (int)sizeof(arrRefusal)), sReason);
        return(FALSE);
    }

    /* The record, owned, cleared, so a release part way through frees   */
    /* exactly the vectors made so far.                                  */
    pal = malloc(sizeof(*pal));

    if (pal == NULL)
    {   /* No memory for the palette record: refused, with nothing else   */
        /* made yet to free.                                              */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: not enough memory for a quantised palette");
        goto GIF_TryBuildQuantPalette_error_cleanup;
    }

    GIFQ_Init(pal);
    pal->GIFQ_bOwnRecord = TRUE;

    /* The destroyable copy, four bytes a pixel: a validated RGBA picture's   */
    /* sample count, which fits an int.                                       */
    iScratchLength = imgIn->IMG_iWidth * imgIn->IMG_iHeight * GIF_CHANNELS;
    pScratch = Gif_Allocate(iScratchLength, sizeof(*pScratch));

    if (pScratch == NULL)
    {   /* No memory for the destroyable copy, which the source's own   */
        /* pixels cannot stand in for: refused, saying how large.       */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: no memory for a %lld-pixel quantiser scratch copy",
                      (long long)imgIn->IMG_iWidth * (long long)imgIn->IMG_iHeight);
        goto GIF_TryBuildQuantPalette_error_cleanup;
    }

    /* The one implementation, into the record and the scratch. */
    if (!GIF_TryBuildQuantPaletteInto(imgIn, iTableEntries, bReserve, bDither, pal, IMG_Bytes(pScratch, iScratchLength), sReason))
    {   /* Refused; its reason stands. */
        goto GIF_TryBuildQuantPalette_error_cleanup;
    }

    /* The scratch has done its work; the palette is handed over. */
    free(pScratch);
    (*ppPalOut) = pal;

    /* An adaptive palette over the image's nonzero-alpha colors. */
    return(TRUE);

    /* The scratch and the record, with any vectors it made, are freed. */
GIF_TryBuildQuantPalette_error_cleanup:
    free(pScratch);
    GIFQ_Release(&pal);

    /* No palette escapes a failed build. */
    return(FALSE);
}

/*------------------------------------------------------------------------------*/
/* GIF_TryBuildQuantPaletteInto:                                                */
/*                                                                              */
/* Builds an adaptive palette for an image that has more colors than            */
/* the table can hold, into a palette record and a scratch buffer the caller    */
/* passes in.  The record is one GIFQ_Init cleared (or one already used and     */
/* released); a channel or split vector the caller attaches (its own flag       */
/* FALSE, GIF_PALETTE_ENTRIES long) is used in place, and any of those five     */
/* not attached is made here, the record's to free -- so with all five          */
/* attached nothing is allocated here; a missing search stack is made by the    */
/* first search (GIF_FindClosestPaletteColor).  The                             */
/* record's vectors are the caller's to release with GIFQ_Release, on failure   */
/* as on success; its own-record flag is not touched.                           */
/* GIF_TryBuildQuantPalette is the allocating cover.  The shape is tested, then */
/* the table size.                                                              */
/*                                                                              */
/* IT PARTITIONS A DESTROYABLE COPY, which is why the scratch buffer            */
/* exists: GIF_QuantSplitPalette sorts the pixels by color as it                */
/* goes, and the caller's image must survive intact.  Budget four               */
/* bytes per source pixel; only the nonzero-alpha prefix is used by the tree.   */
/*                                                                              */
/* ONLY NONZERO-ALPHA PIXELS GO IN; the normal encoder has already              */
/* refused partial alpha.  That is a departure from gif-h worth stating.  A     */
/* fully transparent pixel is never drawn, so its color must not pull a         */
/* palette entry toward itself -- an image with a                               */
/* large transparent region full of stale black would otherwise spend           */
/* entries representing a color nobody will ever see.  gif-h has no             */
/* equivalent because it treats alpha as a delta-encoding marker                */
/* rather than as transparency.                                                 */
/*                                                                              */
/* Arguments:                                                                   */
/*     imgIn         : Source, 8-bit RGBA.  NOT modified.  A null pointer, or   */
/*                     a picture of another shape, is refused.                  */
/*     iTableEntries : Entries the table will carry; a power of two from 2      */
/*                     to 256, or it is refused.                                */
/*     bReserve      : TRUE when index 0 is the transparent index.              */
/*     bDither       : TRUE builds a palette suited to dithering, by pinning    */
/*                     the first and last entries to their leaves' per-channel  */
/*                     extremes.                                                */
/*     palIo         : The caller's palette record; receives the palette and    */
/*                     its tree.  A null pointer is refused.                    */
/*     mbufScratch   : The destroyable copy, four bytes a pixel or more.  A     */
/*                     null pointer or a shorter buffer is refused.             */
/*     sReason       : Receives "" or why it could not be built.                */
/*                                                                              */
/* Returns:                                                                     */
/*     int           : TRUE when palIo holds a usable palette.                  */
/*------------------------------------------------------------------------------*/

int GIF_TryBuildQuantPaletteInto(const IMG_strctBuffer *imgIn, int iTableEntries, int bReserve,
    int bDither, GIFQ_strctQuantPalette *palIo, IMG_strctBytes mbufScratch,
    char sReason[])
{
    uint8_t *pScratch;
    int iScratchLength;
    int bOk;
    GIFQ_strctQuantPalette *pal;
    int iPixels;
    int iOpaque;
    int iBitDepth;
    int iSrc;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pScratch = mbufScratch.IMGBY_pData;
    iScratchLength = mbufScratch.IMGBY_iCount;

    /* The picture checked first: present and consistent. */
    if (imgIn == NULL || !IMG_TryValidate(imgIn, sReason))
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* And the record and the scratch, before either is used. */
    if (palIo == NULL || pScratch == NULL)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* The caller's record and scratch, used as given, and the answer     */
    /* FALSE until the palette is built; nothing here is handed out, so   */
    /* nothing is released on the way out either.                         */
    pal = palIo;
    bOk = FALSE;
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    if (imgIn->IMG_iChannels != IMG_CHANNELS_RGBA ||
        imgIn->IMG_iBitsPerSample != IMG_BITS_8)
    {   /* THE SHAPE IS CHECKED RATHER THAN ASSUMED, because this is   */
        /* public and a caller reaching past GIF_TryEncode does not    */
        /* get its channel conversion.  Fed a three-channel picture,   */
        /* the RGBA walk would read past its samples; the refusal      */
        /* names the problem before any such read.                     */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: the quantiser needs an 8-bit RGBA buffer and was given %d channels at %d bits",
            imgIn->IMG_iChannels, imgIn->IMG_iBitsPerSample);
        return(FALSE);
    }

    /* The table size checked after the shape, before the tree is sized by   */
    /* it: outside 2 to GIF_PALETTE_ENTRIES, or not a power of two, it is    */
    /* refused.  Past                                                        */
    /* 256 the depth would reach 9 and the tree's node numbers run past      */
    /* the 256-entry split vectors.                                          */
    if (iTableEntries < 2 || iTableEntries > GIF_PALETTE_ENTRIES ||
        (iTableEntries & (iTableEntries - 1)) != 0)
    {   /* A table size the quantiser does not build: refused. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* The image's pixel count, and the table's width in bits. */
    iPixels = imgIn->IMG_iWidth * imgIn->IMG_iHeight;

    /* Start the depth count at the smallest permitted palette. */
    iBitDepth = 1;

    while ((1 << iBitDepth) < iTableEntries)
    {   /* One doubling per iteration, at most seven, from 2 to 256. */
        iBitDepth = iBitDepth + 1;
    }

    /* The scratch must hold every pixel, four bytes each. */
    if (iScratchLength < iPixels * GIF_CHANNELS)
    {   /* A scratch shorter than the picture needs: refused before the   */
        /* record is touched (a null scratch was refused on entry).       */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: the quantiser's scratch copy must be %d bytes or longer", iPixels * GIF_CHANNELS);
        return(FALSE);
    }

    /* The table's geometry: its width in bits and its entry count. */
    pal->GIFQ_iBitDepth = iBitDepth;
    pal->GIFQ_iEntries = iTableEntries;

    /* The channel and split arrays keep gif-h's uniform full size --        */
    /* attached by the caller, or made here, the record's to free.           */
    /* The largest table can index through 255; smaller tables reach fewer   */
    /* entries.                                                              */
    if (!Gif_AllocateByteVector(&pal->GIFQ_pRed, &pal->GIFQ_iRedLength,
        &pal->GIFQ_bOwnRed, GIF_PALETTE_ENTRIES, 1) ||
        !Gif_AllocateByteVector(&pal->GIFQ_pGreen, &pal->GIFQ_iGreenLength,
        &pal->GIFQ_bOwnGreen, GIF_PALETTE_ENTRIES, 1) ||
        !Gif_AllocateByteVector(&pal->GIFQ_pBlue, &pal->GIFQ_iBlueLength,
        &pal->GIFQ_bOwnBlue, GIF_PALETTE_ENTRIES, 1) ||
        !Gif_AllocateByteVector(&pal->GIFQ_pSplitElt, &pal->GIFQ_iSplitEltLength,
        &pal->GIFQ_bOwnSplitElt, GIF_PALETTE_ENTRIES, 1) ||
        !Gif_AllocateByteVector(&pal->GIFQ_pSplitValue, &pal->GIFQ_iSplitValueLength,
        &pal->GIFQ_bOwnSplitValue, GIF_PALETTE_ENTRIES, 1))
    {   /* No memory for a palette array: refused.  Any made stay in the   */
        /* caller's record, for its release.                               */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: not enough memory for palette arrays");
        goto GIF_TryBuildQuantPaletteInto_cleanup;
    }

    if (bReserve)
    {   /* Entry 0 is the transparent index and is not a color, so     */
        /* the split must skip it and the search must never pick it.   */
        pal->GIFQ_iFirstEntry = 1;
    }
    else
    {   /* Every entry is a color. */
        pal->GIFQ_iFirstEntry = 0;
    }

    /* Copy the NONZERO-ALPHA pixels into the destroyable buffer, the    */
    /* caller's scratch, compacting as we go so the split never sees a   */
    /* pixel that is not drawn.  Only that drawn prefix is ever read.    */
    iOpaque = 0;

    for (i = 0; i < iPixels; i++)
    {   /* One pixel per iteration. */
        iSrc = i * GIF_CHANNELS;

        if (imgIn->IMG_pSamples8[iSrc + 3] == 0)
        {   /* Fully transparent: contributes no color. */
            continue;
        }

        /* A drawn pixel, packed down over any holes before it. */
        pScratch[(iOpaque * 4)]     = imgIn->IMG_pSamples8[iSrc];
        pScratch[(iOpaque * 4) + 1] = imgIn->IMG_pSamples8[iSrc + 1];
        pScratch[(iOpaque * 4) + 2] = imgIn->IMG_pSamples8[iSrc + 2];
        pScratch[(iOpaque * 4) + 3] = imgIn->IMG_pSamples8[iSrc + 3];

        /* Advance the live scratch prefix past this copied pixel. */
        iOpaque = iOpaque + 1;
    }

    if (iOpaque < 1)
    {   /* Every pixel is transparent, so there is no color to                 */
        /* quantise.  Not an error -- the palette is simply unused,            */
        /* and every pixel names the hole when an index is reserved. Without   */
        /* reservation there is no hole marker for the mapping to emit.        */
        /* A palette of nothing, for an image of nothing visible.              */
        return(TRUE);
    }

    /* The whole of it starts at the root, node 1. */
    if (!GIF_QuantSplitPalette(IMG_Bytes(pScratch, iPixels * GIF_CHANNELS), 0, iOpaque,
        1, 0, bDither, pal))
    {   /* The tree could not be built over the record's storage: refused. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: invalid quantisation tree storage");
        goto GIF_TryBuildQuantPaletteInto_cleanup;
    }

    if (bReserve)
    {   /* Match gif-h in pinning the reserved node's split to a red    */
        /* axis at zero, and its color to black.  The color is          */
        /* never drawn -- the transparent index is not rendered -- so   */
        /* this is about the file being predictable rather than about   */
        /* what it looks like.                                          */
        pal->GIFQ_pSplitElt[iTableEntries / 2]   = 0;
        pal->GIFQ_pSplitValue[iTableEntries / 2] = 0;

        pal->GIFQ_pRed[0]   = 0;
        pal->GIFQ_pGreen[0] = 0;
        pal->GIFQ_pBlue[0]  = 0;
    }

    /* An adaptive palette over the image's nonzero-alpha colors, in the   */
    /* caller's record.                                                    */
    bOk = TRUE;

    /* Nothing to release: the record and the scratch are the caller's. */
GIF_TryBuildQuantPaletteInto_cleanup:
    return(bOk);
}

/*------------------------------------------------------------------------------*/
/* GIF_QuantiseThreshold:                                                       */
/*                                                                              */
/* Maps drawn pixels through the approximate palette lookup, with no dithering. */
/*                                                                              */
/* THE PLAIN CHOICE, AND THE RIGHT DEFAULT.  Each pixel is decided on           */
/* its own, so flat regions stay flat and a gradient bands.  That is            */
/* the trade dithering reverses, and which one a caller wants depends           */
/* on their picture -- which is why GIFOPT_bDither exists and is off            */
/* by default, the same call BMPOPT_bRleCompress makes.                         */
/*                                                                              */
/* Arguments:                                                                   */
/*     imgIn          : Source, 8-bit RGBA.  Not modified.  A null pointer, or  */
/*                      a picture of another shape, is refused.                 */
/*     palIn          : The palette to map into.  A null pointer, or one whose  */
/*                      tables do not match its entry count, is refused.        */
/*     mbufIndicesOut : Receives one palette index per pixel, the pixel count   */
/*                      or more.  A null pointer or a shorter buffer is         */
/*                      refused.                                                */
/*                                                                              */
/* Returns:                                                                     */
/*     int            : TRUE when every pixel has its index; FALSE when an      */
/*                      argument is refused or a search cannot make its stack,  */
/*                      leaving the indices part-written.                       */
/*------------------------------------------------------------------------------*/

int GIF_QuantiseThreshold(const IMG_strctBuffer *imgIn, GIFQ_strctQuantPalette *palIn,
    IMG_strctBytes mbufIndicesOut)
{
    uint8_t *pIndicesOut;
    int iIndicesLength;
    int iPixels;
    int iBestInd;
    int iBestDiff;
    int iSrc;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pIndicesOut = mbufIndicesOut.IMGBY_pData;
    iIndicesLength = mbufIndicesOut.IMGBY_iCount;

    /* The picture, the palette and the index buffer checked first. */
    if (imgIn == NULL ||
        !IMG_TryValidate(imgIn, NULL) ||
        imgIn->IMG_iChannels != IMG_CHANNELS_RGBA ||
        imgIn->IMG_iBitsPerSample != IMG_BITS_8 ||
        !Gif_ValidPalette(palIn) ||
        pIndicesOut == NULL ||
        iIndicesLength < imgIn->IMG_iWidth * imgIn->IMG_iHeight)
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    /* The whole image, in reading order. */
    iPixels = imgIn->IMG_iWidth * imgIn->IMG_iHeight;

    for (i = 0; i < iPixels; i++)
    {   /* One pixel per iteration, four samples each. */
        iSrc = i * GIF_CHANNELS;

        if (palIn->GIFQ_iFirstEntry > 0 && imgIn->IMG_pSamples8[iSrc + 3] == 0)
        {   /* Fully transparent: it names the reserved index and its   */
            /* color plays no part.                                     */
            pIndicesOut[i] = 0;
            continue;
        }

        /* Any real distance beats the starting best, so the search   */
        /* always answers, starting from the first usable entry.      */
        iBestInd  = palIn->GIFQ_iFirstEntry;
        iBestDiff = GIF_QUANT_WORST_DIFF;

        if (!GIF_FindClosestPaletteColor(palIn, (int)imgIn->IMG_pSamples8[iSrc],
            (int)imgIn->IMG_pSamples8[iSrc + 1],
            (int)imgIn->IMG_pSamples8[iSrc + 2],
            &iBestInd, &iBestDiff, 1))
        {   /* The search was refused, or could not make its stack. */
            return(FALSE);
        }

        /* The index is at most 255 by the table's size. */
        pIndicesOut[i] = (uint8_t)iBestInd;
    }

    /* Every pixel names its nearest entry, or the reserved index for a hole. */
    return(TRUE);
}

/*-----------------------------------------------------------------------------*/
/* GIF_QuantiseDither:                                                         */
/*                                                                             */
/* THE ALLOCATING FORM of GIF_QuantiseDitherInto, kept for every existing      */
/* caller: makes the working buffer -- four ints a pixel -- dithers through    */
/* the one implementation, and frees it.                                       */
/*                                                                             */
/* Arguments:                                                                  */
/*     imgIn          : Source, 8-bit RGBA.  Not modified.  A null pointer,    */
/*                      or a picture of another shape, is refused.             */
/*     palIn          : The palette to map into.                               */
/*     mbufIndicesOut : Receives one palette index per pixel.                  */
/*                                                                             */
/* Returns:                                                                    */
/*     int            : TRUE when every pixel has its index; FALSE when an     */
/*                      argument is refused, the working buffer cannot be      */
/*                      made, or a search cannot make its stack.               */
/*-----------------------------------------------------------------------------*/

int GIF_QuantiseDither(const IMG_strctBuffer *imgIn, GIFQ_strctQuantPalette *palIn,
    IMG_strctBytes mbufIndicesOut)
{
    uint8_t *pIndicesOut;
    int iIndicesLength;
    int *aiWork;
    int iWorkLength;
    int bOk;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pIndicesOut = mbufIndicesOut.IMGBY_pData;
    iIndicesLength = mbufIndicesOut.IMGBY_iCount;

    /* The picture must be a readable 8-bit RGBA one before its size can   */
    /* size anything: the one implementation refuses any other anyway.     */
    if (imgIn == NULL || !IMG_TryValidate(imgIn, NULL) ||
        imgIn->IMG_iChannels != IMG_CHANNELS_RGBA || imgIn->IMG_iBitsPerSample != IMG_BITS_8)
    {   /* Refuse before sizing a buffer from it. */
        return(FALSE);
    }

    /* The working buffer, four ints a pixel: a validated RGBA picture's   */
    /* sample count, which fits an int.                                    */
    iWorkLength = imgIn->IMG_iWidth * imgIn->IMG_iHeight * GIF_CHANNELS;
    aiWork = Gif_Allocate(iWorkLength, sizeof(*aiWork));

    if (aiWork == NULL)
    {   /* No memory for the working buffer: refused. */
        return(FALSE);
    }

    /* The one implementation, then the buffer freed whatever it said. */
    bOk = GIF_QuantiseDitherInto(imgIn, palIn, IMG_Bytes(pIndicesOut, iIndicesLength), IMG_Ints(aiWork, iWorkLength));
    free(aiWork);

    /* TRUE only when every pixel has its index. */
    return(bOk);
}

/*----------------------------------------------------------------------------*/
/* GIF_QuantiseDitherInto:                                                    */
/*                                                                            */
/* Maps every pixel to a palette entry, diffusing each pixel's                */
/* rounding error into its neighbours -- Floyd-Steinberg -- with the working  */
/* buffer the caller's: mbufWork, four ints a pixel or more, overwritten.     */
/* GIF_QuantiseDither is the allocating cover.                                */
/*                                                                            */
/* THE WORKING BUFFER HOLDS EACH CHANNEL SCALED BY 256, preserving            */
/* sub-count precision at eight bits. The error pushed into a neighbour       */
/* can include fractions of one color count, and accumulating those           */
/* fractions is the point; rounding each to a whole count as it was           */
/* stored would discard the sub-count part of those corrections.              */
/*                                                                            */
/* THE FOUR WEIGHTS ARE FLOYD AND STEINBERG'S, and they are pushed            */
/* toward the intended FORWARD neighbours -- right and the three below.       */
/* They are aimed by flat pixel index, as the source aims them, so at a row's */
/* ends they wrap onto other rows (GIF_DiffuseError's header says where); at  */
/* a width of one the lower-left share lands back on the pixel just decided,  */
/* whose index is already written, so it changes only a working value nothing */
/* reads again.                                                               */
/*                                                                            */
/*     . . . . . . . . . . . . . . . . . . *  7                               */
/*     . . . . . . . . . . . . . . . 3   5   1     (all over 16)              */
/*                                                                            */
/* THE CLAMP IS TWO-SIDED, AND ONLY ITS FLOOR IS GIF-H'S.  Each               */
/* accumulation is floored at zero, as the source floors it, so a channel     */
/* can never go negative; and it is held at GIF_DITHER_CEILING above, where   */
/* the source has no cap at all.  Ordinary dithering never reaches the        */
/* ceiling -- it overshoots 255 by at most one pixel's error -- so such an    */
/* image dithers exactly as the source dithers it.  The ceiling binds only    */
/* when the palette cannot pay a channel's error back (no entry bright        */
/* enough in it): there the source's value grows on every pixel of a flat     */
/* run, past any search's starting distance and, past an int's range, round   */
/* to a negative.  A wanted color above 255 is handed to the search, which    */
/* clamps it into range, so a channel past 255 is measured from 255 and the   */
/* entries brightest in that channel win it.                                  */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn          : Source, 8-bit RGBA.  Not modified.  A null pointer,   */
/*                      or a picture of another shape, is refused.            */
/*     palIn          : The palette to map into.  Best built with bDither     */
/*                      TRUE, so the extremes are present and the error stays */
/*                      small; any other palette still maps every pixel to an */
/*                      entry by the approximate search, the error it cannot  */
/*                      pay back held at the ceiling.                         */
/*     mbufIndicesOut : Receives one palette index per pixel.                 */
/*     mbufWork       : The working buffer, four ints a pixel or more.        */
/*                                                                            */
/* Returns:                                                                   */
/*     int            : TRUE when every pixel has its index; FALSE when an    */
/*                      argument or a buffer is refused or a search cannot    */
/*                      make its stack, leaving the indices part-written.     */
/*----------------------------------------------------------------------------*/

int GIF_QuantiseDitherInto(const IMG_strctBuffer *imgIn, GIFQ_strctQuantPalette *palIn,
    IMG_strctBytes mbufIndicesOut, IMG_strctInts mbufWork)
{
    uint8_t *pIndicesOut;
    int iIndicesLength;
    int *pWork;
    int iWorkLength;
    int *aiQuant;
    int iPixels;
    int iWidth;
    int iHeight;
    int iWantRed;
    int iWantGreen;
    int iWantBlue;
    int iBestInd;
    int iBestDiff;
    int iRedErr;
    int iGreenErr;
    int iBlueErr;
    int iHere;
    int iX;
    int iY;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pIndicesOut = mbufIndicesOut.IMGBY_pData;
    iIndicesLength = mbufIndicesOut.IMGBY_iCount;
    pWork = mbufWork.IMGIN_pData;
    iWorkLength = mbufWork.IMGIN_iCount;

    /* The picture, the palette and the index buffer checked first; the   */
    /* working buffer below, once the picture's size is known.            */
    if (imgIn == NULL ||
        !IMG_TryValidate(imgIn, NULL) ||
        imgIn->IMG_iChannels != IMG_CHANNELS_RGBA ||
        imgIn->IMG_iBitsPerSample != IMG_BITS_8 ||
        !Gif_ValidPalette(palIn) ||
        pIndicesOut == NULL ||
        iIndicesLength < imgIn->IMG_iWidth * imgIn->IMG_iHeight)
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    /* The picture's geometry. */
    iWidth  = imgIn->IMG_iWidth;
    iHeight = imgIn->IMG_iHeight;
    iPixels = iWidth * iHeight;

    /* The full-precision working copy is the caller's buffer; only the   */
    /* picture's four ints a pixel are used, however long it is.          */
    if (pWork == NULL || iWorkLength < iPixels * GIF_CHANNELS)
    {   /* No working buffer, or one shorter than the picture needs. */
        return(FALSE);
    }

    /* The caller's buffer becomes the picture's fixed-point working copy. */
    aiQuant = pWork;

    for (i = 0; i < (iPixels * GIF_CHANNELS); i++)
    {   /* One sample per iteration, alpha too, scaled up so sub-count   */
        /* error survives.                                               */
        aiQuant[i] = (int)imgIn->IMG_pSamples8[i] * GIF_DITHER_SCALE;
    }

    for (iY = 0; iY < iHeight; iY++)
    {   /* One row per iteration, top to bottom, because the error        */
        /* is diffused downward and normally lands on undecided pixels.   */
        for (iX = 0; iX < iWidth; iX++)
        {   /* One pixel per iteration, left to right, for the same   */
            /* reason.                                                */
            iHere = ((iY * iWidth) + iX) * GIF_CHANNELS;

            if (palIn->GIFQ_iFirstEntry > 0 &&
                imgIn->IMG_pSamples8[iHere + 3] == 0)
            {   /* Fully transparent: it names the reserved index,    */
                /* and NO ERROR IS DIFFUSED FROM IT -- there was no   */
                /* rounding, because nothing was drawn.  Diffusing    */
                /* from an invisible pixel would smear a color        */
                /* nobody chose into the pixels around a hole.        */
                pIndicesOut[(iY * iWidth) + iX] = 0;
                continue;
            }

            /* Round to nearest on the way back down to color counts.  Every   */
            /* working sum lies in 0..GIF_DITHER_CEILING (GIF_DiffuseError     */
            /* holds it there), so the rounding cannot wrap.                   */
            iWantRed   = (Gif_Signed32((uint32_t)aiQuant[iHere] + (GIF_DITHER_SCALE / 2))) /
                GIF_DITHER_SCALE;
            iWantGreen = (Gif_Signed32((uint32_t)aiQuant[iHere + 1] + (GIF_DITHER_SCALE / 2))) /
                GIF_DITHER_SCALE;
            iWantBlue  = (Gif_Signed32((uint32_t)aiQuant[iHere + 2] + (GIF_DITHER_SCALE / 2))) /
                GIF_DITHER_SCALE;

            /* Any real distance beats the starting best, the search clamping   */
            /* the wanted color first, so the search always answers, starting   */
            /* from the first usable entry.                                     */
            iBestInd  = palIn->GIFQ_iFirstEntry;
            iBestDiff = GIF_QUANT_WORST_DIFF;

            if (!GIF_FindClosestPaletteColor(palIn, iWantRed, iWantGreen, iWantBlue,
                &iBestInd, &iBestDiff, 1))
            {   /* The search was refused, or could not make its stack. */
                return(FALSE);
            }

            /* The error is the difference between what was wanted at   */
            /* full precision and what the palette could give.          */
            iRedErr   = Gif_Signed32((uint32_t)aiQuant[iHere] -
                (uint32_t)palIn->GIFQ_pRed[iBestInd] * GIF_DITHER_SCALE);
            iGreenErr = Gif_Signed32((uint32_t)aiQuant[iHere + 1] -
                (uint32_t)palIn->GIFQ_pGreen[iBestInd] * GIF_DITHER_SCALE);
            iBlueErr  = Gif_Signed32((uint32_t)aiQuant[iHere + 2] -
                (uint32_t)palIn->GIFQ_pBlue[iBestInd] * GIF_DITHER_SCALE);

            /* The pixel is decided. */
            pIndicesOut[(iY * iWidth) + iX] = (uint8_t)iBestInd;

            /* The four shares of its error; GIF_DiffuseError's header   */
            /* says where the ones at a row's ends land.                 */
            if (!GIF_DiffuseError(IMG_Ints(aiQuant, iPixels * GIF_CHANNELS), iPixels,
                (iY * iWidth) + iX + 1, iRedErr, iGreenErr, iBlueErr, 7) ||
                !GIF_DiffuseError(IMG_Ints(aiQuant, iPixels * GIF_CHANNELS), iPixels,
                (iY * iWidth) + iWidth + iX - 1, iRedErr, iGreenErr, iBlueErr, 3) ||
                !GIF_DiffuseError(IMG_Ints(aiQuant, iPixels * GIF_CHANNELS), iPixels,
                (iY * iWidth) + iWidth + iX, iRedErr, iGreenErr, iBlueErr, 5) ||
                !GIF_DiffuseError(IMG_Ints(aiQuant, iPixels * GIF_CHANNELS), iPixels,
                (iY * iWidth) + iWidth + iX + 1, iRedErr, iGreenErr, iBlueErr, 1))
            {   /* A share's target was refused. */
                return(FALSE);
            }
        }
    }

    /* Every pixel has its index; the working buffer stays the caller's. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* GIF_DiffuseError:                                                          */
/*                                                                            */
/* Adds a weighted share of one pixel's quantisation error into a             */
/* target pixel's working value.                                              */
/*                                                                            */
/* THE IMAGE-END POLICY IS AN UPPER TEST, matching the source; a negative     */
/* target, or a buffer shorter than the pixel count needs, is refused.  The   */
/* row-edge consequence is worth knowing: a share aimed past a row's end is   */
/* not discarded.  From the LAST pixel in a row, the right and                */
/* lower-right shares land on the first pixels of the next two rows;          */
/* from the FIRST pixel, the lower-left share lands on the last pixel         */
/* of its own row -- at a width of one, the pixel just decided.  That         */
/* differs from a textbook Floyd-Steinberg, and not only by those shares:     */
/* the pixels they land on carry them on in their own errors.                 */
/*                                                                            */
/* EACH CHANNEL'S NEW VALUE IS HELD TO 0 .. GIF_DITHER_CEILING, and is        */
/* worked out in an int64_t.  The floor is the source's one-sided clamp -- a  */
/* share never takes a channel below zero -- and the ceiling is this file's   */
/* (GIF_QuantiseDitherInto's header says when it binds).  Below the ceiling   */
/* the result is exactly the source's, whose truncating division this keeps;  */
/* the 64-bit work only means no argument -- an error or a weight far past    */
/* what the dither hands over, from a direct call -- can wrap the product or  */
/* the sum.                                                                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufQuantIo : The scaled working buffer, four ints a pixel.  A null    */
/*                   pointer, or one shorter than iPixels needs, is refused.  */
/*     iPixels     : Total pixel count, the upper bound.                      */
/*     iTarget     : Which pixel receives the share.  A negative one is       */
/*                   refused.                                                 */
/*     iRedErr     : The whole red error being diffused.                      */
/*     iGreenErr   : The whole green error.                                   */
/*     iBlueErr    : The whole blue error.                                    */
/*     iWeight     : This neighbour's share, out of sixteen.                  */
/*                                                                            */
/* Returns:                                                                   */
/*     int         : TRUE when the share was added in place, or the target    */
/*                   lies past the image's end; FALSE when an argument is     */
/*                   refused.                                                 */
/*----------------------------------------------------------------------------*/

int GIF_DiffuseError(IMG_strctInts mbufQuantIo, int iPixels, int iTarget, int iRedErr,
    int iGreenErr, int iBlueErr, int iWeight)
{
    int *pQuantIo;
    int iQuantLength;
    int iAt;
    int64_t lValue;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pQuantIo = mbufQuantIo.IMGIN_pData;
    iQuantLength = mbufQuantIo.IMGIN_iCount;

    if (iTarget >= iPixels)
    {   /* Off the end of the image; there is nothing to receive it. */
        return(TRUE);
    }

    /* The upper test above does not catch a negative target or a short   */
    /* buffer; these do.                                                  */
    if (pQuantIo == NULL || iTarget < 0 || iPixels < 0 ||
        (int64_t)iPixels * GIF_CHANNELS > iQuantLength)
    {   /* A null or short buffer, or a negative target: refused. */
        return(FALSE);
    }

    /* The target's first sample in the working copy. */
    iAt = iTarget * GIF_CHANNELS;

    /* RED: the channel plus its share, the share truncated toward     */
    /* zero as the source's integer division truncates it, then held   */
    /* to the floor and the ceiling this function's header names.      */
    lValue = (int64_t)pQuantIo[iAt] + (((int64_t)iRedErr * iWeight) / 16);

    if (lValue < 0)
    {   /* The share would drive this channel negative: floored. */
        lValue = 0;
    }
    else if (lValue > GIF_DITHER_CEILING)
    {   /* Error the palette cannot pay back: held at the ceiling. */
        lValue = GIF_DITHER_CEILING;
    }

    /* Red takes its share; green and blue follow the same shape. */
    pQuantIo[iAt] = (int)lValue;

    /* GREEN, the same way. */
    lValue = (int64_t)pQuantIo[iAt + 1] + (((int64_t)iGreenErr * iWeight) / 16);

    if (lValue < 0)
    {   /* The share would drive this channel negative: floored. */
        lValue = 0;
    }
    else if (lValue > GIF_DITHER_CEILING)
    {   /* Error the palette cannot pay back: held at the ceiling. */
        lValue = GIF_DITHER_CEILING;
    }

    /* Green takes its share. */
    pQuantIo[iAt + 1] = (int)lValue;

    /* BLUE, the same way. */
    lValue = (int64_t)pQuantIo[iAt + 2] + (((int64_t)iBlueErr * iWeight) / 16);

    if (lValue < 0)
    {   /* The share would drive this channel negative: floored. */
        lValue = 0;
    }
    else if (lValue > GIF_DITHER_CEILING)
    {   /* Error the palette cannot pay back: held at the ceiling. */
        lValue = GIF_DITHER_CEILING;
    }

    /* Blue takes its share; alpha is never touched. */
    pQuantIo[iAt + 2] = (int)lValue;

    /* The target's three channels hold their shares. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryQuantiseToPalette:                                                  */
/*                                                                            */
/* THE ALLOCATING FORM of GIF_TryQuantiseToPaletteInto, kept for every        */
/* existing caller: makes the table, the indices, the scratch and the         */
/* dither's working ints (only when dithering), keeps the palette's tables    */
/* and the lookup stack on its own stack, quantises through the one           */
/* implementation, frees the scratch and hands back the table and the         */
/* indices.                                                                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn         : Source, 8-bit RGBA.  Not modified.                     */
/*     iTableEntries : Entries the table will carry.                          */
/*     bReserve      : TRUE when index 0 is the transparent index.            */
/*     bDither       : TRUE applies Floyd-Steinberg, and builds the           */
/*                     palette to suit it.                                    */
/*     ppTableOut    : Receives the wire-form color table, or null on         */
/*                     failure.  A null pointer is refused, as for the next.  */
/*     ppIndicesOut  : Receives one index per pixel, or null on failure.      */
/*     sReason       : Receives "" or why it was refused.                     */
/*                                                                            */
/* Returns:                                                                   */
/*     int           : TRUE when the image was quantised.                     */
/*----------------------------------------------------------------------------*/

int GIF_TryQuantiseToPalette(const IMG_strctBuffer *imgIn, int iTableEntries, int bReserve,
    int bDither, uint8_t **ppTableOut, uint8_t **ppIndicesOut, char sReason[])
{
    uint8_t arrPaletteTables[GIF_QUANT_TABLE_BYTES];
    int aiSearch[GIF_QUANT_SEARCH_INTS];
    uint8_t arrRefusal[GIF_CHANNELS];
    uint8_t *pTable;
    uint8_t *pIndices;
    uint8_t *pScratch;
    int *aiWork;
    int iPixels;
    int iTableBytes;

    /* The two output pointers checked first. */
    if (ppTableOut == NULL || ppIndicesOut == NULL)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Fail closed: nothing handed back until both are ready, and   */
    /* nothing made yet.                                            */
    (*ppTableOut)   = NULL;
    (*ppIndicesOut) = NULL;
    pTable = NULL;
    pIndices = NULL;
    pScratch = NULL;
    aiWork = NULL;

    /* The picture and the table must be sound before they can size       */
    /* anything.  When they are not, the one implementation is handed     */
    /* four-byte buffers so that IT makes the refusal in its own words;   */
    /* it refuses before it writes any of them.                           */
    if (imgIn == NULL || !IMG_TryValidate(imgIn, NULL) ||
        imgIn->IMG_iChannels != IMG_CHANNELS_RGBA || imgIn->IMG_iBitsPerSample != IMG_BITS_8 ||
        iTableEntries < 1 || iTableEntries > GIF_PALETTE_ENTRIES)
    {   /* Handed to the one implementation, which says why. */
        GIF_TryQuantiseToPaletteInto(imgIn, iTableEntries, bReserve, bDither,
                                     IMG_Bytes(arrRefusal, (int)sizeof(arrRefusal)),
                                     IMG_Bytes(arrRefusal, (int)sizeof(arrRefusal)),
                                     IMG_Bytes(arrRefusal, (int)sizeof(arrRefusal)), IMG_Ints(NULL, 0),
                                     IMG_Bytes(arrPaletteTables, GIF_QUANT_TABLE_BYTES),
                                     IMG_Ints(aiSearch, GIF_QUANT_SEARCH_INTS), sReason);
        return(FALSE);
    }

    /* The buffers: a validated RGBA picture's sample count fits an int,   */
    /* and so do its pixel count and the table's bytes.                    */
    iPixels = imgIn->IMG_iWidth * imgIn->IMG_iHeight;
    iTableBytes = iTableEntries * GIF_RGB_STRIDE;

    /* THE BUFFERS ARE MADE IN A FIXED ORDER, each refused in its own   */
    /* words: the quantiser's scratch first, four bytes a pixel.        */
    pScratch = Gif_Allocate(iPixels * GIF_CHANNELS, sizeof(*pScratch));

    if (pScratch == NULL)
    {   /* No memory for the scratch copy: refused, saying how large. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: no memory for a %d-pixel quantiser scratch copy",
            iPixels);
        goto GIF_TryQuantiseToPalette_error_cleanup;
    }

    /* Then the indices and, when dithering, the error ints, four a pixel:   */
    /* both sized by the image, and one refusal covers the two.              */
    pIndices = Gif_Allocate(iPixels, sizeof(*pIndices));

    if (pIndices != NULL && bDither)
    {   /* The indices made, and dithering: the error ints too. */
        aiWork = Gif_Allocate(iPixels * GIF_CHANNELS, sizeof(*aiWork));
    }

    if (pIndices == NULL || (bDither && aiWork == NULL))
    {   /* No memory for the mapping: refused, the image named. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: no memory to map a %dx%d image to its palette",
            imgIn->IMG_iWidth, imgIn->IMG_iHeight);
        goto GIF_TryQuantiseToPalette_error_cleanup;
    }

    /* The color table last, three bytes an entry; no memory is refused,   */
    /* in words of its own.                                                */
    pTable = Gif_Allocate(iTableBytes, sizeof(*pTable));

    if (pTable == NULL)
    {   /* Not enough memory for the color table. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: not enough memory for a color table");
        goto GIF_TryQuantiseToPalette_error_cleanup;
    }

    /* The one implementation, into those buffers. */
    if (!GIF_TryQuantiseToPaletteInto(imgIn, iTableEntries, bReserve, bDither,
                                      IMG_Bytes(pTable, iTableBytes), IMG_Bytes(pIndices, iPixels),
                                      IMG_Bytes(pScratch, iPixels * GIF_CHANNELS),
                                      IMG_Ints(aiWork, iPixels * GIF_CHANNELS),
                                      IMG_Bytes(arrPaletteTables, GIF_QUANT_TABLE_BYTES),
                                      IMG_Ints(aiSearch, GIF_QUANT_SEARCH_INTS), sReason))
    {   /* Refused; its reason stands. */
        goto GIF_TryQuantiseToPalette_error_cleanup;
    }

    /* The scratch has done its work; the table and indices are handed over. */
    free(pScratch);
    free(aiWork);
    (*ppTableOut)   = pTable;
    (*ppIndicesOut) = pIndices;

    /* An adaptive palette and the image mapped into it. */
    return(TRUE);

    /* Everything this cover made is freed. */
GIF_TryQuantiseToPalette_error_cleanup:
    free(pTable);
    free(pIndices);
    free(pScratch);
    free(aiWork);

    /* Refused: the table and index outputs stay null. */
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryQuantiseToPaletteInto:                                              */
/*                                                                            */
/* The whole quantisation path in one call: build an adaptive palette         */
/* for the image, then map every pixel into it -- into buffers the caller     */
/* passes in, so nothing is allocated: the wire-form table (entries x 3       */
/* bytes), the indices (a byte a pixel), the palette build's destroyable      */
/* scratch (four bytes a pixel), the dither's working ints (four a pixel,     */
/* only when dithering; may be null otherwise), the palette's own tables      */
/* (GIF_QUANT_TABLE_BYTES) and the lookup stack (GIF_QUANT_SEARCH_INTS).      */
/* Each may be longer than needed; only what the picture needs is used.       */
/* GIF_TryQuantiseToPalette is the allocating cover.  A null table or stack   */
/* is refused; the buffers are tested only for an input that can size them.   */
/*                                                                            */
/* THE PALETTE IS BUILT DIFFERENTLY DEPENDING ON bDither, which is            */
/* easy to miss and matters.  Dithering does not merely change the            */
/* MAPPING pass -- it changes the palette itself, because the split           */
/* pins the first and last real entries to their leaves' per-channel          */
/* extremes when it knows error will be diffused.  Building a plain           */
/* palette and then dithering into it produces the accumulation artefacts     */
/* that pinning exists to prevent, so the flag is passed to both halves and   */
/* not just the second.                                                       */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn             : Source, 8-bit RGBA.  Not modified.                 */
/*     iTableEntries     : Entries the table will carry.                      */
/*     bReserve          : TRUE when index 0 is the transparent index.        */
/*     bDither           : TRUE applies Floyd-Steinberg, and builds the       */
/*                         palette to suit it.                                */
/*     mbufTable         : Receives the wire-form color table.                */
/*     mbufIndices       : Receives one index per pixel.                      */
/*     mbufScratch       : The palette build's destroyable copy.              */
/*     mbufWork          : The dither's working ints; null when not           */
/*                         dithering.                                         */
/*     mbufPaletteTables : The palette's channel and split tables.  A null    */
/*                         pointer or a shorter buffer is refused, as for     */
/*                         the next.                                          */
/*     mbufSearch        : The lookup stack.                                  */
/*     sReason           : Receives "" or why it was refused.                 */
/*                                                                            */
/* Returns:                                                                   */
/*     int               : TRUE when the image was quantised.  FALSE leaves   */
/*                         every buffer's contents undefined.                 */
/*----------------------------------------------------------------------------*/

int GIF_TryQuantiseToPaletteInto(const IMG_strctBuffer *imgIn, int iTableEntries, int bReserve,
    int bDither, IMG_strctBytes mbufTable, IMG_strctBytes mbufIndices,
    IMG_strctBytes mbufScratch, IMG_strctInts mbufWork,
    IMG_strctBytes mbufPaletteTables, IMG_strctInts mbufSearch,
    char sReason[])
{
    uint8_t *pTable;
    int iTableLength;
    uint8_t *pIndices;
    int iIndicesLength;
    uint8_t *pScratch;
    int iScratchLength;
    int *pWork;
    int iWorkLength;
    uint8_t *pPaletteTables;
    int iPaletteTablesLength;
    int *pSearch;
    int iSearchLength;
    GIFQ_strctQuantPalette palRecord;
    GIFQ_strctQuantPalette *pal;
    int iPixels;
    int iTableBytes;
    int bOk;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pTable = mbufTable.IMGBY_pData;
    iTableLength = mbufTable.IMGBY_iCount;
    pIndices = mbufIndices.IMGBY_pData;
    iIndicesLength = mbufIndices.IMGBY_iCount;
    pScratch = mbufScratch.IMGBY_pData;
    iScratchLength = mbufScratch.IMGBY_iCount;
    pWork = mbufWork.IMGIN_pData;
    iWorkLength = mbufWork.IMGIN_iCount;
    pPaletteTables = mbufPaletteTables.IMGBY_pData;
    iPaletteTablesLength = mbufPaletteTables.IMGBY_iCount;
    pSearch = mbufSearch.IMGIN_pData;
    iSearchLength = mbufSearch.IMGIN_iCount;

    /* The record is a local, its every vector the caller's, attached     */
    /* below, so a release at the end frees nothing; it runs anyway, so   */
    /* any vector the build made (none, with all seven attached) is not   */
    /* lost.                                                              */
    pal = &palRecord;
    GIFQ_Init(pal);
    bOk = FALSE;
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    if (bReserve && iTableEntries < 2)
    {   /* Reserving an index out of a table this small would leave   */
        /* no color at all.  Not reachable through GIF_TryEncode,     */
        /* whose table is at least two, but this is public.           */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: a reserved transparent index needs a table of at least two entries");
        goto GIF_TryQuantiseToPaletteInto_cleanup;
    }

    /* THE BUFFERS ARE TESTED BEFORE ANY WORK -- for a picture and table   */
    /* size that can size them: a sound 8-bit RGBA picture, 1 to           */
    /* GIF_PALETTE_ENTRIES entries.  Anything else passes on untested to   */
    /* the palette build, which refuses it in its own words, and           */
    /* GIF_TryQuantiseToPalette relies on that, handing such an input      */
    /* four-byte buffers.                                                  */
    if (imgIn != NULL && IMG_TryValidate(imgIn, NULL) &&
        imgIn->IMG_iChannels == IMG_CHANNELS_RGBA && imgIn->IMG_iBitsPerSample == IMG_BITS_8 &&
        iTableEntries >= 1 && iTableEntries <= GIF_PALETTE_ENTRIES)
    {   /* An input that sizes its buffers, every product fitting an int. */
        iPixels = imgIn->IMG_iWidth * imgIn->IMG_iHeight;
        iTableBytes = iTableEntries * GIF_RGB_STRIDE;

        /* The index array, and the error ints when dithering, must hold   */
        /* the image.                                                      */
        if (pIndices == NULL || iIndicesLength < iPixels ||
            (bDither && (pWork == NULL || iWorkLength < iPixels * GIF_CHANNELS)))
        {   /* A mapping buffer missing or too short: refused, naming both sizes. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF encode: the index array must be %d bytes or longer, and a dithered map's error buffer %d ints or longer",
                iPixels, iPixels * GIF_CHANNELS);
            goto GIF_TryQuantiseToPaletteInto_cleanup;
        }

        /* Then the color table, the palette's tables and the lookup   */
        /* stack; a null is refused.                                   */
        if (pTable == NULL || iTableLength < iTableBytes ||
            pPaletteTables == NULL || iPaletteTablesLength < GIF_QUANT_TABLE_BYTES ||
            pSearch == NULL || iSearchLength < GIF_QUANT_SEARCH_INTS)
        {   /* A table missing or shorter than the palette needs. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF encode: the color table needs %d bytes, the quantiser's palette tables %d bytes and its lookup stack %d ints",
                iTableBytes, GIF_QUANT_TABLE_BYTES, GIF_QUANT_SEARCH_INTS);
            goto GIF_TryQuantiseToPaletteInto_cleanup;
        }
    }
    else if (pPaletteTables == NULL || iPaletteTablesLength < GIF_QUANT_TABLE_BYTES ||
             pSearch == NULL || iSearchLength < GIF_QUANT_SEARCH_INTS)
    {   /* An input the build will refuse, but the palette's tables or the    */
        /* stack missing or short: refused here, in words of its own, since   */
        /* the attachment below would point into them before the build.       */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: the quantiser's palette tables need %d bytes and its lookup stack %d ints",
            GIF_QUANT_TABLE_BYTES, GIF_QUANT_SEARCH_INTS);
        goto GIF_TryQuantiseToPaletteInto_cleanup;
    }

    /* The palette's five tables, each a GIF_PALETTE_ENTRIES-long part of   */
    /* the caller's buffer, and the lookup stack's two halves -- each       */
    /* attached as the caller's (its own flag FALSE), so the build uses     */
    /* them in place.                                                       */
    pal->GIFQ_pRed = pPaletteTables;
    pal->GIFQ_iRedLength = GIF_PALETTE_ENTRIES;
    pal->GIFQ_bOwnRed = FALSE;
    pal->GIFQ_pGreen = pPaletteTables + GIF_PALETTE_ENTRIES;
    pal->GIFQ_iGreenLength = GIF_PALETTE_ENTRIES;
    pal->GIFQ_bOwnGreen = FALSE;
    pal->GIFQ_pBlue = pPaletteTables + (2 * GIF_PALETTE_ENTRIES);
    pal->GIFQ_iBlueLength = GIF_PALETTE_ENTRIES;
    pal->GIFQ_bOwnBlue = FALSE;
    pal->GIFQ_pSplitElt = pPaletteTables + (3 * GIF_PALETTE_ENTRIES);
    pal->GIFQ_iSplitEltLength = GIF_PALETTE_ENTRIES;
    pal->GIFQ_bOwnSplitElt = FALSE;
    pal->GIFQ_pSplitValue = pPaletteTables + (4 * GIF_PALETTE_ENTRIES);
    pal->GIFQ_iSplitValueLength = GIF_PALETTE_ENTRIES;
    pal->GIFQ_bOwnSplitValue = FALSE;
    pal->GIFQ_piSearchNode = pSearch;
    pal->GIFQ_iSearchNodeLength = GIF_QUANT_STACK_DEPTH;
    pal->GIFQ_bOwnSearchNode = FALSE;
    pal->GIFQ_piSearchDist = pSearch + GIF_QUANT_STACK_DEPTH;
    pal->GIFQ_iSearchDistLength = GIF_QUANT_STACK_DEPTH;
    pal->GIFQ_bOwnSearchDist = FALSE;

    if (!GIF_TryBuildQuantPaletteInto(imgIn, iTableEntries, bReserve, bDither, pal,
        IMG_Bytes(pScratch, iScratchLength), sReason))
    {   /* The palette builder declined; it says why. */
        goto GIF_TryQuantiseToPaletteInto_cleanup;
    }

    /* A palette built means the picture and table size were sound, so   */
    /* every buffer was tested above.                                    */
    if (bDither)
    {   /* Floyd-Steinberg: each pixel's error diffused into its forward   */
        /* neighbours.                                                     */
        if (!GIF_QuantiseDitherInto(imgIn, pal, IMG_Bytes(pIndices, iIndicesLength), IMG_Ints(pWork, iWorkLength)))
        {   /* A guard: the working buffer was tested above and the lookup   */
            /* stack is the caller's, attached, so neither can fail here.    */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF encode: the dither's working buffer (%d ints) or its lookup failed",
                imgIn->IMG_iWidth * imgIn->IMG_iHeight * GIF_CHANNELS);
            goto GIF_TryQuantiseToPaletteInto_cleanup;
        }
    }
    else
    {   /* Decide every pixel on its own. */
        if (!GIF_QuantiseThreshold(imgIn, pal, IMG_Bytes(pIndices, iIndicesLength)))
        {   /* A guard: the indices were tested above and the lookup       */
            /* stack is the caller's, attached, so the mapping cannot be   */
            /* refused here.                                               */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF: native allocation, append or buffer operation failed");
            goto GIF_TryQuantiseToPaletteInto_cleanup;
        }
    }

    /* The palette in the wire form, into the caller's table. */
    if (!GIF_TryFillQuantTable(pal, iTableEntries, IMG_Bytes(pTable, iTableLength)))
    {   /* A guard: the table was tested above, and the palette is built. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: the color table needs %d bytes",
            iTableEntries * GIF_RGB_STRIDE);
        goto GIF_TryQuantiseToPaletteInto_cleanup;
    }

    /* An adaptive palette and the image mapped into it. */
    bOk = TRUE;

    /* The local record released: with every vector the caller's it   */
    /* frees nothing, and the caller's buffers stay the caller's.     */
GIF_TryQuantiseToPaletteInto_cleanup:
    GIFQ_Release(&pal);

    /* TRUE only when the palette is built and every pixel mapped into it. */
    return(bOk);
}

/*----------------------------------------------------------------------------*/
/* GIF_BuildQuantTable:                                                       */
/*                                                                            */
/* Flattens a GIFQ_strctQuantPalette into the wire form the color table       */
/* writer wants: three bytes an entry, red then green then blue.  THE         */
/* ALLOCATING FORM: it makes the table and fills it through                   */
/* GIF_TryFillQuantTable, the one implementation.                             */
/*                                                                            */
/* Arguments:                                                                 */
/*     palIn         : The palette to flatten.  For a non-empty table, a      */
/*                     null pointer or channels shorter than the count are    */
/*                     refused.                                               */
/*     iTableEntries : How many entries the table carries; a negative or      */
/*                     overlarge count is refused.                            */
/*                                                                            */
/* Returns:                                                                   */
/*     uint8_t *     : iTableEntries * 3 RGB bytes, ready to write, the       */
/*                     caller's to free; null when an argument is refused or  */
/*                     memory runs out.  Zero entries give a non-null empty   */
/*                     allocation, also the caller's to free.                 */
/*----------------------------------------------------------------------------*/

uint8_t *GIF_BuildQuantTable(const GIFQ_strctQuantPalette *palIn, int iTableEntries)
{
    uint8_t *pTable;

    /* The count, and for a non-empty table the palette's three channels,   */
    /* checked first.                                                       */
    if (iTableEntries < 0 || iTableEntries > INT_MAX / GIF_RGB_STRIDE ||
        (iTableEntries > 0 &&
        (palIn == NULL || palIn->GIFQ_pRed == NULL ||
        palIn->GIFQ_pGreen == NULL || palIn->GIFQ_pBlue == NULL ||
        iTableEntries > palIn->GIFQ_iRedLength ||
        iTableEntries > palIn->GIFQ_iGreenLength ||
        iTableEntries > palIn->GIFQ_iBlueLength)))
    {   /* Refused before any array is indexed. */
        return(NULL);
    }

    /* Exactly the table's size on the wire. */
    pTable = Gif_Allocate(iTableEntries * GIF_RGB_STRIDE, sizeof(*pTable));

    if (pTable == NULL)
    {   /* No memory for the table: null, with nothing half-written. */
        return(NULL);
    }

    /* Filled by the one implementation; the checks above are its own,   */
    /* so it cannot refuse here.                                         */
    GIF_TryFillQuantTable(palIn, iTableEntries, IMG_Bytes(pTable, iTableEntries * GIF_RGB_STRIDE));

    /* The flattened table, the caller's to write. */
    return(pTable);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryFillQuantTable:                                                     */
/*                                                                            */
/* Flattens a GIFQ_strctQuantPalette into the caller's buffer in the wire     */
/* form the color table writer wants: three bytes an entry, red then green    */
/* then blue.  GIF_BuildQuantTable is the allocating cover.  Only the         */
/* entries' bytes are written, however long the buffer is.                    */
/*                                                                            */
/* Arguments:                                                                 */
/*     palIn         : The palette to flatten.                                */
/*     iTableEntries : How many entries the table carries.                    */
/*     mbufTable     : Receives iTableEntries * 3 bytes; that or longer.      */
/*                                                                            */
/* Returns:                                                                   */
/*     int           : TRUE when the table is written; FALSE for a missing    */
/*                     palette or buffer, a count the palette does not hold,  */
/*                     or a short buffer.                                     */
/*----------------------------------------------------------------------------*/

int GIF_TryFillQuantTable(const GIFQ_strctQuantPalette *palIn, int iTableEntries,
    IMG_strctBytes mbufTable)
{
    uint8_t *pTable;
    int iTableLength;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pTable = mbufTable.IMGBY_pData;
    iTableLength = mbufTable.IMGBY_iCount;

    /* The same checks as the allocating form, and the buffer's length. */
    if (iTableEntries < 0 || iTableEntries > INT_MAX / GIF_RGB_STRIDE ||
        (iTableEntries > 0 &&
        (palIn == NULL || palIn->GIFQ_pRed == NULL ||
        palIn->GIFQ_pGreen == NULL || palIn->GIFQ_pBlue == NULL ||
        iTableEntries > palIn->GIFQ_iRedLength ||
        iTableEntries > palIn->GIFQ_iGreenLength ||
        iTableEntries > palIn->GIFQ_iBlueLength ||
        pTable == NULL || iTableLength < iTableEntries * GIF_RGB_STRIDE)))
    {   /* Refuse before writing any of the buffer. */
        return(FALSE);
    }

    for (i = 0; i < iTableEntries; i++)
    {   /* One entry per iteration. */
        pTable[(i * GIF_RGB_STRIDE)]     = palIn->GIFQ_pRed[i];
        pTable[(i * GIF_RGB_STRIDE) + 1] = palIn->GIFQ_pGreen[i];
        pTable[(i * GIF_RGB_STRIDE) + 2] = palIn->GIFQ_pBlue[i];
    }

    /* The flattened table is in the caller's buffer. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Gif_ReadRgba:                                                              */
/*                                                                            */
/* One pixel of an 8-bit picture of one to four channels, widened to RGBA     */
/* exactly as IMG_TryConvertChannels widens it: grey into all three colors,   */
/* an absent alpha opaque.  GIF_TryEncodeSizes reads a source this way, so    */
/* it judges the very samples GIF_TryEncodeInto later widens into a buffer.   */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn   : The picture, validated, 8-bit.                               */
/*     iPixel  : The pixel's index in reading order.                          */
/*     piRed   : Receives red.                                                */
/*     piGreen : Receives green.                                              */
/*     piBlue  : Receives blue.                                               */
/*     piAlpha : Receives alpha.                                              */
/*                                                                            */
/* Returns:                                                                   */
/*     void    : The four samples are written through the pointers.           */
/*----------------------------------------------------------------------------*/

static void Gif_ReadRgba(const IMG_strctBuffer *imgIn, int iPixel, int *piRed, int *piGreen,
    int *piBlue, int *piAlpha)
{
    int iSrc;

    /* The pixel's first sample. */
    iSrc = iPixel * imgIn->IMG_iChannels;

    if (imgIn->IMG_iChannels == IMG_CHANNELS_RGBA)
    {   /* Already RGBA: read as it is. */
        *piRed   = (int)imgIn->IMG_pSamples8[iSrc];
        *piGreen = (int)imgIn->IMG_pSamples8[iSrc + 1];
        *piBlue  = (int)imgIn->IMG_pSamples8[iSrc + 2];
        *piAlpha = (int)imgIn->IMG_pSamples8[iSrc + 3];
    }
    else if (imgIn->IMG_iChannels == IMG_CHANNELS_RGB)
    {   /* RGB: the three colors, opaque. */
        *piRed   = (int)imgIn->IMG_pSamples8[iSrc];
        *piGreen = (int)imgIn->IMG_pSamples8[iSrc + 1];
        *piBlue  = (int)imgIn->IMG_pSamples8[iSrc + 2];
        *piAlpha = IMG_OPAQUE_8;
    }
    else if (imgIn->IMG_iChannels == IMG_CHANNELS_GRAY_ALPHA)
    {   /* Grey and alpha: the grey into all three colors, the alpha carried. */
        *piRed   = (int)imgIn->IMG_pSamples8[iSrc];
        *piGreen = (int)imgIn->IMG_pSamples8[iSrc];
        *piBlue  = (int)imgIn->IMG_pSamples8[iSrc];
        *piAlpha = (int)imgIn->IMG_pSamples8[iSrc + 1];
    }
    else
    {   /* Grey: into all three colors, opaque. */
        *piRed   = (int)imgIn->IMG_pSamples8[iSrc];
        *piGreen = (int)imgIn->IMG_pSamples8[iSrc];
        *piBlue  = (int)imgIn->IMG_pSamples8[iSrc];
        *piAlpha = IMG_OPAQUE_8;
    }
}

/*----------------------------------------------------------------------------*/
/* Gif_SingleFrameBound:                                                      */
/*                                                                            */
/* The most bytes a one-frame file of this many pixels and this table can     */
/* take: GIF_TryEncodeSizes' output size, and the figure GIF_TryEncodeInto's  */
/* overflow refusal says always suffices, worked in one place so the two can  */
/* never part.                                                                */
/*                                                                            */
/* Arguments:                                                                 */
/*     lPixels       : The picture's pixel count, 0 or more.                  */
/*     iTableEntries : The color table's entries, 2 to GIF_PALETTE_ENTRIES.   */
/*                                                                            */
/* Returns:                                                                   */
/*     int64_t       : The bound, in 64 bits, since it can pass an int; a     */
/*                     caller refuses one that does.                          */
/*----------------------------------------------------------------------------*/
static int64_t Gif_SingleFrameBound(int64_t lPixels, int iTableEntries)
{
    int64_t lCodes;
    int64_t lDataBytes;
    int iMinCodeSize;
    int iPerReset;

    /* The minimum code size, as the encode works it: the table's width   */
    /* in bits, floored at two.                                           */
    iMinCodeSize = GIF_ENCODE_MIN_WIDTH;

    while ((1 << iMinCodeSize) < iTableEntries)
    {   /* One doubling per iteration. */
        iMinCodeSize = iMinCodeSize + 1;
    }

    /* The raster's bound.  Every code is at most 12 bits.  The data       */
    /* codes are at most one a pixel; the dictionary refills after at      */
    /* least iPerReset learned strings, each one data code, so the clear   */
    /* codes are at most one per iPerReset data codes; and there are the   */
    /* first clear and the end code.  Two codes of slack are added.        */
    iPerReset = GIF_LZW_CODE_LIMIT - ((1 << iMinCodeSize) + 2) + 1;
    lCodes = lPixels + (lPixels / (int64_t)iPerReset) + 4;
    lDataBytes = ((lCodes * 12) + 7) / 8;

    /* The whole file: signature 6, screen descriptor 7, the table, a      */
    /* graphic control extension 8, the image descriptor 10, the minimum   */
    /* code size 1, the data with a length byte per 255, the terminator    */
    /* 1, the trailer 1.                                                   */
    return(6 + 7 + ((int64_t)iTableEntries * GIF_RGB_STRIDE) + 8 + 10 + 1 +
           lDataBytes + ((lDataBytes + GIF_SUB_BLOCK_MAX - 1) / GIF_SUB_BLOCK_MAX) + 1 + 1);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryEncodeSizes:                                                        */
/*                                                                            */
/* Says what GIF_TryEncodeInto needs to write one image, making every         */
/* refusal the encode would make -- the source's shape and size, the          */
/* options, partial alpha, a transparency mode the image cannot have -- so    */
/* a caller can size its buffers and know the image will be written.  It      */
/* reads the image once (alpha, and whether its colors fit the table, the     */
/* exact palette's own test) on this call's own stack, allocating nothing.    */
/*                                                                            */
/* The image-sized buffers it reports, each 0 when unused: the indices (a     */
/* byte a pixel, always); an RGBA copy for a source of one to three           */
/* channels (four bytes a pixel); and, only when the colors do not fit the    */
/* table so the quantiser runs, its scratch (four bytes a pixel) and, with    */
/* dithering on, the dither's working ints (four a pixel).  The fixed-size    */
/* ones are GIF_ENCODE_TABLE_BYTES, GIF_ENCODE_MAP_ENTRIES and                */
/* GIF_QUANT_SEARCH_INTS.                                                     */
/*                                                                            */
/* The output size is a BOUND, provable from the format: the signature,       */
/* screen descriptor, color table, a graphic control extension, the image     */
/* descriptor and the trailer, and an LZW raster of at most one 12-bit code   */
/* a pixel, plus a clear code each time the dictionary refills, the first     */
/* clear and the end code, packed into 255-byte sub-blocks each with its      */
/* length byte, the minimum-code-size byte and the terminator.  A bound past  */
/* the largest int is refused.  Each pixel is widened with Gif_ReadRgba, and  */
/* the two size limits make one refusal, after the alpha.                     */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn          : Source image, 8-bit, one to four channels.  A null    */
/*                      pointer is refused.                                   */
/*     optIn          : Encode options, or null for the defaults.             */
/*     piOutputBytes  : Receives the output bound.  A null pointer is         */
/*                      refused, as for the next four.                        */
/*     piIndexBytes   : Receives the indices' bytes.                          */
/*     piRgbaBytes    : Receives the RGBA copy's bytes, or 0.                 */
/*     piScratchBytes : Receives the quantiser's scratch bytes, or 0.         */
/*     piWorkInts     : Receives the dither's working ints, or 0.             */
/*     sReason        : Receives "" or why the image would be refused.        */
/*                                                                            */
/* Returns:                                                                   */
/*     int            : TRUE when the image can be written and every size     */
/*                      stands.                                               */
/*----------------------------------------------------------------------------*/

int GIF_TryEncodeSizes(const IMG_strctBuffer *imgIn, const GIFOPT_strctEncodeOptions *optIn,
    int *piOutputBytes, int *piIndexBytes, int *piRgbaBytes, int *piScratchBytes,
    int *piWorkInts, char sReason[])
{
    GIFD_strctEntry arrSeen[GIF_EXACT_SEEN_ENTRIES];
    GIFOPT_strctEncodeOptions optDefault;
    const GIFOPT_strctEncodeOptions *optUse;
    int64_t lPixels;
    int64_t lTotal;
    int iTableEntries;
    int iPixels;
    int iRed;
    int iGreen;
    int iBlue;
    int iAlpha;
    int bHasHoles;
    int bReserve;
    int bQuantise;
    int iUsable;
    int iCount;
    int iKey;
    int iIndex;
    int i;

    /* The five output pointers checked first. */
    if (piOutputBytes == NULL || piIndexBytes == NULL || piRgbaBytes == NULL ||
        piScratchBytes == NULL || piWorkInts == NULL)
    {   /* The sizes have nowhere to go. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Fail closed: no size unless every check passes. */
    *piOutputBytes = 0;
    *piIndexBytes = 0;
    *piRgbaBytes = 0;
    *piScratchBytes = 0;
    *piWorkInts = 0;
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    /* The source's own checks, in the order and words of the encode. */
    if (imgIn == NULL)
    {   /* Missing argument, not bad data. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: null imgIn argument");
        return(FALSE);
    }

    if (!IMG_TryValidate(imgIn, sReason))
    {   /* A malformed buffer; the validator says which field. */
        Gif_PrefixReason(sReason, IMG_REASON_BYTES, "GIF encode: ");
        return(FALSE);
    }

    if (imgIn->IMG_iBitsPerSample != IMG_BITS_8)
    {   /* GIF carries only 8-bit samples. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: the source is %d-bit, and GIF carries only 8-bit samples",
            imgIn->IMG_iBitsPerSample);
        return(FALSE);
    }

    if (imgIn->IMG_iWidth > GIF_MAX_DIMENSION || imgIn->IMG_iHeight > GIF_MAX_DIMENSION)
    {   /* The screen fields are unsigned 16-bit. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: %dx%d exceeds the largest screen a GIF can declare, %d per side",
            imgIn->IMG_iWidth, imgIn->IMG_iHeight, GIF_MAX_DIMENSION);
        return(FALSE);
    }

    if (optIn == NULL)
    {   /* Null options mean the defaults. */
        optDefault = GIF_DefaultEncodeOptions();
        optUse = &optDefault;
    }
    else
    {   /* The caller's own settings. */
        optUse = optIn;
    }

    if (!GIF_TryResolveTableSize(optUse->GIFOPT_iPaletteSize, &iTableEntries,
        sReason))
    {   /* A palette size outside the permitted range. */
        return(FALSE);
    }

    /* The picture validated, so its pixel count fits an int; the RGBA   */
    /* copy's four bytes a pixel are worked in 64 bits, below.           */
    iPixels = imgIn->IMG_iWidth * imgIn->IMG_iHeight;
    lPixels = (int64_t)iPixels;

    /* Partial alpha refused, holes noted -- GIF_TryClassifyAlpha's test   */
    /* and words, over the samples as they will be widened.                */
    bHasHoles = FALSE;

    for (i = 0; i < iPixels; i++)
    {   /* One pixel's alpha per iteration. */
        Gif_ReadRgba(imgIn, i, &iRed, &iGreen, &iBlue, &iAlpha);

        if (iAlpha == 0)
        {   /* A hole. */
            bHasHoles = TRUE;
        }
        else if (iAlpha != IMG_OPAQUE_8)
        {   /* Partial alpha, which the format cannot carry. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF encode: pixel (%d, %d) has alpha %d, and GIF carries only fully opaque or fully transparent pixels",
                (i % imgIn->IMG_iWidth), (i / imgIn->IMG_iWidth), iAlpha);
            return(FALSE);
        }
    }

    if (!GIF_TryResolveTransparency(optUse->GIFOPT_iTransparency, bHasHoles,
        &bReserve, sReason))
    {   /* An unknown mode, or "none" asked of an image with holes. */
        return(FALSE);
    }

    /* The worst-case file, worked where GIF_TryEncodeInto's overflow   */
    /* refusal works it too, so the two figures cannot part.            */
    lTotal = Gif_SingleFrameBound(lPixels, iTableEntries);

    if (lTotal > (int64_t)INT_MAX || lPixels * GIF_CHANNELS > (int64_t)INT_MAX)
    {   /* A worst-case file, or a four-byte-a-pixel buffer, past an int:   */
        /* refused after the alpha, in one refusal.                         */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: a %dx%d image's worst-case buffers pass two gigabytes",
            imgIn->IMG_iWidth, imgIn->IMG_iHeight);
        return(FALSE);
    }

    /* Whether the colors fit the table: the exact palette's own count,   */
    /* stopping at the first color too many.                              */
    if (bReserve)
    {   /* Entry 0 is the hole, so one fewer color fits. */
        iUsable = iTableEntries - 1;
    }
    else
    {   /* Every entry is a color. */
        iUsable = iTableEntries;
    }

    /* The map emptied, no color counted, and no quantising until a color   */
    /* does not fit.                                                        */
    Gif_MapClear(arrSeen, GIF_EXACT_SEEN_ENTRIES);
    iCount = 0;
    bQuantise = FALSE;

    for (i = 0; i < iPixels && !bQuantise; i++)
    {   /* One pixel per iteration, until a color does not fit. */
        Gif_ReadRgba(imgIn, i, &iRed, &iGreen, &iBlue, &iAlpha);

        if (bReserve && iAlpha == 0)
        {   /* A hole names the reserved index; its color plays no part. */
            continue;
        }

        /* The color's packed key, as the exact palette packs it. */
        iKey = (iRed << 16) | (iGreen << 8) | iBlue;

        if (!Gif_MapFind(arrSeen, GIF_EXACT_SEEN_ENTRIES, iKey, &iIndex))
        {   /* A new color: it takes a slot, or the quantiser is needed. */
            if (iCount >= iUsable)
            {   /* One color too many for the table. */
                bQuantise = TRUE;
            }
            else
            {   /* Remembered, one more slot taken. */
                Gif_MapInsert(arrSeen, GIF_EXACT_SEEN_ENTRIES, iKey, iCount);
                iCount = iCount + 1;
            }
        }
    }

    /* The sizes. */
    *piOutputBytes = (int)lTotal;
    *piIndexBytes = iPixels;

    if (imgIn->IMG_iChannels != IMG_CHANNELS_RGBA)
    {   /* A source of one to three channels is widened into a copy. */
        *piRgbaBytes = iPixels * GIF_CHANNELS;
    }

    if (bQuantise)
    {   /* The quantiser runs: its scratch, and the dither's ints if on. */
        *piScratchBytes = iPixels * GIF_CHANNELS;

        if (optUse->GIFOPT_bDither)
        {   /* Dithering: four working ints a pixel. */
            *piWorkInts = iPixels * GIF_CHANNELS;
        }
    }

    /* The image can be written, into buffers of these sizes. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryEncodeInto:                                                         */
/*                                                                            */
/* Writes one image as a GIF into a window of the caller's output buffer      */
/* (iOutCapacity bytes at iOutOffset), with the caller's buffers, so          */
/* nothing is allocated.  GIF_TryEncodeSizes says what each must hold; each   */
/* may be longer, and only what the image needs is used:                      */
/*                                                                            */
/*     mbufRgba       : the RGBA copy of a source of one to three channels    */
/*                      (null for an RGBA source);                            */
/*     mbufIndices    : one palette index a pixel;                            */
/*     mbufScratch    : the quantiser's scratch (null when the colors fit);   */
/*     mbufWork       : the dither's working ints (null unless dithering a    */
/*                      quantised image);                                     */
/*     mbufTables     : GIF_ENCODE_TABLE_BYTES -- the color table, the        */
/*                      quantiser's palette tables, the LZW pending           */
/*                      sub-block;                                            */
/*     mbufSeen       : GIF_EXACT_SEEN_ENTRIES -- the colors-seen map;        */
/*     mbufDictionary : GIF_DICTIONARY_SLOTS -- the LZW dictionary;           */
/*     mbufSearch     : GIF_QUANT_SEARCH_INTS, the quantiser's lookup stack.  */
/*                                                                            */
/* The file is GIF_TryEncode's, byte for byte: the exact palette first, the   */
/* quantiser only when the colors do not fit.  A window too small for the     */
/* file sets *pbOverflow and refuses; anything already written there is       */
/* undefined.  Any other refusal leaves *pbOverflow FALSE.  A null table is   */
/* refused.                                                                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn          : Source image, 8-bit, one to four channels.  Refused   */
/*                      as GIF_TryEncodeSizes refuses it.                     */
/*     optIn          : Encode options, or null for the defaults.             */
/*     mbufRgba       : The RGBA copy, its length with it.                    */
/*     mbufIndices    : The indices.                                          */
/*     mbufScratch    : The quantiser's scratch.                              */
/*     mbufWork       : The dither's ints.                                    */
/*     mbufTables     : The fixed tables.                                     */
/*     mbufSeen       : The colors-seen map, its length in entries.           */
/*     mbufDictionary : The LZW dictionary, its length in entries.            */
/*     mbufSearch     : The lookup stack.                                     */
/*     mbufOut        : The output buffer, its whole length with it.          */
/*     iOutOffset     : Where the window starts.                              */
/*     iOutCapacity   : The window's length.                                  */
/*     piWritten      : Receives the file's length.  A null pointer is        */
/*                      refused, as for the next.                             */
/*     pbOverflow     : Receives TRUE when the window was too small.          */
/*     sReason        : Receives "" or why the image was refused.             */
/*                                                                            */
/* Returns:                                                                   */
/*     int            : TRUE when the whole file is in the window.            */
/*----------------------------------------------------------------------------*/

int GIF_TryEncodeInto(const IMG_strctBuffer *imgIn, const GIFOPT_strctEncodeOptions *optIn,
    IMG_strctBytes mbufRgba, IMG_strctBytes mbufIndices,
    IMG_strctBytes mbufScratch, IMG_strctInts mbufWork,
    IMG_strctBytes mbufTables, GIF_strctEntries mbufSeen, GIF_strctEntries mbufDictionary,
    IMG_strctInts mbufSearch, IMG_strctBytes mbufOut, int iOutOffset,
    int iOutCapacity, int *piWritten, int *pbOverflow, char sReason[])
{
    uint8_t *pRgba;
    int iRgbaLength;
    uint8_t *pIndices;
    int iIndicesLength;
    uint8_t *pScratch;
    int iScratchLength;
    int *pWork;
    int iWorkLength;
    uint8_t *pTables;
    int iTablesLength;
    GIFD_strctEntry *pSeen;
    int iSeenLength;
    GIFD_strctEntry *pDictionary;
    int iDictionaryLength;
    int *pSearch;
    int iSearchLength;
    uint8_t *pOut;
    int iOutLength;
    IMG_strctBuffer imgWide;
    GIFOPT_strctEncodeOptions optDefault;
    BYTEW_strctWriter writerRecord;
    const GIFOPT_strctEncodeOptions *optUse;
    const IMG_strctBuffer *imgUse;
    BYTEW_strctWriter *bwOut;
    uint8_t *pTable;
    uint8_t *pQuantTables;
    uint8_t *pPending;
    int iTableEntries;
    int iColorCount;
    int iMinCodeSize;
    int iPixels;
    int64_t lRgbaBytes;
    int iRed;
    int iGreen;
    int iBlue;
    int iAlpha;
    int bHasHoles;
    int bReserve;
    int bTooMany;
    int bWriterReady;
    int bOk;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pRgba = mbufRgba.IMGBY_pData;
    iRgbaLength = mbufRgba.IMGBY_iCount;
    pIndices = mbufIndices.IMGBY_pData;
    iIndicesLength = mbufIndices.IMGBY_iCount;
    pScratch = mbufScratch.IMGBY_pData;
    iScratchLength = mbufScratch.IMGBY_iCount;
    pWork = mbufWork.IMGIN_pData;
    iWorkLength = mbufWork.IMGIN_iCount;
    pTables = mbufTables.IMGBY_pData;
    iTablesLength = mbufTables.IMGBY_iCount;
    pSeen = mbufSeen.GIFEN_pData;
    iSeenLength = mbufSeen.GIFEN_iCount;
    pDictionary = mbufDictionary.GIFEN_pData;
    iDictionaryLength = mbufDictionary.GIFEN_iCount;
    pSearch = mbufSearch.IMGIN_pData;
    iSearchLength = mbufSearch.IMGIN_iCount;
    pOut = mbufOut.IMGBY_pData;
    iOutLength = mbufOut.IMGBY_iCount;

    /* The two result pointers checked first. */
    if (piWritten == NULL || pbOverflow == NULL)
    {   /* The results have nowhere to go. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Fail closed: nothing written, no overflow, no writer yet. */
    *piWritten = 0;
    *pbOverflow = FALSE;
    bwOut = &writerRecord;
    memset(bwOut, 0, sizeof(*bwOut));
    bWriterReady = FALSE;
    bOk = FALSE;
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    if (pOut == NULL || iOutLength < 0 || iOutOffset < 0 || iOutCapacity < 0 ||
        iOutOffset > iOutLength || iOutCapacity > iOutLength - iOutOffset)
    {   /* The window does not lie inside the buffer given. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: the output window is not inside the buffer given");
        goto GIF_TryEncodeInto_cleanup;
    }

    /* The source's own checks, in the encode's words. */
    if (imgIn == NULL)
    {   /* Missing argument, not bad data. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: null imgIn argument");
        goto GIF_TryEncodeInto_cleanup;
    }

    if (!IMG_TryValidate(imgIn, sReason))
    {   /* A malformed buffer; the validator says which field. */
        Gif_PrefixReason(sReason, IMG_REASON_BYTES, "GIF encode: ");
        goto GIF_TryEncodeInto_cleanup;
    }

    if (imgIn->IMG_iBitsPerSample != IMG_BITS_8)
    {   /* GIF carries only 8-bit samples. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: the source is %d-bit, and GIF carries only 8-bit samples",
            imgIn->IMG_iBitsPerSample);
        goto GIF_TryEncodeInto_cleanup;
    }

    if (imgIn->IMG_iWidth > GIF_MAX_DIMENSION || imgIn->IMG_iHeight > GIF_MAX_DIMENSION)
    {   /* The screen fields are unsigned 16-bit. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: %dx%d exceeds the largest screen a GIF can declare, %d per side",
            imgIn->IMG_iWidth, imgIn->IMG_iHeight, GIF_MAX_DIMENSION);
        goto GIF_TryEncodeInto_cleanup;
    }

    if (optIn == NULL)
    {   /* Null options mean the defaults. */
        optDefault = GIF_DefaultEncodeOptions();
        optUse = &optDefault;
    }
    else
    {   /* The caller's own settings. */
        optUse = optIn;
    }

    if (!GIF_TryResolveTableSize(optUse->GIFOPT_iPaletteSize, &iTableEntries,
        sReason))
    {   /* A palette size outside the permitted range. */
        goto GIF_TryEncodeInto_cleanup;
    }

    /* The fixed tables, each long enough, in one refusal naming every   */
    /* size; a null is refused and the maps are counted in entries.      */
    if (pTables == NULL || iTablesLength < GIF_ENCODE_TABLE_BYTES ||
        pSeen == NULL || iSeenLength < GIF_EXACT_SEEN_ENTRIES ||
        pDictionary == NULL || iDictionaryLength < GIF_DICTIONARY_SLOTS ||
        pSearch == NULL || iSearchLength < GIF_QUANT_SEARCH_INTS)
    {   /* A fixed table missing or short. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: the tables need a %d-byte color table, %d bytes of palette tables and a %d-byte sub-block buffer, the maps %d and %d entries and the lookup stack %d ints",
            GIF_PALETTE_ENTRIES * GIF_RGB_STRIDE, GIF_QUANT_TABLE_BYTES, GIF_SUB_BLOCK_MAX,
            GIF_EXACT_SEEN_ENTRIES, GIF_DICTIONARY_SLOTS, GIF_QUANT_SEARCH_INTS);
        goto GIF_TryEncodeInto_cleanup;
    }

    /* Then the indices, and the RGBA copy a source of one to three         */
    /* channels is widened into, in one refusal.  The                       */
    /* picture validated, so its pixel count fits an int; the copy's four   */
    /* bytes a pixel are worked in 64 bits.                                 */
    iPixels = imgIn->IMG_iWidth * imgIn->IMG_iHeight;
    lRgbaBytes = 0;

    if (imgIn->IMG_iChannels != IMG_CHANNELS_RGBA)
    {   /* A source to widen: the copy holds four bytes a pixel. */
        lRgbaBytes = (int64_t)iPixels * GIF_CHANNELS;
    }

    if (pIndices == NULL || iIndicesLength < iPixels ||
        (lRgbaBytes > 0 && (pRgba == NULL || (int64_t)iRgbaLength < lRgbaBytes)))
    {   /* The index array, or a needed RGBA copy, missing or short. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: the index array must be %d bytes or longer, and a widened copy %lld bytes",
            iPixels, (long long)lRgbaBytes);
        goto GIF_TryEncodeInto_cleanup;
    }

    /* The three tables within pTables, end to end. */
    pTable = pTables;
    pQuantTables = pTables + (GIF_PALETTE_ENTRIES * GIF_RGB_STRIDE);
    pPending = pQuantTables + GIF_QUANT_TABLE_BYTES;

    /* EVERYTHING BELOW WORKS IN RGBA, the decoder's shape too, so the   */
    /* round trip compares like with like and the alpha test has a       */
    /* channel to look at whatever the caller handed in.  A source of    */
    /* one to three channels is widened into the caller's copy, as       */
    /* IMG_TryConvertChannels widens it, and a picture record of this    */
    /* call's own is laid over that copy, freeing nothing.               */
    if (imgIn->IMG_iChannels == IMG_CHANNELS_RGBA)
    {   /* Already the shape this encoder works in. */
        imgUse = imgIn;
    }
    else
    {   /* Widened into the caller's copy, tested above. */
        for (i = 0; i < iPixels; i++)
        {   /* One pixel per iteration, widened into its four samples. */
            Gif_ReadRgba(imgIn, i, &iRed, &iGreen, &iBlue, &iAlpha);
            pRgba[(i * GIF_CHANNELS)]     = (uint8_t)iRed;
            pRgba[(i * GIF_CHANNELS) + 1] = (uint8_t)iGreen;
            pRgba[(i * GIF_CHANNELS) + 2] = (uint8_t)iBlue;
            pRgba[(i * GIF_CHANNELS) + 3] = (uint8_t)iAlpha;
        }

        /* The record over the copy: the picture's shape and the copy's   */
        /* samples, freeing neither.                                      */
        IMG_Init(&imgWide);
        imgWide.IMG_iWidth = imgIn->IMG_iWidth;
        imgWide.IMG_iHeight = imgIn->IMG_iHeight;
        imgWide.IMG_iChannels = IMG_CHANNELS_RGBA;
        imgWide.IMG_iBitsPerSample = IMG_BITS_8;
        imgWide.IMG_pSamples8 = pRgba;
        imgWide.IMG_iSamples8Length = iPixels * GIF_CHANNELS;
        imgWide.IMG_bOwnsSamples8 = FALSE;
        imgUse = &imgWide;
    }

    /* Check exact binary transparency before selecting the table policy. */
    if (!GIF_TryClassifyAlpha(imgUse, &bHasHoles, sReason))
    {   /* Partial alpha, which the format cannot express. */
        goto GIF_TryEncodeInto_cleanup;
    }

    if (!GIF_TryResolveTransparency(optUse->GIFOPT_iTransparency, bHasHoles,
        &bReserve, sReason))
    {   /* An unknown mode, or "none" asked of an image with holes. */
        goto GIF_TryEncodeInto_cleanup;
    }

    /* THE EXACT PALETTE IS TRIED FIRST, ALWAYS: when the image fits it   */
    /* is lossless and no quantiser can improve on it, so the quantiser   */
    /* runs only on images the exact path cannot write at all.  Only a    */
    /* palette overflow selects the quantiser.                            */
    if (!GIF_TryBuildExactPaletteInto(imgUse, iTableEntries, bReserve,
        IMG_Bytes(pTable, GIF_PALETTE_ENTRIES * GIF_RGB_STRIDE), IMG_Bytes(pIndices, iIndicesLength),
        GIF_Entries(pSeen, GIF_EXACT_SEEN_ENTRIES), &iColorCount, &bTooMany, sReason))
    {   /* The exact palette was refused. */
        if (!bTooMany)
        {   /* Not an overflow: the quantiser would not help. */
            goto GIF_TryEncodeInto_cleanup;
        }

        if (pScratch == NULL || (int64_t)iScratchLength < (int64_t)iPixels * GIF_CHANNELS ||
            (optUse->GIFOPT_bDither &&
             (pWork == NULL || (int64_t)iWorkLength < (int64_t)iPixels * GIF_CHANNELS)))
        {   /* The quantiser's buffers missing or short. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF encode: the image needs quantising: its scratch needs %d bytes (and %d working ints when dithering)",
                iPixels * GIF_CHANNELS, iPixels * GIF_CHANNELS);
            goto GIF_TryEncodeInto_cleanup;
        }

        /* Only a palette overflow selects the approximate path. */
        if (!GIF_TryQuantiseToPaletteInto(imgUse, iTableEntries, bReserve, optUse->GIFOPT_bDither,
            IMG_Bytes(pTable, GIF_PALETTE_ENTRIES * GIF_RGB_STRIDE), IMG_Bytes(pIndices, iIndicesLength),
            IMG_Bytes(pScratch, iScratchLength), IMG_Ints(pWork, iWorkLength),
            IMG_Bytes(pQuantTables, GIF_QUANT_TABLE_BYTES), IMG_Ints(pSearch, iSearchLength),
            sReason))
        {   /* The quantiser declined; it says why. */
            goto GIF_TryEncodeInto_cleanup;
        }
    }

    /* THE MINIMUM CODE SIZE IS THE TABLE'S WIDTH IN BITS, floored at   */
    /* two: GIF89a's Appendix F has a one-bit image declare 2.          */
    iMinCodeSize = GIF_ENCODE_MIN_WIDTH;

    while ((1 << iMinCodeSize) < iTableEntries)
    {   /* One doubling per iteration, at most six, from 4 to 256. */
        iMinCodeSize = iMinCodeSize + 1;
    }

    /* A writer over the window that never grows: a write past its end   */
    /* is refused and flags the overflow.                                */
    if (!BYTEW_OverBuffer(bwOut, IMG_Bytes(pOut + iOutOffset, iOutCapacity)))
    {   /* The window could not be bound. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: the output window could not be written");
        goto GIF_TryEncodeInto_cleanup;
    }

    /* The writer is bound; the cleanup releases it from here on. */
    bWriterReady = TRUE;

    /* The signature, the screen and the global table. */
    if (!GIF_WriteScreenDescriptor(bwOut, imgUse->IMG_iWidth, imgUse->IMG_iHeight,
        iTableEntries, IMG_Bytes(pTable, iTableEntries * GIF_RGB_STRIDE)))
    {   /* The window filled, or the write was refused. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: native allocation, append or buffer operation failed");
        goto GIF_TryEncodeInto_cleanup;
    }

    if (bReserve)
    {   /* Declare the reserved entry, without which it would just be an   */
        /* unused black.                                                   */
        if (!GIF_WriteGraphicControl(bwOut, 0))
        {   /* The window filled, or the write was refused. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF: native allocation, append or buffer operation failed");
            goto GIF_TryEncodeInto_cleanup;
        }
    }

    /* One frame filling the screen. */
    if (!GIF_WriteImageDescriptor(bwOut, imgUse->IMG_iWidth, imgUse->IMG_iHeight))
    {   /* The window filled, or the write was refused. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: native allocation, append or buffer operation failed");
        goto GIF_TryEncodeInto_cleanup;
    }

    /* The raster, with the caller's pending sub-block and dictionary. */
    if (!GIF_TryEncodeLzwRasterInto(bwOut, IMG_Bytes(pIndices, iPixels), iMinCodeSize,
        IMG_Bytes(pPending, GIF_SUB_BLOCK_MAX), GIF_Entries(pDictionary, GIF_DICTIONARY_SLOTS),
        sReason))
    {   /* The raster writer refused; it says why. */
        goto GIF_TryEncodeInto_cleanup;
    }

    /* The trailer closes the stream. */
    if (!BYTEW_WriteU8(bwOut, GIF_BLOCK_TRAILER))
    {   /* The window filled, or the write was refused. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: native allocation, append or buffer operation failed");
        goto GIF_TryEncodeInto_cleanup;
    }

    /* A complete single-frame GIF in the window. */
    *piWritten = BYTEW_Length(bwOut);
    bOk = TRUE;

    /* A refusal for want of room is told apart from every other: the    */
    /* writer flagged it, so the caller can grow the window and retry.   */
GIF_TryEncodeInto_cleanup:
    if (bWriterReady && bwOut->BYTEW_bOverflow)
    {   /* The file did not fit the window: refused, naming the bound   */
        /* GIF_TryEncodeSizes gives, which always                       */
        /* suffices.  The writer flags only after the bound is known.   */
        *pbOverflow = TRUE;
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: the file does not fit the %d-byte output; %lld bytes always suffice",
            iOutCapacity, (long long)Gif_SingleFrameBound((int64_t)iPixels, iTableEntries));
    }

    /* A fixed writer frees nothing; every buffer is the caller's. */
    BYTEW_Release(bwOut);

    /* The recorded status. */
    return(bOk);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryEncode:                                                             */
/*                                                                            */
/* Writes one image as a GIF.  Public surface, documented for callers         */
/* outside the library.                                                       */
/*                                                                            */
/* WHEN THE COLORS FIT, THE ENCODING IS LOSSLESS.  Every pixel names          */
/* a table entry holding its own color, which means the file decodes          */
/* back to the pixels it was given, exactly.  An image with more              */
/* distinct colors than the table can hold goes to the quantiser              */
/* instead, and is approximated.                                              */
/*                                                                            */
/* WITH ONE STATED EXCEPTION, AND IT IS THE ONLY ONE: THE COLOR               */
/* UNDER A FULLY TRANSPARENT PIXEL IS NOT PRESERVED.  Such a pixel is         */
/* never drawn, so its RGB carries no information -- and ignoring it          */
/* is not an economy but a requirement, because a real RGBA source            */
/* can hold hundreds of different colors beneath alpha 0 and giving           */
/* each a table entry would exhaust the palette on pixels nobody can          */
/* see.  So the guarantee is exact in every VISIBLE sample: alpha             */
/* everywhere, and color wherever alpha is not zero.  A round trip            */
/* returns those transparent pixels as zero.                                  */
/*                                                                            */
/* WHAT IS NOT HERE IS ANIMATION, which belongs to the                        */
/* GIF_TryEncodeFrames call.  GIFOPT_iLoopCount is therefore ignored.         */
/*                                                                            */
/* THE OUTPUT IS DETERMINISTIC.  Palette entries are numbered in the          */
/* order the colors are first encountered, so the same buffer always          */
/* produces the same bytes.                                                   */
/*                                                                            */
/* THE ALLOCATING FORM, kept for every existing caller: GIF_TryEncodeSizes    */
/* makes every refusal and gives the output bound and the buffers, this       */
/* makes them (the quantiser's only when the colors do not fit),              */
/* GIF_TryEncodeInto, the one implementation, writes the file at the bound,   */
/* and the output is shrunk to the file.  The fixed tables are made per call. */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn       : Source image.  8-bit; any of the four channel counts.    */
/*                   Not modified.  A null pointer is refused.                */
/*     optIn       : Encode options, or null for the defaults.                */
/*     ppOut       : Receives the complete file, the caller's to free, or     */
/*                   null on failure.  A null pointer is refused, as for the  */
/*                   next.                                                    */
/*     piOutLength : Receives the file's length in bytes; 0 on failure.       */
/*     sReason     : Receives "" on success, or a short human-readable        */
/*                   cause.  For a log line, never for a caller to parse.     */
/*                                                                            */
/* Returns:                                                                   */
/*     int         : TRUE when ppOut holds a complete GIF.                    */
/*----------------------------------------------------------------------------*/

int GIF_TryEncode(const IMG_strctBuffer *imgIn, const GIFOPT_strctEncodeOptions *optIn,
    uint8_t **ppOut, int *piOutLength, char sReason[])
{
    int aiSearch[GIF_QUANT_SEARCH_INTS];
    uint8_t *pRgba;
    uint8_t *pIndices;
    uint8_t *pScratch;
    int *aiWork;
    uint8_t *pTables;
    GIFD_strctEntry *pMaps;
    uint8_t *pOut;
    uint8_t *pShrunk;
    int iOutputBytes;
    int iIndexBytes;
    int iRgbaBytes;
    int iScratchBytes;
    int iWorkInts;
    int iWritten;
    int bOverflow;

    /* The two output pointers checked first. */
    if (ppOut == NULL || piOutLength == NULL)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Fail closed: no file unless the last lines are reached, and   */
    /* nothing made yet.                                             */
    (*ppOut) = NULL;
    *piOutLength = 0;
    pRgba = NULL;
    pIndices = NULL;
    pScratch = NULL;
    aiWork = NULL;
    pTables = NULL;
    pMaps = NULL;
    pOut = NULL;

    /* Every refusal the encode makes, and what it needs: the output      */
    /* bound and the image-sized buffers, 0 where unused.  The image is   */
    /* read once here, allocating nothing.                                */
    if (!GIF_TryEncodeSizes(imgIn, optIn, &iOutputBytes, &iIndexBytes, &iRgbaBytes,
                            &iScratchBytes, &iWorkInts, sReason))
    {   /* The image is refused; the reason stands. */
        return(FALSE);
    }

    /* The buffers, each exactly what the sizes said; the quantiser's        */
    /* only when the colors do not fit.  THEY ARE MADE IN A FIXED ORDER,     */
    /* EACH REFUSED IN ITS OWN WORDS -- the widened copy, the indices, the   */
    /* quantiser's scratch, the dither's ints, the file -- with the fixed    */
    /* tables and maps, made per call, after the indices.                    */
    if (iRgbaBytes > 0)
    {   /* A source of one to three channels: the RGBA copy. */
        pRgba = Gif_Allocate(iRgbaBytes, sizeof(*pRgba));

        if (pRgba == NULL)
        {   /* The converter's words, prefixed as the encode prefixed them. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF encode: image needs %d samples, more memory than is available", iRgbaBytes);
            goto GIF_TryEncode_error_cleanup;
        }
    }

    /* The indices, a byte a pixel. */
    pIndices = Gif_Allocate(iIndexBytes, sizeof(*pIndices));

    if (pIndices == NULL)
    {   /* In the exact palette's words, the image named. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: no memory to index a %dx%d image",
            imgIn->IMG_iWidth, imgIn->IMG_iHeight);
        goto GIF_TryEncode_error_cleanup;
    }

    /* The fixed tables and the two maps: made here, so refused here,   */
    /* in words of their own.                                           */
    pTables = Gif_Allocate(GIF_ENCODE_TABLE_BYTES, sizeof(*pTables));
    pMaps = Gif_Allocate(GIF_ENCODE_MAP_ENTRIES, sizeof(*pMaps));

    if (pTables == NULL || pMaps == NULL)
    {   /* The exact palette's table and seen-map, and the dictionary. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: not enough memory for an exact palette");
        goto GIF_TryEncode_error_cleanup;
    }

    if (iScratchBytes > 0)
    {   /* The quantiser runs: its scratch. */
        pScratch = Gif_Allocate(iScratchBytes, sizeof(*pScratch));

        if (pScratch == NULL)
        {   /* The quantiser's words, the pixel count named. */
            Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: no memory for a %d-pixel quantiser scratch copy",
                iIndexBytes);
            goto GIF_TryEncode_error_cleanup;
        }
    }

    if (iWorkInts > 0)
    {   /* Dithering: the working ints. */
        aiWork = Gif_Allocate(iWorkInts, sizeof(*aiWork));

        if (aiWork == NULL)
        {   /* The quantiser's mapping words, the image named. */
            Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: no memory to map a %dx%d image to its palette",
                imgIn->IMG_iWidth, imgIn->IMG_iHeight);
            goto GIF_TryEncode_error_cleanup;
        }
    }

    /* The output, at the bound the sizes gave. */
    pOut = Gif_Allocate(iOutputBytes, sizeof(*pOut));

    if (pOut == NULL)
    {   /* The file's words, the image named. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: no memory for the file of a %dx%d image",
            imgIn->IMG_iWidth, imgIn->IMG_iHeight);
        goto GIF_TryEncode_error_cleanup;
    }

    /* The one implementation, into those buffers and an output at its   */
    /* bound, so it cannot overflow.                                     */
    if (!GIF_TryEncodeInto(imgIn, optIn, IMG_Bytes(pRgba, iRgbaBytes), IMG_Bytes(pIndices, iIndexBytes),
                           IMG_Bytes(pScratch, iScratchBytes), IMG_Ints(aiWork, iWorkInts),
                           IMG_Bytes(pTables, GIF_ENCODE_TABLE_BYTES), GIF_Entries(pMaps, GIF_EXACT_SEEN_ENTRIES), GIF_Entries(pMaps + GIF_EXACT_SEEN_ENTRIES, GIF_DICTIONARY_SLOTS),
                           IMG_Ints(aiSearch, GIF_QUANT_SEARCH_INTS), IMG_Bytes(pOut, iOutputBytes), 0, iOutputBytes,
                           &iWritten, &bOverflow, sReason))
    {   /* Refused; its reason stands. */
        goto GIF_TryEncode_error_cleanup;
    }

    /* The output shrunk to the file; a failed shrink keeps the larger   */
    /* block, which is still the file.                                   */
    pShrunk = realloc(pOut, (size_t)iWritten);

    if (pShrunk != NULL)
    {   /* The shrunk block replaces the bound. */
        pOut = pShrunk;
    }

    /* The scratch has done its work; the file is handed over. */
    free(pRgba);
    free(pIndices);
    free(pScratch);
    free(aiWork);
    free(pTables);
    free(pMaps);
    (*ppOut) = pOut;
    *piOutLength = iWritten;

    /* A complete single-frame GIF, exact or quantised. */
    return(TRUE);

    /* Everything this cover made is freed. */
GIF_TryEncode_error_cleanup:
    free(pRgba);
    free(pIndices);
    free(pScratch);
    free(aiWork);
    free(pTables);
    free(pMaps);
    free(pOut);

    /* No file escapes a failed encode. */
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/*  ANIMATION ENCODE                                                          */
/*                                                                            */
/*  ONE GLOBAL COLOR TABLE SERVES EVERY FRAME, which is the first             */
/*  decision and it shapes the rest.  The alternative -- a local              */
/*  table per frame, which is what gif-h writes -- lets each frame            */
/*  have its own optimal palette at the cost of up to 768 bytes per           */
/*  frame.                                                                    */
/*                                                                            */
/*  IT ALSO MAKES THE PALETTE WORK REUSE ITSELF EXACTLY.  The frames          */
/*  are STACKED into one tall IMG_strctBuffer and handed to the same          */
/*  exact palette and quantiser palette builder (their Into forms) the        */
/*  still encoder uses, so an animation gets the identical treatment: exact   */
/*  when the colors across ALL frames fit, adaptive when they do              */
/*  not.  No second palette path exists to drift from the first.              */
/*                                                                            */
/*  THE ONE THING THE STACK MUST NOT DO IS DITHER ACROSS A FRAME              */
/*  BOUNDARY.  Floyd-Steinberg pushes error downward, so a stacked            */
/*  image can smear the bottom row of frame k into the top row of             */
/*  frame k+1 -- potentially a faint band at a frame's top, from an           */
/*  image region that is not adjacent to it in time or space.  The            */
/*  stack is therefore used to CHOOSE the palette and each frame is           */
/*  MAPPED into it separately.                                                */
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* GIF_TryStackFrames:                                                        */
/*                                                                            */
/* Copies every frame into one tall buffer, so the palette machinery          */
/* can see the whole animation's colors in a single call.                     */
/*                                                                            */
/* THE RESULT IS DELIBERATELY THE CONCATENATION IN FRAME ORDER, which         */
/* is what lets every frame's indices stay in the one index buffer, a row     */
/* pointer into it per frame: the indices for frame k begin at                */
/* k * width * height.  A different arrangement would work for the palette    */
/* and would need a second mapping pass to undo.                              */
/*                                                                            */
/* THE ALLOCATING FORM of GIF_TryStackFramesInto, kept for every existing     */
/* caller: it makes the stacked picture and lays the frames into it through   */
/* the one implementation.  NOTHING IN THIS LIBRARY CALLS THIS:               */
/* GIF_TryEncodeFramesInto calls GIF_TryStackFramesInto with the caller's     */
/* stack buffer.                                                              */
/*                                                                            */
/* Arguments:                                                                 */
/*     frmIn    : Validated RGBA8 frames.  Not modified.  A null pointer, or  */
/*                a set that does not validate, is refused.                   */
/*     ppImgOut : Receives the stacked buffer, or null on failure.  A null    */
/*                pointer is refused.                                         */
/*     sReason  : Receives "" or why it could not be built.                   */
/*                                                                            */
/* Returns:                                                                   */
/*     int      : TRUE when ppImgOut holds every frame.                       */
/*----------------------------------------------------------------------------*/

int GIF_TryStackFrames(const FRM_strctFrameSet *frmIn, IMG_strctBuffer **ppImgOut,
    char sReason[])
{
    IMG_strctBuffer imgView;
    IMG_strctBuffer *imgStack;
    int iFrames;
    int iWidth;
    int iHeight;

    /* The frame set checked first. */
    if (frmIn == NULL || !FRM_TryValidate(frmIn, sReason))
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* And the output pointer, before it is written. */
    if (ppImgOut == NULL)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Fail closed: no stack unless every frame went in. */
    (*ppImgOut) = NULL;
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    /* The validated set guarantees a first frame, and every frame's   */
    /* size is that one's.                                             */
    iFrames = frmIn->FRM_iFrameCount;
    iWidth  = frmIn->FRM_ppFrames[0]->IMG_iWidth;
    iHeight = frmIn->FRM_ppFrames[0]->IMG_iHeight;

    /* THE STACK IS HEIGHT TIMES FRAMES TALL, and on a long animation   */
    /* that can exceed the buffer validator's dimension ceiling even    */
    /* though every real frame is small.  Checked here so the failure   */
    /* names the animation rather than surfacing as a confusing         */
    /* complaint about a height nobody asked for.                       */
    if (iHeight > (IMG_MAX_DIMENSION / iFrames))
    {   /* Stacking would overflow what a buffer may describe. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: %d frames of %d rows cannot be stacked for palette selection", iFrames,
            iHeight);
        return(FALSE);
    }

    /* The stacked picture, RGBA 8-bit, every frame's rows one after another. */
    if (!IMG_TryAllocate(iWidth, iHeight * iFrames, IMG_CHANNELS_RGBA, IMG_BITS_8,
        &imgStack, sReason))
    {   /* The stacked geometry or its allocation was refused. */
        Gif_PrefixReason(sReason, IMG_REASON_BYTES, "GIF encode: ");
        return(FALSE);
    }

    /* The frames laid into it by the one implementation; its view of   */
    /* the same samples is not needed here.                             */
    if (!GIF_TryStackFramesInto(frmIn, IMG_Bytes(imgStack->IMG_pSamples8, imgStack->IMG_iSamples8Length),
                                &imgView, sReason))
    {   /* A frame was refused; its reason stands. */
        IMG_Release(&imgStack);
        return(FALSE);
    }

    /* Handed to the caller only now that every frame is in. */
    (*ppImgOut) = imgStack;

    /* Every frame's pixels, in order, in one buffer. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryStackFramesInto:                                                    */
/*                                                                            */
/* Lays every frame of a set end to end in a buffer the caller passes in --   */
/* RGBA, w x h x N pixels of four bytes, or longer -- and describes it in a   */
/* picture record the caller passes in, as one picture h x N tall over the    */
/* buffer (the record frees neither its samples nor itself), so the palette   */
/* can be chosen over every frame at once.  Nothing is allocated.             */
/* GIF_TryStackFrames is the allocating cover.  A short frame is refused.     */
/*                                                                            */
/* Arguments:                                                                 */
/*     frmIn      : The frame set, validated here.  A null pointer, or a set  */
/*                  that does not validate, is refused.                       */
/*     mbufStack  : Receives the frames' samples, end to end.  A null         */
/*                  pointer or a shorter buffer is refused.                   */
/*     imgViewOut : Receives the picture over mbufStack.  A null              */
/*                  pointer is refused.                                       */
/*     sReason    : Receives "" or why the set was refused.                   */
/*                                                                            */
/* Returns:                                                                   */
/*     int        : TRUE when every frame is in the buffer and the record     */
/*                  stands.                                                   */
/*----------------------------------------------------------------------------*/

int GIF_TryStackFramesInto(const FRM_strctFrameSet *frmIn, IMG_strctBytes mbufStack,
    IMG_strctBuffer *imgViewOut, char sReason[])
{
    uint8_t *pStack;
    int iStackLength;
    IMG_strctBuffer *imgFrame;
    int64_t lStackSamples;
    int iFrames;
    int iWidth;
    int iHeight;
    int iSamples;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pStack = mbufStack.IMGBY_pData;
    iStackLength = mbufStack.IMGBY_iCount;

    /* The set and the record, as the allocating form checks them. */
    if (frmIn == NULL || !FRM_TryValidate(frmIn, sReason) || imgViewOut == NULL)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* The validated set guarantees a first frame, and every frame's   */
    /* size is that one's.                                             */
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");
    iFrames = frmIn->FRM_iFrameCount;
    iWidth  = frmIn->FRM_ppFrames[0]->IMG_iWidth;
    iHeight = frmIn->FRM_ppFrames[0]->IMG_iHeight;

    /* THE STACK IS HEIGHT TIMES FRAMES TALL, which a long animation can   */
    /* push past what a picture may describe; refused naming the           */
    /* animation, in the allocating form's words.                          */
    if (iHeight > (IMG_MAX_DIMENSION / iFrames))
    {   /* Stacking would overflow what a buffer may describe. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: %d frames of %d rows cannot be stacked for palette selection", iFrames,
            iHeight);
        return(FALSE);
    }

    /* The whole stack's samples, worked in 64 bits. */
    lStackSamples = (int64_t)iWidth * (int64_t)iHeight * (int64_t)iFrames * GIF_CHANNELS;

    if (lStackSamples > (int64_t)INT_MAX || pStack == NULL ||
        (int64_t)iStackLength < lStackSamples)
    {   /* Past an int, or no buffer, or one shorter than the stack: refused   */
        /* (a stack past an int being one no int length can give).             */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: the stack must be %lld bytes or longer", (long long)lStackSamples);
        return(FALSE);
    }

    /* One frame's samples, which is also its offset step in the stack. */
    iSamples = iWidth * iHeight * GIF_CHANNELS;

    for (i = 0; i < iFrames; i++)
    {   /* One frame per iteration, laid end to end. */
        imgFrame = frmIn->FRM_ppFrames[i];

        if (imgFrame->IMG_pSamples8 == NULL ||
            imgFrame->IMG_iSamples8Length < iSamples)
        {   /* A frame with fewer samples than its shape needs: refused. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF encode: frame samples are shorter than the stack row");
            return(FALSE);
        }

        /* The checked stack length bounds the concatenated destination. */
        memmove(pStack + i * iSamples, imgFrame->IMG_pSamples8, (size_t)iSamples);
    }

    /* The record over the stack: one picture h x N tall, freeing   */
    /* neither its samples nor itself.                              */
    IMG_Init(imgViewOut);
    imgViewOut->IMG_iWidth = iWidth;
    imgViewOut->IMG_iHeight = iHeight * iFrames;
    imgViewOut->IMG_iChannels = IMG_CHANNELS_RGBA;
    imgViewOut->IMG_iBitsPerSample = IMG_BITS_8;
    imgViewOut->IMG_pSamples8 = pStack;
    imgViewOut->IMG_iSamples8Length = (int)lStackSamples;
    imgViewOut->IMG_bOwnsSamples8 = FALSE;

    /* Every frame's pixels, in order, in the caller's buffer. */
    return(TRUE);
}

/*-----------------------------------------------------------------------------*/
/* GIF_CanDeltaEncode:                                                         */
/*                                                                             */
/* Says whether the whole animation can be written as deltas on top of one     */
/* another, which turns on ONE question about transparency.                    */
/*                                                                             */
/* WHY THIS IS NOT SIMPLY "does it have holes".  Delta encoding marks          */
/* an unchanged pixel TRANSPARENT and relies on disposal method 1 --           */
/* "do not dispose" -- to leave the previous frame showing through.            */
/* So a transparent pixel in frame N does not mean "nothing here", it          */
/* means "whatever frame N-1 left here".  That is exactly right for            */
/* an unchanged pixel and exactly WRONG for a real hole that has just          */
/* opened: if frame N-1 was opaque at that pixel and frame N wants it          */
/* transparent, there is no way to say so, because the only mark               */
/* available already means "keep what was there".                              */
/*                                                                             */
/* SO THE TEST IS: does any pixel go OPAQUE to TRANSPARENT between             */
/* consecutive frames -- the last back to the first included, as a viewer      */
/* replaying the loop draws it?  Holes that persist are fine.  Holes that      */
/* close are fine.  Holes that OPEN are not.                                   */
/*                                                                             */
/* WHEN IT FAILS, the caller falls back to full-canvas frames with             */
/* disposal 2, which clears the canvas before each frame so every one          */
/* is self-contained: usually bigger, and never wrong about a hole, though     */
/* the colors may still have been quantised.  The alternative was a per-frame  */
/* mixture of the two, which is possible but cascades backwards -- whether a   */
/* frame may mark a pixel transparent depends on the disposal the frame        */
/* BEFORE it carries in its own extension -- and the complexity buys size on   */
/* an uncommon input.                                                          */
/*                                                                             */
/* Arguments:                                                                  */
/*     frmIn  : The animation, RGBA 8-bit.  A null pointer, a set that does    */
/*              not validate, or frames of another shape, is refused.          */
/*                                                                             */
/* Returns:                                                                    */
/*     int    : TRUE when no pixel ever goes opaque to transparent, the        */
/*              loop's restart included; FALSE for such a transition or when   */
/*              the set is refused.                                            */
/*-----------------------------------------------------------------------------*/

int GIF_CanDeltaEncode(const FRM_strctFrameSet *frmIn)
{
    uint8_t *pPrev;
    uint8_t *pThis;
    int iPixels;
    int i;
    int k;

    /* The set, and its frames' shape, checked first. */
    if (frmIn == NULL ||
        !FRM_TryValidate(frmIn, NULL) ||
        frmIn->FRM_ppFrames[0]->IMG_iChannels != IMG_CHANNELS_RGBA ||
        frmIn->FRM_ppFrames[0]->IMG_iBitsPerSample != IMG_BITS_8)
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    /* Every frame has the first one's pixel count. */
    iPixels = frmIn->FRM_ppFrames[0]->IMG_iWidth *
        frmIn->FRM_ppFrames[0]->IMG_iHeight;

    for (k = 1; k < frmIn->FRM_iFrameCount; k++)
    {   /* One frame per iteration, against its predecessor. */
        pPrev = frmIn->FRM_ppFrames[k - 1]->IMG_pSamples8;
        pThis = frmIn->FRM_ppFrames[k]->IMG_pSamples8;

        for (i = 0; i < iPixels; i++)
        {   /* One pixel per iteration, alpha only. */
            if (pThis[(i * GIF_CHANNELS) + 3] == 0 &&
                pPrev[(i * GIF_CHANNELS) + 3] != 0)
            {   /* A hole opened where the previous frame drew, and   */
                /* no delta can express that.                         */
                return(FALSE);
            }
        }
    }

    /* THE LOOP'S RESTART IS ONE MORE TRANSITION: a viewer playing it     */
    /* again draws the first frame over what the last one left, so a      */
    /* hole the first frame has where the last drew would show the last   */
    /* through it.  Counted whatever the loop count says -- a play-once   */
    /* animation pays the fallback too, usually bigger, never wrong.      */
    /* With one frame the pair is that frame with itself, which never     */
    /* fails.                                                             */
    pPrev = frmIn->FRM_ppFrames[frmIn->FRM_iFrameCount - 1]->IMG_pSamples8;
    pThis = frmIn->FRM_ppFrames[0]->IMG_pSamples8;

    for (i = 0; i < iPixels; i++)
    {   /* One pixel per iteration, alpha only. */
        if (pThis[(i * GIF_CHANNELS) + 3] == 0 &&
            pPrev[(i * GIF_CHANNELS) + 3] != 0)
        {   /* The restart would open a hole no delta can express. */
            return(FALSE);
        }
    }

    /* Every frame can be written as a patch on the one before it. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* GIF_FindChangedBounds:                                                     */
/*                                                                            */
/* Finds the smallest rectangle containing every pixel whose INDEX            */
/* differs from the previous frame's, and rewrites the rest to the            */
/* transparent index when the frame declares one.                             */
/*                                                                            */
/* WITH NO TRANSPARENT INDEX THE REST IS LEFT AS IT IS, which is              */
/* still right: an unchanged pixel holds the very index the canvas            */
/* already shows there, so a frame that redraws it with that index            */
/* changes nothing.  The rectangle still crops the frame; only the            */
/* unchanged pixels inside it cost their own codes, where a                   */
/* transparent index would have let them run together.  Writing any           */
/* byte in their place would draw that palette entry, opaque.                 */
/*                                                                            */
/* IT COMPARES INDICES AND NOT SOURCE COLORS, which matters once a            */
/* quantiser is in play: two different source colors that map to the          */
/* same palette entry produce the same output pixel, so the pixel has         */
/* not changed as far as the FILE is concerned.  Comparing the                */
/* sources would mark it changed, write it, and gain nothing.                 */
/*                                                                            */
/* AN EMPTY RECTANGLE IS A REAL CASE and is reported as such: two             */
/* identical consecutive frames are legal.  The caller writes a               */
/* minimal one-pixel frame for it rather than nothing, because the            */
/* DELAY lives on the frame and dropping the frame would drop the             */
/* pause.                                                                     */
/*                                                                            */
/* THE PREVIOUS FRAME MUST BE ITS INDICES AS QUANTISED, never an              */
/* array this function has rewritten: a rewritten pixel holds the             */
/* transparent index, so a pixel steady across three frames would             */
/* read as changed in the third.  GIF_TryWriteOneFrame's caller keeps         */
/* a copy of each frame from before its rewrite for that.                     */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufPrevIn   : The previous frame's indices as quantised.  A null      */
/*                    pointer, or one shorter than the frame, is refused, as  */
/*                    for the next.                                           */
/*     mbufThisIo   : This frame's indices; unchanged pixels are              */
/*                    rewritten to iTransparent when it is 0 or more.         */
/*     iWidth       : Frame width in pixels.                                  */
/*     iHeight      : Frame height in pixels.                                 */
/*     iTransparent : The index meaning "leave what was there", or a          */
/*                    negative number (the frame writer passes -1)            */
/*                    when the frame declares none, as                        */
/*                    GIF_WriteFrameControl reads it.                         */
/*     piLeftOut    : Receives the rectangle's left edge.  A null pointer is  */
/*                    refused, as for the next four.                          */
/*     piTopOut     : Receives its top edge.                                  */
/*     piRightOut   : Receives one past its right edge.                       */
/*     piBottomOut  : Receives one past its bottom edge.                      */
/*     pbAnyOut     : Receives whether any index changed.                     */
/*                                                                            */
/* Returns:                                                                   */
/*     int          : TRUE for a completed comparison, no change included;    */
/*                    FALSE when an argument is refused.  pbAnyOut reports    */
/*                    the difference.                                         */
/*----------------------------------------------------------------------------*/

int GIF_FindChangedBounds(IMG_strctBytes mbufPrevIn, IMG_strctBytes mbufThisIo, int iWidth, int iHeight, int iTransparent, int *piLeftOut, int *piTopOut,
    int *piRightOut, int *piBottomOut, int *pbAnyOut)
{
    uint8_t *pPrevIn;
    int iPrevLength;
    uint8_t *pThisIo;
    int iThisLength;
    int iLeft;
    int iTop;
    int iRight;
    int iBottom;
    int iAt;
    int bAny;
    int iX;
    int iY;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pPrevIn = mbufPrevIn.IMGBY_pData;
    iPrevLength = mbufPrevIn.IMGBY_iCount;
    pThisIo = mbufThisIo.IMGBY_pData;
    iThisLength = mbufThisIo.IMGBY_iCount;

    /* The two index buffers and the frame's size checked first. */
    if (pPrevIn == NULL ||
        pThisIo == NULL ||
        iWidth < 0 ||
        iHeight < 0 ||
        (int64_t)iWidth * iHeight > iPrevLength ||
        (int64_t)iWidth * iHeight > iThisLength)
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    /* And the five output pointers, before any is written. */
    if (piLeftOut == NULL ||
        piTopOut == NULL ||
        piRightOut == NULL ||
        piBottomOut == NULL ||
        pbAnyOut == NULL)
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    /* No change found yet: a comparison that finds none still answers   */
    /* TRUE, with this FALSE.                                            */
    *pbAnyOut = FALSE;

    /* An inverted rectangle, so the first changed pixel sets all four. */
    iLeft   = iWidth;
    iTop    = iHeight;
    iRight  = 0;
    iBottom = 0;
    bAny    = FALSE;

    for (iY = 0; iY < iHeight; iY++)
    {   /* One row per iteration. */
        for (iX = 0; iX < iWidth; iX++)
        {   /* One pixel per iteration, by its flat index. */
            iAt = (iY * iWidth) + iX;

            if (pThisIo[iAt] == pPrevIn[iAt])
            {   /* Unchanged: with a transparent index it is marked     */
                /* so the previous frame shows through, which is what   */
                /* disposal 1 leaves there; with none it keeps its      */
                /* own index, the same thing drawn again (this          */
                /* function's header).                                  */
                if (iTransparent >= 0)
                {   /* The frame declares one: the pixel takes it. */
                    pThisIo[iAt] = (uint8_t)iTransparent;
                }

                /* Unchanged either way: on to the next pixel. */
                continue;
            }

            /* A changed pixel: it may widen the rectangle on any side. */
            bAny = TRUE;

            if (iX < iLeft)
            {   /* A new leftmost changed column. */
                iLeft = iX;
            }

            if (iX >= iRight)
            {   /* A new rightmost changed column. */
                iRight = iX + 1;
            }

            if (iY < iTop)
            {   /* A new topmost changed row. */
                iTop = iY;
            }

            if (iY >= iBottom)
            {   /* A new bottommost changed row. */
                iBottom = iY + 1;
            }
        }
    }

    if (!bAny)
    {   /* Nothing changed, so there is no rectangle.  Reported    */
        /* rather than returned as a degenerate one, because the   */
        /* caller has a specific answer for this case.             */
        (*piLeftOut)   = 0;
        (*piTopOut)    = 0;
        (*piRightOut)  = 0;
        (*piBottomOut) = 0;

        /* The two frames are identical. */
        return(TRUE);
    }

    /* Something changed, so the rectangle is real. */
    (*piLeftOut)   = iLeft;
    (*piTopOut)    = iTop;
    (*piRightOut)  = iRight;
    (*piBottomOut) = iBottom;

    /* Something changed. */
    *pbAnyOut = TRUE;

    /* The smallest rectangle holding every changed pixel. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* GIF_WriteLoopExtension:                                                    */
/*                                                                            */
/* Writes the NETSCAPE2.0 application extension, the loop-count               */
/* convention this decoder recognizes.                                        */
/*                                                                            */
/* IT IS NOT IN THE SPECIFICATION AT ALL -- it is a convention, which         */
/* this file's decoder reads back in                                          */
/* GIF_TryParseApplicationExtension.  The shape is fixed: an                  */
/* eleven-byte identifier block, then a three-byte sub-block whose            */
/* first byte is 1 and whose next two are the count, little-endian.           */
/*                                                                            */
/* Arguments:                                                                 */
/*     bwOut      : Destination.  Advanced past the extension.  A null        */
/*                  pointer is refused.                                       */
/*     iLoopCount : 0 for endless play, or the number of plays, written as    */
/*                  that count (the decoder reads it back as plays).          */
/*                                                                            */
/* Returns:                                                                   */
/*     int        : TRUE when the extension was written to bwOut; FALSE when  */
/*                  the writer is null or refused a byte, leaving the file    */
/*                  unfinished, to be abandoned.                              */
/*----------------------------------------------------------------------------*/

int GIF_WriteLoopExtension(BYTEW_strctWriter *bwOut, int iLoopCount)
{
    int i;

    /* The writer checked first. */
    if (bwOut == NULL)
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    /* The introducer, the label and the identifier block's length. */
    if (!BYTEW_WriteU8(bwOut, GIF_BLOCK_EXTENSION) ||
        !BYTEW_WriteU8(bwOut, GIF_EXT_APPLICATION) ||
        !BYTEW_WriteU8(bwOut, GIF_APP_ID_LENGTH))
    {   /* The writer refused the extension's opening. */
        return(FALSE);
    }

    for (i = 0; i < GIF_APP_ID_LENGTH; i++)
    {   /* "NETSCAPE2.0", one byte at a time, the constant's ASCII   */
        /* bytes written as they are.                                */
        if (!BYTEW_WriteU8(bwOut, (int)GIF_APP_NETSCAPE[i]))
        {   /* The writer refused an identifier byte. */
            return(FALSE);
        }
    }

    /* The sub-block: its length of 3, the id that means a loop count   */
    /* follows, the count, and the chain's terminator.                  */
    if (!BYTEW_WriteU8(bwOut, 3) ||
        !BYTEW_WriteU8(bwOut, GIF_NETSCAPE_LOOP) ||
        !BYTEW_WriteU16LE(bwOut, iLoopCount) ||
        !BYTEW_WriteU8(bwOut, GIF_BLOCK_TERMINATOR))
    {   /* The writer refused the sub-block. */
        return(FALSE);
    }

    /* The NETSCAPE2.0 extension written. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* GIF_WriteFrameControl:                                                     */
/*                                                                            */
/* Writes the Graphic Control Extension in front of one animation             */
/* frame: its delay, its disposal method and its transparent index.           */
/*                                                                            */
/* THE DISPOSAL FIELD DESCRIBES THIS FRAME'S AFTERMATH, not its               */
/* setup, and that is the single most confusable thing in GIF                 */
/* animation.  It says what to do with this frame's rectangle ONCE            */
/* THIS FRAME HAS BEEN SHOWN -- so the value that makes the NEXT              */
/* frame's delta work is written HERE, one frame early.                       */
/* GIF_ApplyPendingDisposal reads it from the same side.                      */
/*                                                                            */
/* Arguments:                                                                 */
/*     bwOut             : Destination.  Advanced past the block.  A null     */
/*                         pointer is refused.                                */
/*     iDelayMs          : This frame's delay, in milliseconds; a             */
/*                         multiple of ten, checked by the caller.            */
/*     iDisposal         : GIF_DISPOSE_KEEP or GIF_DISPOSE_BACKGROUND.        */
/*     iTransparentIndex : The index not to draw, or -1 for none.             */
/*                                                                            */
/* Returns:                                                                   */
/*     int               : TRUE when the block was written to bwOut; FALSE    */
/*                         when the writer is null or refused a byte,         */
/*                         leaving the file unfinished, to be abandoned.      */
/*----------------------------------------------------------------------------*/

int GIF_WriteFrameControl(BYTEW_strctWriter *bwOut, int iDelayMs, int iDisposal, int iTransparentIndex)
{
    int iPacked;
    int iIndex;

    /* The writer checked first. */
    if (bwOut == NULL)
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    /* The introducer, the label and the fixed block size. */
    if (!BYTEW_WriteU8(bwOut, GIF_BLOCK_EXTENSION) ||
        !BYTEW_WriteU8(bwOut, GIF_EXT_GRAPHIC_CONTROL) ||
        !BYTEW_WriteU8(bwOut, GIF_GCE_PAYLOAD_SIZE))
    {   /* The writer refused the block's opening. */
        return(FALSE);
    }

    /* Disposal in its three bits; the transparency flag is added below. */
    iPacked = (int)(((uint32_t)iDisposal << GIF_DISPOSAL_SHIFT) & GIF_FLAG_DISPOSAL);

    if (iTransparentIndex >= 0)
    {   /* An index is declared, so the flag must say so or a decoder   */
        /* reads it as an ordinary color.                               */
        iPacked = iPacked | GIF_FLAG_TRANSPARENT;
        iIndex  = iTransparentIndex;
    }
    else
    {   /* No index.  The byte still has to be written, and with the   */
        /* flag clear a reader ignores it.                             */
        iIndex = 0;
    }

    /* The packed byte, the delay in hundredths, the index, the end. */
    if (!BYTEW_WriteU8(bwOut, iPacked) ||
        !BYTEW_WriteU16LE(bwOut, iDelayMs / GIF_DELAY_TO_MS) ||
        !BYTEW_WriteU8(bwOut, iIndex) ||
        !BYTEW_WriteU8(bwOut, GIF_BLOCK_TERMINATOR))
    {   /* The writer refused the block's rest. */
        return(FALSE);
    }

    /* The frame's Graphic Control Extension written. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* GIF_WriteFrameDescriptor:                                                  */
/*                                                                            */
/* Writes an image descriptor for a frame at an arbitrary origin and          */
/* size, which is what a cropped delta frame needs.                           */
/*                                                                            */
/* SEPARATE FROM GIF_WriteImageDescriptor rather than replacing it,           */
/* because no two functions in this library may share a name, and             */
/* the still encoder's version genuinely takes fewer                          */
/* arguments -- a still frame is always at the origin and always              */
/* fills the screen, and a function that cannot express otherwise is          */
/* a small guarantee worth keeping.                                           */
/*                                                                            */
/* Arguments:                                                                 */
/*     bwOut    : Destination.  Advanced past the descriptor.  A null         */
/*                pointer is refused.                                         */
/*     iLeft    : Frame origin, pixels from the screen's left.                */
/*     iTop     : Frame origin, pixels from the screen's top.                 */
/*     iWidth   : Frame width in pixels.                                      */
/*     iHeight  : Frame height in pixels.                                     */
/*                                                                            */
/* Returns:                                                                   */
/*     int      : TRUE when the descriptor was written to bwOut; FALSE when   */
/*                the writer is null or refused a byte, leaving the file      */
/*                unfinished, to be abandoned.                                */
/*----------------------------------------------------------------------------*/

int GIF_WriteFrameDescriptor(BYTEW_strctWriter *bwOut, int iLeft, int iTop, int iWidth, int iHeight)
{
    /* The writer checked first. */
    if (bwOut == NULL)
    {   /* Refused before any array is indexed. */
        return(FALSE);
    }

    /* The introducer. */
    if (!BYTEW_WriteU8(bwOut, GIF_BLOCK_IMAGE))
    {   /* The writer refused the introducer. */
        return(FALSE);
    }

    /* The frame's rectangle. */
    if (!BYTEW_WriteU16LE(bwOut, iLeft) ||
        !BYTEW_WriteU16LE(bwOut, iTop) ||
        !BYTEW_WriteU16LE(bwOut, iWidth) ||
        !BYTEW_WriteU16LE(bwOut, iHeight))
    {   /* The writer refused the frame's rectangle. */
        return(FALSE);
    }

    /* The packed byte: no local table, not interlaced, not sorted. */
    if (!BYTEW_WriteU8(bwOut, 0))
    {   /* The writer refused the packed byte. */
        return(FALSE);
    }

    /* The frame's image descriptor written. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* GIF_CropIndices:                                                           */
/*                                                                            */
/* Lifts a rectangle out of a full-canvas index array.  THE ALLOCATING FORM:  */
/* it makes the rectangle's buffer and fills it through                       */
/* GIF_TryCropIndicesInto, the one implementation.                            */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufIn   : Indices for the whole canvas.  A null pointer, or a         */
/*                rectangle reaching past it, is refused.                     */
/*     iStride  : Canvas width in pixels.                                     */
/*     iLeft    : Rectangle's left edge.                                      */
/*     iTop     : Rectangle's top edge.                                       */
/*     iWidth   : Rectangle's width.                                          */
/*     iHeight  : Rectangle's height.                                         */
/*                                                                            */
/* Returns:                                                                   */
/*     uint8_t * : iWidth * iHeight indices in reading order, the caller's    */
/*                 to free; null when an argument is refused or memory runs   */
/*                 out.  An empty rectangle gives a non-null empty            */
/*                 allocation, also the caller's to free.                     */
/*----------------------------------------------------------------------------*/

uint8_t *GIF_CropIndices(IMG_strctBytes mbufIn, int iStride, int iLeft,
    int iTop, int iWidth, int iHeight)
{
    uint8_t *pIn;
    int iInputLength;
    uint8_t *pOut;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pIn = mbufIn.IMGBY_pData;
    iInputLength = mbufIn.IMGBY_iCount;

    /* The input and the rectangle checked first: the rectangle's last row   */
    /* inside the input, and its area fitting an int.                        */
    if (pIn == NULL ||
        iInputLength < 0 ||
        iStride < 0 ||
        iLeft < 0 ||
        iTop < 0 ||
        iWidth < 0 ||
        iHeight < 0 ||
        (int64_t)iWidth * iHeight > INT_MAX ||
        (iHeight > 0 &&
        ((int64_t)iTop + iHeight - 1) * iStride + iLeft + iWidth > iInputLength))
    {   /* Refused before any array is indexed. */
        return(NULL);
    }

    /* Exactly the rectangle's size. */
    pOut = Gif_Allocate(iWidth * iHeight, sizeof(*pOut));

    if (pOut == NULL)
    {   /* No memory for the rectangle: null; the input is untouched. */
        return(NULL);
    }

    /* Copied by the one implementation; the checks above are its own,   */
    /* so it cannot refuse here.                                         */
    GIF_TryCropIndicesInto(IMG_Bytes(pIn, iInputLength), iStride, iLeft, iTop, iWidth, iHeight,
                           IMG_Bytes(pOut, iWidth * iHeight));

    /* The rectangle, in reading order. */
    return(pOut);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryCropIndicesInto:                                                    */
/*                                                                            */
/* Copies a rectangle out of a frame's index array into the caller's          */
/* buffer, in reading order -- the raster of a delta frame that changed only  */
/* there.  GIF_CropIndices is the allocating cover.  Only the rectangle's     */
/* bytes are written, however long the buffer is.                             */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufIn   : The frame's indices.  A null pointer, or a rectangle        */
/*                reaching past it, is refused.                               */
/*     iStride  : The frame's width, the step between rows.                   */
/*     iLeft    : The rectangle's left edge.                                  */
/*     iTop     : The rectangle's top edge.                                   */
/*     iWidth   : The rectangle's width.                                      */
/*     iHeight  : The rectangle's height.                                     */
/*     mbufOut  : Receives iWidth * iHeight indices.  A null pointer or a     */
/*                shorter buffer is refused.                                  */
/*                                                                            */
/* Returns:                                                                   */
/*     int      : TRUE when the rectangle is copied; FALSE for a rectangle    */
/*                outside the input, or a missing or short output.            */
/*----------------------------------------------------------------------------*/

int GIF_TryCropIndicesInto(IMG_strctBytes mbufIn, int iStride, int iLeft,
    int iTop, int iWidth, int iHeight, IMG_strctBytes mbufOut)
{
    uint8_t *pIn;
    int iInputLength;
    uint8_t *pOut;
    int iOutLength;
    int iY;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pIn = mbufIn.IMGBY_pData;
    iInputLength = mbufIn.IMGBY_iCount;
    pOut = mbufOut.IMGBY_pData;
    iOutLength = mbufOut.IMGBY_iCount;

    /* The allocating form's checks, and the output's length. */
    if (pIn == NULL ||
        iInputLength < 0 ||
        iStride < 0 ||
        iLeft < 0 ||
        iTop < 0 ||
        iWidth < 0 ||
        iHeight < 0 ||
        (int64_t)iWidth * iHeight > INT_MAX ||
        (iHeight > 0 &&
        ((int64_t)iTop + iHeight - 1) * iStride + iLeft + iWidth > iInputLength) ||
        pOut == NULL || iOutLength < iWidth * iHeight)
    {   /* Refuse before writing any of the output. */
        return(FALSE);
    }

    for (iY = 0; iY < iHeight; iY++)
    {   /* One row per iteration, copied whole. */
        memmove(pOut + iY * iWidth, pIn + (size_t)(((int64_t)iTop + iY) * iStride + iLeft),
            (size_t)iWidth);
    }

    /* The rectangle, in reading order, in the caller's buffer. */
    return(TRUE);
}

/*------------------------------------------------------------------------------*/
/* GIF_TryCheckFrames:                                                          */
/*                                                                              */
/* Walks every frame checking what the format can carry, before any             */
/* palette work is done.                                                        */
/*                                                                              */
/* THE DELAY CHECK IS THE ONE WORTH ARGUING ABOUT, and it refuses.              */
/* GIF measures delay in HUNDREDTHS of a second, so 105 milliseconds            */
/* cannot be written -- it would become 100, and a round trip would             */
/* silently return a different animation from the one handed in.                */
/* That is the same silent lossy narrowing this library refuses for             */
/* pixels: BMP will not drop an alpha channel, JPEG will not take               */
/* one, and GIF_TryClassifyAlpha will not snap a half-transparent               */
/* pixel.  A delay is smaller in consequence and identical in kind.             */
/* The reason string says exactly what to pass instead, which is what           */
/* makes a refusal usable rather than merely correct.                           */
/*                                                                              */
/* Arguments:                                                                   */
/*     frmIn         : The animation.  A null pointer, or a set that does not   */
/*                     validate, is refused.                                    */
/*     pbHasHolesOut : Receives TRUE when any frame has a fully transparent     */
/*                     pixel.  A null pointer is refused.                       */
/*     sReason       : Receives "" or which frame was refused.                  */
/*                                                                              */
/* Returns:                                                                     */
/*     int           : TRUE when every frame is 8-bit RGBA with binary alpha    */
/*                     and a delay GIF can carry; the screen's size is the      */
/*                     frames encode's to check.                                */
/*------------------------------------------------------------------------------*/

int GIF_TryCheckFrames(const FRM_strctFrameSet *frmIn, int *pbHasHolesOut, char sReason[])
{
    IMG_strctBuffer *imgFrame;
    int bFrameHoles;
    int i;

    /* The frame set checked first: present and consistent. */
    if (frmIn == NULL || !FRM_TryValidate(frmIn, sReason))
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* And the holes flag's pointer, before it is written. */
    if (pbHasHolesOut == NULL)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* No holes and no reason, until a frame below says otherwise. */
    (*pbHasHolesOut) = FALSE;
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    for (i = 0; i < frmIn->FRM_iFrameCount; i++)
    {   /* One frame per iteration, checked before any palette work. */
        imgFrame = frmIn->FRM_ppFrames[i];

        if (imgFrame->IMG_iBitsPerSample != IMG_BITS_8)
        {   /* GIF is palettised eight-bit throughout. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF encode: frame %d is %d-bit, and GIF carries only 8-bit samples", i,
                imgFrame->IMG_iBitsPerSample);
            return(FALSE);
        }

        if (imgFrame->IMG_iChannels != IMG_CHANNELS_RGBA)
        {   /* THE ANIMATION PATH DOES NOT CONVERT CHANNELS, unlike     */
            /* the still one, and refusing is the honest answer         */
            /* rather than a limitation quietly worked around.  Every   */
            /* frame would have to be converted and the converted       */
            /* copies held for the whole encode.  GIF_TryDecodeFrames   */
            /* produces RGBA; any other caller chooses the shape.       */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF encode: frame %d has %d channels; an animation's frames must all be RGBA",
                i, imgFrame->IMG_iChannels);
            return(FALSE);
        }

        if (!GIF_TryClassifyAlpha(imgFrame, &bFrameHoles, sReason))
        {   /* Partial alpha, which the format cannot express. */
            Gif_PrefixReason(sReason, IMG_REASON_BYTES, "GIF encode: frame %d: ", i);
            return(FALSE);
        }

        if (bFrameHoles)
        {   /* One frame with a hole is enough to need an index. */
            (*pbHasHolesOut) = TRUE;
        }

        if (frmIn->FRM_piDelaysMs[i] < 0)
        {   /* A negative delay has no encoding. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF encode: frame %d has a delay of %d ms, which is negative", i,
                frmIn->FRM_piDelaysMs[i]);
            return(FALSE);
        }

        if ((frmIn->FRM_piDelaysMs[i] % GIF_DELAY_TO_MS) != 0)
        {   /* See this function's header: refused rather than         */
            /* rounded, because rounding would change the animation.   */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF encode: frame %d asks for %d ms, and GIF measures delay in hundredths of a second; use a multiple of %d ms",
                i, frmIn->FRM_piDelaysMs[i], GIF_DELAY_TO_MS);
            return(FALSE);
        }

        if ((frmIn->FRM_piDelaysMs[i] / GIF_DELAY_TO_MS) > GIF_MAX_DIMENSION)
        {   /* The delay field is unsigned sixteen-bit, same ceiling   */
            /* as the screen dimensions.                               */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF encode: frame %d asks for %d ms, which exceeds the largest delay a GIF can declare",
                i, frmIn->FRM_piDelaysMs[i]);
            return(FALSE);
        }
    }

    /* Every frame has binary-alpha RGBA8 samples and a representable delay. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* GIF_SliceFrameIndices:                                                     */
/*                                                                            */
/* Splits the stacked index array back into one array per frame.              */
/*                                                                            */
/* A COPY rather than offsets into the stack, as the delta pass               */
/* REWRITES a frame's unchanged pixels and each frame gets an array           */
/* of its own for that; the next frame's comparison reads a copy              */
/* taken before the rewrite, not this array.                                  */
/*                                                                            */
/* NOTHING IN THIS LIBRARY CALLS THIS.  GIF_TryEncodeFramesInto takes each    */
/* frame's indices IN PLACE, as a pointer into its one index buffer at the    */
/* frame's offset, with no copy: the delta pass may rewrite them there,       */
/* because the next frame's comparison reads the previous frame's copy kept   */
/* in the caller's two alternating source buffers.  Kept as a public helper.  */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufAllIn : Indices for every frame, laid end to end.  A null pointer, */
/*                 or one shorter than iFrames * iPixels, is refused.         */
/*     iFrames   : How many frames are in it.                                 */
/*     iPixels   : Pixels per frame.                                          */
/*                                                                            */
/* Returns:                                                                   */
/*     uint8_t ** : iFrames index rows, each the caller's to free, and then   */
/*                  the list itself; null when an argument is refused or      */
/*                  memory runs out.  An empty row is a non-null empty        */
/*                  allocation.                                               */
/*----------------------------------------------------------------------------*/

uint8_t **GIF_SliceFrameIndices(IMG_strctBytes mbufAllIn, int iFrames, int iPixels)
{
    uint8_t *pAllIn;
    int iAllLength;
    uint8_t **ppOut;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pAllIn = mbufAllIn.IMGBY_pData;
    iAllLength = mbufAllIn.IMGBY_iCount;

    /* The stacked array checked first: present, and holding every frame. */
    if (pAllIn == NULL || iFrames < 0 || iPixels < 0 || (int64_t)iFrames * iPixels > iAllLength)
    {   /* Refused before any array is indexed. */
        return(NULL);
    }

    /* One slot per frame, each filled with its own copy below. */
    ppOut = Gif_Allocate(iFrames, sizeof(*ppOut));

    if (ppOut == NULL)
    {   /* No memory for the list: null, with nothing else made. */
        return(NULL);
    }

    for (i = 0; i < iFrames; i++)
    {   /* One frame per iteration, from its place in the stack. */
        ppOut[i] = Gif_Allocate(iPixels, sizeof(*ppOut[i]));

        if (ppOut[i] == NULL)
        {   /* No memory for this row: the rows made so far and the list   */
            /* are freed -- the rows not reached are still null -- and     */
            /* null is the answer.                                         */
            Gif_ReleaseIndices(&ppOut, iFrames);
            return(NULL);
        }

        /* This frame's indices, copied from its place in the stack. */
        memmove(ppOut[i], pAllIn + i * iPixels, (size_t)iPixels);
    }

    /* The frames, the caller's to rewrite. */
    return(ppOut);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryQuantiseFrames:                                                     */
/*                                                                            */
/* Builds one adaptive palette over the whole animation, then maps            */
/* each frame into it SEPARATELY.                                             */
/*                                                                            */
/* THE SEPARATION IS THE POINT, and it is why this does not simply            */
/* call GIF_TryQuantiseToPalette on the stack.  Floyd-Steinberg               */
/* diffuses error downward and rightward; on a stacked image the              */
/* bottom row of frame k can push its error into the top row of               */
/* frame k+1, which is not adjacent to it in space or in time. The            */
/* result can be a faint band across a later frame's top.                     */
/* Choosing the palette from the stack is unaffected -- the                   */
/* split only cares which colors are present -- so the stack is used          */
/* for that and each frame is mapped on its own.                              */
/*                                                                            */
/* THE ALLOCATING FORM of GIF_TryQuantiseFramesInto, kept for every existing  */
/* caller: it makes the table, the frames' index arrays, the palette's        */
/* scratch and, when dithering, one frame's working ints, and maps through    */
/* the one implementation.  NOTHING IN THIS LIBRARY CALLS THIS:               */
/* GIF_TryEncodeFramesInto calls GIF_TryQuantiseFramesInto with the caller's  */
/* buffers.                                                                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     frmIn         : The animation.  A null pointer, or a set that does     */
/*                     not validate, is refused.                              */
/*     imgStackIn    : Every frame's pixels in one buffer.  A stack that is   */
/*                     not an 8-bit RGBA picture is refused in the palette    */
/*                     build's words.                                         */
/*     iTableEntries : Entries the table will carry.                          */
/*     bReserve      : TRUE when index 0 is the transparent index.            */
/*     bDither       : TRUE applies Floyd-Steinberg per frame.                */
/*     ppTableOut    : Receives the wire-form color table, or null on         */
/*                     failure.  A null pointer is refused, as for the next.  */
/*     pppFramesOut  : Receives one index array per frame, or null on         */
/*                     failure.                                               */
/*     sReason       : Receives "" or why it was refused.                     */
/*                                                                            */
/* Returns:                                                                   */
/*     int           : TRUE when every frame was mapped.                      */
/*----------------------------------------------------------------------------*/

int GIF_TryQuantiseFrames(const FRM_strctFrameSet *frmIn, const IMG_strctBuffer *imgStackIn,
    int iTableEntries, int bReserve, int bDither, uint8_t **ppTableOut, uint8_t ***pppFramesOut,
    char sReason[])
{
    uint8_t arrPaletteTables[GIF_QUANT_TABLE_BYTES];
    int aiSearch[GIF_QUANT_SEARCH_INTS];
    GIFQ_strctQuantPalette palRefusal;
    uint8_t arrRefusal[GIF_CHANNELS];
    uint8_t **ppFrames;
    uint8_t *pTable;
    uint8_t *pScratch;
    int *aiWork;
    int iPixels;
    int i;

    /* The frame set checked first: present and consistent. */
    if (frmIn == NULL || !FRM_TryValidate(frmIn, sReason))
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* And the two output pointers, before either is written. */
    if (ppTableOut == NULL || pppFramesOut == NULL)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Nothing made yet; fail closed. */
    ppFrames = NULL;
    pTable = NULL;
    pScratch = NULL;
    aiWork = NULL;
    (*ppTableOut)  = NULL;
    (*pppFramesOut) = NULL;

    /* The stack must be a readable 8-bit RGBA picture, and the table size   */
    /* one a table can be made for, before the stack's size can size the     */
    /* scratch.  When either is not, the PALETTE BUILD makes the refusal,    */
    /* so a stack of another shape is refused in the quantiser's words.      */
    /* Handing the refusal to the frames Into instead                        */
    /* would have it refuse its missing row list first, in words that name   */
    /* no stack.  The build is handed a cleared record and a four-byte       */
    /* scratch, and refuses such a stack or table size before it touches     */
    /* either, so neither needs releasing.                                   */
    if (imgStackIn == NULL || !IMG_TryValidate(imgStackIn, NULL) ||
        imgStackIn->IMG_iChannels != IMG_CHANNELS_RGBA || imgStackIn->IMG_iBitsPerSample != IMG_BITS_8 ||
        iTableEntries < 1 || iTableEntries > GIF_PALETTE_ENTRIES)
    {   /* Handed to the palette build, which says why. */
        GIFQ_Init(&palRefusal);
        GIF_TryBuildQuantPaletteInto(imgStackIn, iTableEntries, bReserve, bDither, &palRefusal,
                                     IMG_Bytes(arrRefusal, (int)sizeof(arrRefusal)), sReason);
        return(FALSE);
    }

    /* Every frame has the first one's pixel count. */
    iPixels = frmIn->FRM_ppFrames[0]->IMG_iWidth *
        frmIn->FRM_ppFrames[0]->IMG_iHeight;

    /* The stack's scratch, the rows and, dithering, one frame's working    */
    /* ints reused for every frame, then the table.  A validated RGBA       */
    /* stack's sample count fits an int.  THEY ARE MADE IN A FIXED ORDER,   */
    /* each refused in its own words: first the quantiser's scratch, four   */
    /* bytes a stack pixel.                                                 */
    pScratch = Gif_Allocate(imgStackIn->IMG_iWidth * imgStackIn->IMG_iHeight * GIF_CHANNELS,
                            sizeof(*pScratch));

    if (pScratch == NULL)
    {   /* The quantiser's words, the stack's pixel count named. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: no memory for a %d-pixel quantiser scratch copy",
            imgStackIn->IMG_iWidth * imgStackIn->IMG_iHeight);
        goto GIF_TryQuantiseFrames_error_cleanup;
    }

    /* Then the row list, the rows and the dither's ints, one refusal for   */
    /* them all.                                                            */
    ppFrames = Gif_Allocate(frmIn->FRM_iFrameCount, sizeof(*ppFrames));

    if (ppFrames != NULL)
    {   /* The list made: its rows, one frame's index row per iteration,   */
        /* the slots not reached left null, so a refusal part way frees    */
        /* exactly the rows made.                                          */
        for (i = 0; i < frmIn->FRM_iFrameCount && (i == 0 || ppFrames[i - 1] != NULL); i++)
        {   /* One frame's row per iteration, until one is refused. */
            ppFrames[i] = Gif_Allocate(iPixels, sizeof(*ppFrames[i]));
        }
    }

    if (ppFrames != NULL && ppFrames[frmIn->FRM_iFrameCount - 1] != NULL && bDither)
    {   /* Every row made, and dithering: one frame's working ints. */
        aiWork = Gif_Allocate(iPixels * GIF_CHANNELS, sizeof(*aiWork));
    }

    if (ppFrames == NULL || ppFrames[frmIn->FRM_iFrameCount - 1] == NULL || (bDither && aiWork == NULL))
    {   /* No memory for the frames' indices: refused, the frames named. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: no memory to map %d frames of %d pixels to their palette",
            frmIn->FRM_iFrameCount, iPixels);
        goto GIF_TryQuantiseFrames_error_cleanup;
    }

    /* The color table last, three bytes an entry; no memory is refused,   */
    /* in words of its own.                                                */
    pTable = Gif_Allocate(iTableEntries * GIF_RGB_STRIDE, sizeof(*pTable));

    if (pTable == NULL)
    {   /* Not enough memory for the color table. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: not enough memory for a color table");
        goto GIF_TryQuantiseFrames_error_cleanup;
    }

    /* The one implementation, into those rows and buffers. */
    if (!GIF_TryQuantiseFramesInto(frmIn, imgStackIn, iTableEntries, bReserve, bDither,
                                   IMG_Bytes(pTable, iTableEntries * GIF_RGB_STRIDE),
                                   ppFrames, frmIn->FRM_iFrameCount, iPixels,
                                   IMG_Bytes(pScratch, imgStackIn->IMG_iWidth * imgStackIn->IMG_iHeight * GIF_CHANNELS),
                                   IMG_Ints(aiWork, iPixels * GIF_CHANNELS),
                                   IMG_Bytes(arrPaletteTables, GIF_QUANT_TABLE_BYTES),
                                   IMG_Ints(aiSearch, GIF_QUANT_SEARCH_INTS), sReason))
    {   /* Refused; its reason stands. */
        goto GIF_TryQuantiseFrames_error_cleanup;
    }

    /* The scratch has done its work; the table and rows are handed over. */
    free(pScratch);
    free(aiWork);
    (*ppTableOut) = pTable;
    (*pppFramesOut) = ppFrames;

    /* One palette for the animation, every frame mapped into it. */
    return(TRUE);

GIF_TryQuantiseFrames_error_cleanup:
    /* Everything this cover made is freed: each row made, the list, the   */
    /* table and the scratch.                                              */
    Gif_ReleaseIndices(&ppFrames, frmIn->FRM_iFrameCount);
    free(pTable);
    free(pScratch);
    free(aiWork);

    /* Refused: the table and row outputs stay null. */
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryQuantiseFramesInto:                                                 */
/*                                                                            */
/* One adaptive palette for a whole animation -- built over the frames        */
/* stacked into one picture -- and every frame mapped into it, dithered or    */
/* not, into buffers the caller passes in: the wire-form table (entries x 3   */
/* bytes), N frame index rows (ppFramesIo, each iFrameIndexLength long, the   */
/* frame's pixel count or more), the palette build's scratch (four bytes a    */
/* stack pixel), one frame's dither ints (four a pixel, reused for every      */
/* frame; may be null when not dithering), the palette's tables               */
/* (GIF_QUANT_TABLE_BYTES) and the lookup stack (GIF_QUANT_SEARCH_INTS).      */
/* Nothing is allocated.  GIF_TryQuantiseFrames is the allocating cover.      */
/* It takes a row pointer a frame, refuses a null table or stack, and tests   */
/* every buffer the mapping needs before any work, in one refusal.            */
/*                                                                            */
/* Arguments:                                                                 */
/*     frmIn             : The frame set, validated here.  A null pointer,    */
/*                         or a set that does not validate, is refused.       */
/*     imgStackIn        : The frames stacked (GIF_TryStackFramesInto).       */
/*     iTableEntries     : Entries the table will carry.                      */
/*     bReserve          : TRUE when index 0 is the transparent index.        */
/*     bDither           : TRUE dithers each frame within itself.             */
/*     mbufTable         : The table, its length with it.                     */
/*     ppFramesIo        : The N rows' pointers; the rows receive the         */
/*                         indices.  A null list, or a null row, is refused.  */
/*     iFramesLength     : Entries in ppFramesIo; the set's frame count or    */
/*                         more, or it is refused.                            */
/*     iFrameIndexLength : Each row's length; a frame's pixel count or more.  */
/*     mbufScratch       : The palette build's scratch.                       */
/*     mbufWork          : One frame's dither ints.                           */
/*     mbufPaletteTables : The palette's tables.  A null pointer or a         */
/*                         shorter buffer is refused, as for the next.        */
/*     mbufSearch        : The lookup stack.                                  */
/*     sReason           : Receives "" or why the mapping was refused.        */
/*                                                                            */
/* Returns:                                                                   */
/*     int               : TRUE when every frame is mapped and the table      */
/*                         written.                                           */
/*----------------------------------------------------------------------------*/

int GIF_TryQuantiseFramesInto(const FRM_strctFrameSet *frmIn, const IMG_strctBuffer *imgStackIn,
    int iTableEntries, int bReserve, int bDither, IMG_strctBytes mbufTable,
    uint8_t *const ppFramesIo[], int iFramesLength, int iFrameIndexLength,
    IMG_strctBytes mbufScratch, IMG_strctInts mbufWork,
    IMG_strctBytes mbufPaletteTables, IMG_strctInts mbufSearch,
    char sReason[])
{
    uint8_t *pTable;
    int iTableLength;
    uint8_t *pScratch;
    int iScratchLength;
    int *pWork;
    int iWorkLength;
    uint8_t *pPaletteTables;
    int iPaletteTablesLength;
    int *pSearch;
    int iSearchLength;
    GIFQ_strctQuantPalette palRecord;
    GIFQ_strctQuantPalette *pal;
    int iPixels;
    int iTableBytes;
    int bRowsShort;
    int bOk;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pTable = mbufTable.IMGBY_pData;
    iTableLength = mbufTable.IMGBY_iCount;
    pScratch = mbufScratch.IMGBY_pData;
    iScratchLength = mbufScratch.IMGBY_iCount;
    pWork = mbufWork.IMGIN_pData;
    iWorkLength = mbufWork.IMGIN_iCount;
    pPaletteTables = mbufPaletteTables.IMGBY_pData;
    iPaletteTablesLength = mbufPaletteTables.IMGBY_iCount;
    pSearch = mbufSearch.IMGIN_pData;
    iSearchLength = mbufSearch.IMGIN_iCount;

    /* The local record, every vector the caller's, attached below;   */
    /* released at the end.                                           */
    pal = &palRecord;
    GIFQ_Init(pal);
    bOk = FALSE;

    /* The set, the row list and the palette's fixed tables checked first. */
    if (frmIn == NULL || !FRM_TryValidate(frmIn, sReason) ||
        ppFramesIo == NULL || iFramesLength < frmIn->FRM_iFrameCount ||
        pPaletteTables == NULL || iPaletteTablesLength < GIF_QUANT_TABLE_BYTES ||
        pSearch == NULL || iSearchLength < GIF_QUANT_SEARCH_INTS)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        goto GIF_TryQuantiseFramesInto_cleanup;
    }

    /* Then every buffer the mapping needs, before any work, in one refusal:   */
    /* the table, a row a frame of a frame's pixels                            */
    /* or more, and a frame's error ints when dithering.  Every frame has      */
    /* the first one's pixel count.  A table size outside 1 to                 */
    /* GIF_PALETTE_ENTRIES does not size the table, so it is left to the       */
    /* palette build's refusal.                                                */
    iPixels = frmIn->FRM_ppFrames[0]->IMG_iWidth * frmIn->FRM_ppFrames[0]->IMG_iHeight;
    iTableBytes = 0;
    bRowsShort = (iFrameIndexLength < iPixels);

    if (iTableEntries >= 1 && iTableEntries <= GIF_PALETTE_ENTRIES)
    {   /* A table size that sizes the table. */
        iTableBytes = iTableEntries * GIF_RGB_STRIDE;
    }

    for (i = 0; i < frmIn->FRM_iFrameCount; i++)
    {   /* One row slot per iteration: a slot with no row is a short row. */
        if (ppFramesIo[i] == NULL)
        {   /* No row for this frame. */
            bRowsShort = TRUE;
        }
    }

    if (pTable == NULL || iTableLength < iTableBytes || bRowsShort ||
        (bDither && (pWork == NULL || iWorkLength < iPixels * GIF_CHANNELS)))
    {   /* A buffer missing or shorter than the animation needs. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: the frames' quantiser needs a %d-byte table, %lld index bytes, a dithered frame's %d error ints and a %d-int lookup stack",
            iTableBytes, (long long)frmIn->FRM_iFrameCount * (long long)iPixels, iPixels * GIF_CHANNELS,
            GIF_QUANT_SEARCH_INTS);
        goto GIF_TryQuantiseFramesInto_cleanup;
    }

    /* The palette's five tables and the lookup stack's two halves,      */
    /* attached as the caller's: GIFQ_Init's clear left every own flag   */
    /* FALSE, where GIF_TryQuantiseToPaletteInto sets them by name.      */
    pal->GIFQ_pRed = pPaletteTables;
    pal->GIFQ_iRedLength = GIF_PALETTE_ENTRIES;
    pal->GIFQ_pGreen = pPaletteTables + GIF_PALETTE_ENTRIES;
    pal->GIFQ_iGreenLength = GIF_PALETTE_ENTRIES;
    pal->GIFQ_pBlue = pPaletteTables + (2 * GIF_PALETTE_ENTRIES);
    pal->GIFQ_iBlueLength = GIF_PALETTE_ENTRIES;
    pal->GIFQ_pSplitElt = pPaletteTables + (3 * GIF_PALETTE_ENTRIES);
    pal->GIFQ_iSplitEltLength = GIF_PALETTE_ENTRIES;
    pal->GIFQ_pSplitValue = pPaletteTables + (4 * GIF_PALETTE_ENTRIES);
    pal->GIFQ_iSplitValueLength = GIF_PALETTE_ENTRIES;
    pal->GIFQ_piSearchNode = pSearch;
    pal->GIFQ_iSearchNodeLength = GIF_QUANT_STACK_DEPTH;
    pal->GIFQ_piSearchDist = pSearch + GIF_QUANT_STACK_DEPTH;
    pal->GIFQ_iSearchDistLength = GIF_QUANT_STACK_DEPTH;

    /* The palette over every frame at once. */
    if (!GIF_TryBuildQuantPaletteInto(imgStackIn, iTableEntries, bReserve, bDither, pal,
        IMG_Bytes(pScratch, iScratchLength), sReason))
    {   /* The palette builder declined; it says why. */
        goto GIF_TryQuantiseFramesInto_cleanup;
    }

    /* Every row, the working ints and the table were tested above. */
    for (i = 0; i < frmIn->FRM_iFrameCount; i++)
    {   /* One frame per iteration, mapped on its own. */
        if (bDither)
        {   /* Diffuse each pixel's error by GIF_DiffuseError's   */
            /* neighbour rules, within this frame only.           */
            if (!GIF_QuantiseDitherInto(frmIn->FRM_ppFrames[i], pal, IMG_Bytes(ppFramesIo[i], iFrameIndexLength),
                IMG_Ints(pWork, iWorkLength)))
            {   /* A guard: the buffers were tested above and the lookup   */
                /* stack is the caller's, attached.                        */
                Gif_SetReason(sReason, IMG_REASON_BYTES,
                    "GIF: native allocation, append or buffer operation failed");
                goto GIF_TryQuantiseFramesInto_cleanup;
            }
        }
        else
        {   /* Decide every pixel on its own. */
            if (!GIF_QuantiseThreshold(frmIn->FRM_ppFrames[i], pal, IMG_Bytes(ppFramesIo[i], iFrameIndexLength)))
            {   /* A guard: the row was tested above and the lookup   */
                /* stack is the caller's, attached.                   */
                Gif_SetReason(sReason, IMG_REASON_BYTES,
                    "GIF: native allocation, append or buffer operation failed");
                goto GIF_TryQuantiseFramesInto_cleanup;
            }
        }
    }

    /* The palette in the wire form, into the caller's table. */
    if (!GIF_TryFillQuantTable(pal, iTableEntries, IMG_Bytes(pTable, iTableLength)))
    {   /* A guard: the table was tested above, and the palette is built. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: the color table needs %d bytes",
            iTableEntries * GIF_RGB_STRIDE);
        goto GIF_TryQuantiseFramesInto_cleanup;
    }

    /* One palette for the animation, every frame mapped into it. */
    bOk = TRUE;

    /* The local record released: every vector the caller's, so nothing   */
    /* freed.                                                             */
GIF_TryQuantiseFramesInto_cleanup:
    GIFQ_Release(&pal);

    /* The recorded status. */
    return(bOk);
}

/*-----------------------------------------------------------------------------*/
/* GIF_TryWriteOneFrame:                                                       */
/*                                                                             */
/* THE ALLOCATING FORM of GIF_TryWriteOneFrameInto, kept for every existing    */
/* caller: passes no buffers, so the one implementation makes the crop and     */
/* the LZW buffers and frees them.  NOTHING IN THIS LIBRARY CALLS THIS:        */
/* GIF_TryEncodeFramesInto calls GIF_TryWriteOneFrameInto with the caller's    */
/* crop and LZW buffers.                                                       */
/*                                                                             */
/* Arguments:                                                                  */
/*     bwOut         : Destination.  Refused as the one implementation         */
/*                     refuses it, like every argument.                        */
/*     frmIn         : The frame set (delays read from it).                    */
/*     ppFramesIo    : Every frame's indices; a delta frame's are rewritten.   */
/*     iFramesLength : Entries in ppFramesIo.                                  */
/*     iFramePixels  : One frame's pixel count.                                */
/*     mbufPrevIn    : The previous frame's indices as they stood BEFORE the   */
/*                     delta pass rewrote them -- what the canvas shows once   */
/*                     that frame has drawn -- or null for the first frame or  */
/*                     a full-canvas write.  Read only.                        */
/*     iFrame        : Which frame.                                            */
/*     iWidth        : The screen's width.                                     */
/*     iHeight       : The screen's height.                                    */
/*     bDelta        : TRUE when delta encoding.                               */
/*     bReserve      : TRUE when index 0 is the transparent index.             */
/*     iMinCodeSize  : The LZW minimum code size for the table.                */
/*     sReason       : Receives "" or why the frame was refused.               */
/*                                                                             */
/* Returns:                                                                    */
/*     int           : TRUE when the frame was written.                        */
/*-----------------------------------------------------------------------------*/

int GIF_TryWriteOneFrame(BYTEW_strctWriter *bwOut, const FRM_strctFrameSet *frmIn,
    uint8_t *const ppFramesIo[], int iFramesLength, int iFramePixels, IMG_strctBytes mbufPrevIn, int iFrame, int iWidth, int iHeight, int bDelta, int bReserve,
    int iMinCodeSize, char sReason[])
{
    uint8_t *pPrevIn;
    int iPrevLength;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pPrevIn = mbufPrevIn.IMGBY_pData;
    iPrevLength = mbufPrevIn.IMGBY_iCount;

    /* The one implementation, making its own buffers. */
    return(GIF_TryWriteOneFrameInto(bwOut, frmIn, ppFramesIo, iFramesLength, iFramePixels,
                                    IMG_Bytes(pPrevIn, iPrevLength), iFrame, iWidth, iHeight, bDelta,
                                    bReserve, iMinCodeSize, IMG_Bytes(NULL, 0), IMG_Bytes(NULL, 0), GIF_Entries(NULL, 0),
                                    sReason));
}

/*-----------------------------------------------------------------------------*/
/* GIF_TryWriteOneFrameInto:                                                   */
/*                                                                             */
/* Writes one animation frame: its control extension, its descriptor           */
/* and its raster, cropped to the changed region when delta encoding.          */
/* The crop buffer (width x height or more) and the LZW buffers (as            */
/* GIF_TryEncodeLzwRasterInto takes them) are the caller's when given, so      */
/* nothing is allocated; each passed null is made here and freed.              */
/* GIF_TryWriteOneFrame is the allocating cover, passing none.                 */
/*                                                                             */
/* THE DISPOSAL VALUE DISTINGUISHES HOW THE TWO FORMS KEEP THE CANVAS.         */
/* Delta frames carry GIF_DISPOSE_KEEP, so each frame stays on the             */
/* canvas for the next one to patch.  Full-canvas frames carry                 */
/* GIF_DISPOSE_BACKGROUND, which this decoder applies by clearing to           */
/* transparent before the next frame draws, making each self-contained.        */
/* GIF_ApplyPendingDisposal's header says why that reading of it.              */
/*                                                                             */
/* Arguments:                                                                  */
/*     bwOut         : Destination.  Advanced past the frame.  A null pointer  */
/*                     is refused.                                             */
/*     frmIn         : The animation, for the delay.  A null pointer, or one   */
/*                     with no delays or none for iFrame, is refused.          */
/*     ppFramesIo    : Per-frame indices; the delta pass rewrites unchanged    */
/*                     pixels in the current frame's array.  A null list, or   */
/*                     a null row for iFrame, is refused.                      */
/*     iFramesLength : Entries in ppFramesIo; iFrame must lie below it.        */
/*     iFramePixels  : Each frame row's length; the canvas's pixel count or    */
/*                     more, or it is refused.                                 */
/*     mbufPrevIn    : The previous frame's indices as they stood BEFORE the   */
/*                     delta pass rewrote them -- what the canvas shows once   */
/*                     that frame has drawn -- or null for the first frame or  */
/*                     a full-canvas write.  Read only; a short one is         */
/*                     refused.                                                */
/*     iFrame        : Which frame to write.                                   */
/*     iWidth        : Canvas width in pixels.                                 */
/*     iHeight       : Canvas height in pixels.                                */
/*     bDelta        : TRUE crops to the changed region.                       */
/*     bReserve      : TRUE when index 0 is transparent; required with bDelta. */
/*     iMinCodeSize  : The LZW minimum code size for the table.                */
/*     mbufCrop      : The crop buffer, or null.                               */
/*     mbufPending   : The LZW pending sub-block, or null.                     */
/*     mbufStrings   : The LZW dictionary, or null.                            */
/*     sReason       : Receives "" or why the frame was refused.               */
/*                                                                             */
/* Returns:                                                                    */
/*     int           : TRUE when the frame was written; a short crop buffer    */
/*                     is refused.                                             */
/*-----------------------------------------------------------------------------*/

int GIF_TryWriteOneFrameInto(BYTEW_strctWriter *bwOut, const FRM_strctFrameSet *frmIn,
    uint8_t *const ppFramesIo[], int iFramesLength, int iFramePixels, IMG_strctBytes mbufPrevIn, int iFrame, int iWidth, int iHeight, int bDelta, int bReserve,
    int iMinCodeSize, IMG_strctBytes mbufCrop, IMG_strctBytes mbufPending, GIF_strctEntries mbufStrings, char sReason[])
{
    uint8_t *pPrevIn;
    int iPrevLength;
    uint8_t *pCrop;
    int iCropLength;
    uint8_t *pPending;
    int iPendingLength;
    GIFD_strctEntry *pStrings;
    int iStringsLength;
    int bAny;
    int bOk;
    int bOwnRaster;
    uint8_t *pRaster;
    int iLeft;
    int iTop;
    int iRight;
    int iBottom;
    int iDisposal;
    int iTransparent;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pPrevIn = mbufPrevIn.IMGBY_pData;
    iPrevLength = mbufPrevIn.IMGBY_iCount;
    pCrop = mbufCrop.IMGBY_pData;
    iCropLength = mbufCrop.IMGBY_iCount;
    pPending = mbufPending.IMGBY_pData;
    iPendingLength = mbufPending.IMGBY_iCount;
    pStrings = mbufStrings.GIFEN_pData;
    iStringsLength = mbufStrings.GIFEN_iCount;

    /* The writer, the set, the frame's row and the sizes checked first. */
    if (bwOut == NULL ||
        frmIn == NULL ||
        frmIn->FRM_piDelaysMs == NULL ||
        ppFramesIo == NULL ||
        iFrame < 0 ||
        iFrame >= iFramesLength ||
        iFrame >= frmIn->FRM_iDelayCount ||
        iWidth < 1 ||
        iHeight < 1 ||
        (int64_t)iWidth * iHeight > iFramePixels ||
        ppFramesIo[iFrame] == NULL ||
        (pPrevIn != NULL &&
        iPrevLength < (int64_t)iWidth * iHeight))
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* No raster yet: a crop made here is this function's to free; a whole   */
    /* frame row stays the caller's.                                         */
    pRaster = NULL;
    bOwnRaster = FALSE;
    bOk = FALSE;

    /* Stays "" unless the raster writer below replaces it. */
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    if (bReserve)
    {   /* Index 0 is declared and must not be drawn. */
        iTransparent = 0;
    }
    else
    {   /* No index is declared at all. */
        iTransparent = -1;
    }

    if (bDelta)
    {   /* Each frame stays on the canvas for the next to patch. */
        iDisposal = GIF_DISPOSE_KEEP;
    }
    else
    {   /* This decoder clears the canvas before the next frame, so   */
        /* each full-canvas frame is self-contained.                  */
        iDisposal = GIF_DISPOSE_BACKGROUND;
    }

    /* The whole canvas, unless the delta test below narrows it. */
    iLeft   = 0;
    iTop    = 0;
    iRight  = iWidth;
    iBottom = iHeight;

    if (bDelta && iFrame > 0 && pPrevIn != NULL)
    {   /* Crop to what actually changed, and mark the rest     */
        /* transparent so the previous frame shows through --   */
        /* or, with no index reserved, leave the rest its own   */
        /* index, which draws what is already there.            */
        /* Compared against the previous frame as it was        */
        /* quantised, never its rewritten array, in which a     */
        /* pixel left alone holds the transparent index and     */
        /* would read as changed in this frame.                 */
        if (!GIF_FindChangedBounds(IMG_Bytes(pPrevIn, iPrevLength), IMG_Bytes(ppFramesIo[iFrame], iFramePixels), iWidth, iHeight, iTransparent,
            &iLeft, &iTop, &iRight, &iBottom, &bAny))
        {   /* The comparison was refused -- a buffer short for the frame --   */
            /* which is not two identical frames: those answer TRUE.           */
            Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: invalid delta index storage");
            goto GIF_TryWriteOneFrameInto_cleanup;
        }

        if (!bAny)
        {   /* NOTHING CHANGED, which is legal and usually means the    */
            /* caller wants a longer pause.  The frame still has to     */
            /* exist, because the DELAY lives on it -- dropping the     */
            /* frame would drop the pause.  One pixel is the smallest   */
            /* thing that carries a delay: transparent when an index    */
            /* is reserved, else its own unchanged index.               */
            iLeft   = 0;
            iTop    = 0;
            iRight  = 1;
            iBottom = 1;
        }
    }

    /* The extension and the descriptor go ahead of the raster. */
    if (!GIF_WriteFrameControl(bwOut, frmIn->FRM_piDelaysMs[iFrame], iDisposal,
        iTransparent) ||
        !GIF_WriteFrameDescriptor(bwOut, iLeft, iTop, iRight - iLeft, iBottom - iTop))
    {   /* The writer refused the extension or the descriptor: a full     */
        /* window or no memory, worded apart, each naming the frame and   */
        /* how far the output got.                                        */
        if (bwOut->BYTEW_bOverflow)
        {   /* A fixed window with no room left. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF encode: frame %d: no room in the output window to write it, %d bytes written so far",
                iFrame, BYTEW_Length(bwOut));
        }
        else
        {   /* A growing writer that could not grow. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF encode: frame %d: no memory to write it, %d bytes written so far",
                iFrame, BYTEW_Length(bwOut));
        }

        goto GIF_TryWriteOneFrameInto_cleanup;
    }

    if (iLeft == 0 && iTop == 0 && iRight == iWidth && iBottom == iHeight)
    {   /* The whole canvas, so the index array is already the   */
        /* raster and no copy is needed.                         */
        pRaster = ppFramesIo[iFrame];
    }
    else if (pCrop != NULL)
    {   /* A cropped rectangle out of the canvas, into the caller's buffer. */
        if (!GIF_TryCropIndicesInto(IMG_Bytes(ppFramesIo[iFrame], iFramePixels), iWidth,
            iLeft, iTop, iRight - iLeft, iBottom - iTop, IMG_Bytes(pCrop, iCropLength)))
        {   /* The crop buffer is shorter than the rectangle. */
            Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: the crop buffer needs %d bytes",
                (iRight - iLeft) * (iBottom - iTop));
            goto GIF_TryWriteOneFrameInto_cleanup;
        }

        /* The crop buffer is the raster. */
        pRaster = pCrop;
    }
    else
    {   /* A cropped rectangle out of the canvas, made here. */
        pRaster = GIF_CropIndices(IMG_Bytes(ppFramesIo[iFrame], iFramePixels), iWidth,
            iLeft, iTop, iRight - iLeft, iBottom - iTop);
        bOwnRaster = TRUE;

        if (pRaster == NULL)
        {   /* No memory for the cropped rectangle: refused. */
            Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: not enough memory for a cropped frame");
            goto GIF_TryWriteOneFrameInto_cleanup;
        }
    }

    /* The raster, with the caller's LZW buffers when given. */
    if (!GIF_TryEncodeLzwRasterInto(bwOut, IMG_Bytes(pRaster, (iRight - iLeft) * (iBottom - iTop)),
        iMinCodeSize, IMG_Bytes(pPending, iPendingLength), GIF_Entries(pStrings, iStringsLength),
        sReason))
    {   /* The raster writer refused; it says why. */
        goto GIF_TryWriteOneFrameInto_cleanup;
    }

    /* One complete frame: control, descriptor and raster. */
    bOk = TRUE;

GIF_TryWriteOneFrameInto_cleanup:
    /* Only a crop made here is this function's to free. */
    if (bOwnRaster)
    {   /* The rectangle was cropped into a buffer made here: freed (a   */
        /* null one, when that failed, frees nothing).                   */
        free(pRaster);
    }

    /* TRUE only when the whole frame was written. */
    return(bOk);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryEncodeFramesSizes:                                                  */
/*                                                                            */
/* Says what GIF_TryEncodeFramesInto needs to write an animation, making      */
/* every refusal the frames encode would make -- the set, the screen size,    */
/* the table size, a frame's shape or partial alpha, the loop count, the      */
/* transparency mode, a stack too tall -- so a caller can size its buffers.   */
/* It reads the frames once (whether their colors fit the table, the exact    */
/* palette's own test) on this call's own stack, allocating nothing.          */
/*                                                                            */
/* The sizes, each 0 when unused: the stack (w x h x N x 4); the indices      */
/* (w x h x N; frame i's row at i x w x h); the quantiser's scratch (the      */
/* stack's bytes) and one frame's dither ints (w x h x 4), only when the      */
/* colors do not fit; and one frame's bytes (w x h), the size of each of      */
/* the three frame buffers (the crop and the two delta sources).  The fixed   */
/* ones are GIF_ENCODE_TABLE_BYTES, GIF_ENCODE_MAP_ENTRIES,                   */
/* GIF_QUANT_SEARCH_INTS, and N frame-row pointers.  The output is a BOUND:   */
/* the header, screen descriptor, table and loop extension, the trailer,      */
/* and per frame its control extension and descriptor and the still           */
/* encoder's raster bound; a bound past the largest int is refused.           */
/*                                                                            */
/* Arguments:                                                                 */
/*     frmIn          : The frame set.  A null pointer, or a set that does    */
/*                      not validate, is refused.                             */
/*     optIn          : Encode options, or null for the defaults.             */
/*     piOutputBytes  : Receives the output bound.  A null pointer is         */
/*                      refused, as for the next five.                        */
/*     piStackBytes   : Receives the stack's bytes.                           */
/*     piIndexBytes   : Receives the indices' bytes.                          */
/*     piScratchBytes : Receives the quantiser's scratch bytes, or 0.         */
/*     piWorkInts     : Receives one frame's dither ints, or 0.               */
/*     piFrameBytes   : Receives one frame's bytes.                           */
/*     sReason        : Receives "" or why the set would be refused.          */
/*                                                                            */
/* Returns:                                                                   */
/*     int            : TRUE when the animation can be written and every      */
/*                      size stands.                                          */
/*----------------------------------------------------------------------------*/

int GIF_TryEncodeFramesSizes(const FRM_strctFrameSet *frmIn, const GIFOPT_strctEncodeOptions *optIn,
    int *piOutputBytes, int *piStackBytes, int *piIndexBytes, int *piScratchBytes,
    int *piWorkInts, int *piFrameBytes, char sReason[])
{
    GIFD_strctEntry arrSeen[GIF_EXACT_SEEN_ENTRIES];
    GIFOPT_strctEncodeOptions optDefault;
    const GIFOPT_strctEncodeOptions *optUse;
    const uint8_t *pSamples;
    int64_t lStack;
    int64_t lCodes;
    int64_t lDataBytes;
    int64_t lTotal;
    int iTableEntries;
    int iFrames;
    int iWidth;
    int iHeight;
    int iPixels;
    int bHasHoles;
    int bReserve;
    int bDelta;
    int bQuantise;
    int iUsable;
    int iCount;
    int iKey;
    int iIndex;
    int iMinCodeSize;
    int iPerReset;
    int f;
    int i;

    /* The six output pointers checked first. */
    if (piOutputBytes == NULL || piStackBytes == NULL || piIndexBytes == NULL ||
        piScratchBytes == NULL || piWorkInts == NULL || piFrameBytes == NULL)
    {   /* The sizes have nowhere to go. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Fail closed: no size unless every check passes. */
    *piOutputBytes = 0;
    *piStackBytes = 0;
    *piIndexBytes = 0;
    *piScratchBytes = 0;
    *piWorkInts = 0;
    *piFrameBytes = 0;
    Gif_SetReason(sReason, IMG_REASON_BYTES, "");

    /* The frames encode's checks, in its order and words. */
    if (frmIn == NULL)
    {   /* Missing argument, not bad data. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: null frmIn argument");
        return(FALSE);
    }

    if (!FRM_TryValidate(frmIn, sReason))
    {   /* The set is internally inconsistent; the validator says how. */
        Gif_PrefixReason(sReason, IMG_REASON_BYTES, "GIF encode: ");
        return(FALSE);
    }

    /* The frame count and the screen's size: the validated set's first   */
    /* frame, whose size every frame shares.                              */
    iFrames = frmIn->FRM_iFrameCount;
    iWidth  = frmIn->FRM_ppFrames[0]->IMG_iWidth;
    iHeight = frmIn->FRM_ppFrames[0]->IMG_iHeight;

    if (iWidth > GIF_MAX_DIMENSION || iHeight > GIF_MAX_DIMENSION)
    {   /* The logical screen fields are unsigned sixteen-bit. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: %dx%d exceeds the largest screen a GIF can declare, %d per side",
            iWidth, iHeight, GIF_MAX_DIMENSION);
        return(FALSE);
    }

    if (optIn == NULL)
    {   /* Null options mean the defaults. */
        optDefault = GIF_DefaultEncodeOptions();
        optUse = &optDefault;
    }
    else
    {   /* The caller's own settings. */
        optUse = optIn;
    }

    if (!GIF_TryResolveTableSize(optUse->GIFOPT_iPaletteSize, &iTableEntries,
        sReason))
    {   /* A palette size outside the permitted range. */
        return(FALSE);
    }

    if (!GIF_TryCheckFrames(frmIn, &bHasHoles, sReason))
    {   /* A frame the wrong shape, partial alpha, or a delay that   */
        /* cannot be written.                                        */
        return(FALSE);
    }

    if (optUse->GIFOPT_iLoopCount != GIFOPT_LOOP_FROM_FRAMES &&
        (optUse->GIFOPT_iLoopCount < 0 || optUse->GIFOPT_iLoopCount > GIF_MAX_LOOP_COUNT))
    {   /* A loop count the wire field cannot carry. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: loop count %d is outside 0..%d and is not GIFOPT_LOOP_FROM_FRAMES",
            optUse->GIFOPT_iLoopCount, GIF_MAX_LOOP_COUNT);
        return(FALSE);
    }

    if (optUse->GIFOPT_iLoopCount == GIFOPT_LOOP_FROM_FRAMES &&
        frmIn->FRM_iLoopCount > GIF_MAX_LOOP_COUNT)
    {   /* The set's own count is past the wire field. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: the frame set's loop count %d is past %d, the most a GIF can declare",
            frmIn->FRM_iLoopCount, GIF_MAX_LOOP_COUNT);
        return(FALSE);
    }

    if (!GIF_TryResolveTransparency(optUse->GIFOPT_iTransparency, bHasHoles,
        &bReserve, sReason))
    {   /* An unknown mode, or "none" asked of frames with holes. */
        return(FALSE);
    }

    /* Delta encoding needs the reserved index, as the encode decides it. */
    bDelta = (iFrames > 1) && GIF_CanDeltaEncode(frmIn);

    if (bDelta && optUse->GIFOPT_iTransparency != GIF_TRANSPARENCY_NONE)
    {   /* Delta on: an index is required. */
        bReserve = TRUE;
    }

    /* The stack's height and bytes, as GIF_TryStackFramesInto refuses them. */
    if (iHeight > (IMG_MAX_DIMENSION / iFrames))
    {   /* Stacking would overflow what a buffer may describe. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: %d frames of %d rows cannot be stacked for palette selection", iFrames,
            iHeight);
        return(FALSE);
    }

    /* The stack's bytes, worked in 64 bits. */
    lStack = (int64_t)iWidth * (int64_t)iHeight * (int64_t)iFrames * GIF_CHANNELS;

    if (lStack > (int64_t)INT_MAX)
    {   /* The stack cannot be addressed by an int: refused (the stack's   */
        /* samples are its bytes).                                         */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: image needs %lld samples, which exceeds the maximum array length", (long long)lStack);
        return(FALSE);
    }

    /* Whether every frame's colors fit one table: the exact palette's   */
    /* own count over the frames in order, stopping at one too many.     */
    iPixels = iWidth * iHeight;

    if (bReserve)
    {   /* Entry 0 is the hole, so one fewer color fits. */
        iUsable = iTableEntries - 1;
    }
    else
    {   /* Every entry is a color. */
        iUsable = iTableEntries;
    }

    /* The map emptied, no color counted, and no quantising until a color   */
    /* does not fit.                                                        */
    Gif_MapClear(arrSeen, GIF_EXACT_SEEN_ENTRIES);
    iCount = 0;
    bQuantise = FALSE;

    for (f = 0; f < iFrames && !bQuantise; f++)
    {   /* One frame per iteration. */
        pSamples = frmIn->FRM_ppFrames[f]->IMG_pSamples8;

        for (i = 0; i < iPixels && !bQuantise; i++)
        {   /* One pixel per iteration, until a color does not fit. */
            if (bReserve && pSamples[(i * GIF_CHANNELS) + 3] == 0)
            {   /* A hole names the reserved index. */
                continue;
            }

            /* The color's packed key, as the exact palette packs it. */
            iKey = ((int)pSamples[i * GIF_CHANNELS] << 16) |
                   ((int)pSamples[(i * GIF_CHANNELS) + 1] << 8) |
                   (int)pSamples[(i * GIF_CHANNELS) + 2];

            if (!Gif_MapFind(arrSeen, GIF_EXACT_SEEN_ENTRIES, iKey, &iIndex))
            {   /* A new color: a slot, or the quantiser. */
                if (iCount >= iUsable)
                {   /* One color too many for the table. */
                    bQuantise = TRUE;
                }
                else
                {   /* Remembered, one more slot taken. */
                    Gif_MapInsert(arrSeen, GIF_EXACT_SEEN_ENTRIES, iKey, iCount);
                    iCount = iCount + 1;
                }
            }
        }
    }

    /* The minimum code size, as the encode works it: the table's width   */
    /* in bits, floored at two.                                           */
    iMinCodeSize = GIF_ENCODE_MIN_WIDTH;

    while ((1 << iMinCodeSize) < iTableEntries)
    {   /* One doubling per iteration. */
        iMinCodeSize = iMinCodeSize + 1;
    }

    /* The still encoder's raster bound for one frame: at most a 12-bit   */
    /* code a pixel, a clear per refill, the first clear and the end      */
    /* code, two codes of slack.                                          */
    iPerReset = GIF_LZW_CODE_LIMIT - ((1 << iMinCodeSize) + 2) + 1;
    lCodes = (int64_t)iPixels + ((int64_t)iPixels / (int64_t)iPerReset) + 4;
    lDataBytes = ((lCodes * 12) + 7) / 8;

    /* The file: signature 6, screen 7, the table, the loop extension 19,   */
    /* the trailer 1, and per frame a control extension 8, a descriptor     */
    /* 10, the minimum code size 1, the data with its length bytes and      */
    /* the terminator 1.                                                    */
    lTotal = 6 + 7 + ((int64_t)iTableEntries * GIF_RGB_STRIDE) + 19 + 1 +
             (int64_t)iFrames * (8 + 10 + 1 + lDataBytes +
             ((lDataBytes + GIF_SUB_BLOCK_MAX - 1) / GIF_SUB_BLOCK_MAX) + 1);

    if (lTotal > (int64_t)INT_MAX)
    {   /* A file this large cannot be addressed by an int. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: %d frames of %dx%d have a worst-case file past two gigabytes",
            iFrames, iWidth, iHeight);
        return(FALSE);
    }

    /* The sizes. */
    *piOutputBytes = (int)lTotal;
    *piStackBytes = (int)lStack;
    *piIndexBytes = iPixels * iFrames;
    *piFrameBytes = iPixels;

    if (bQuantise)
    {   /* The quantiser runs: its scratch, and one frame's ints if dithering. */
        *piScratchBytes = (int)lStack;

        if (optUse->GIFOPT_bDither)
        {   /* Dithering: four working ints a pixel, one frame's worth. */
            *piWorkInts = iPixels * GIF_CHANNELS;
        }
    }

    /* The animation can be written, into buffers of these sizes. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryEncodeFramesInto:                                                   */
/*                                                                            */
/* Writes an animation into a window of the caller's output buffer            */
/* (iOutCapacity bytes at iOutOffset) with the caller's buffers, so nothing   */
/* is allocated: the stack, the indices, the N frame-row pointers (filled     */
/* here to point into the indices), the quantiser's scratch and one frame's   */
/* dither ints (null when the colors fit, or when not dithering), three       */
/* frame buffers (the crop and the two delta sources, the sources null when   */
/* the encode is not delta), and the fixed                                    */
/* tables, maps and lookup stack laid out as GIF_TryEncodeInto's.             */
/* GIF_TryEncodeFramesSizes says what each must hold; each may be longer.     */
/* The file is GIF_TryEncodeFrames', byte for byte.  A window too small for   */
/* the file sets *pbOverflow and refuses; any other refusal leaves it FALSE.  */
/*                                                                            */
/* Arguments:                                                                 */
/*     frmIn          : The frame set.  Refused as GIF_TryEncodeFramesSizes   */
/*                      refuses it.                                           */
/*     optIn          : Encode options, or null for the defaults.             */
/*     mbufStack      : The stack, its length with it.  Every buffer, missing */
/*                      or shorter than the sizes say, is refused, in this    */
/*                      order: the fixed tables, then the row list, then the  */
/*                      indices, crop                                         */
/*                      and delta sources (a delta encode's only); the stack  */
/*                      and the quantiser's two are left to those functions'  */
/*                      refusals.                                             */
/*     mbufIndices    : The indices, its length with it.                      */
/*     ppRows         : The N frame-row pointers, filled here.                */
/*     iRowsLength    : Entries in ppRows; the frame count or more.           */
/*     mbufScratch    : The quantiser's scratch.                              */
/*     mbufWork       : One frame's dither ints.                              */
/*     arrCrop        : The crop buffer, iFrameLength bytes.                  */
/*     arrSourceA     : The first delta source, likewise.                     */
/*     arrSourceB     : The second delta source, likewise.                    */
/*     iFrameLength   : The three frame buffers' length.                      */
/*     mbufTables     : GIF_ENCODE_TABLE_BYTES or more.  This and the next    */
/*                      three are refused when null.                          */
/*     mbufSeen       : GIF_EXACT_SEEN_ENTRIES or more.                       */
/*     mbufDictionary : GIF_DICTIONARY_SLOTS or more.                         */
/*     mbufSearch     : GIF_QUANT_SEARCH_INTS or more.                        */
/*     mbufOut        : The output buffer, its whole length with it.  A null  */
/*                      buffer is refused as a window outside it.             */
/*     iOutOffset     : Where the window starts.                              */
/*     iOutCapacity   : The window's length.                                  */
/*     piWritten      : Receives the file's length.  A null pointer is        */
/*                      refused, as for the next.                             */
/*     pbOverflow     : Receives TRUE when the window was too small.          */
/*     sReason        : Receives "" or why the set was refused.               */
/*                                                                            */
/* Returns:                                                                   */
/*     int            : TRUE when the whole file is in the window.            */
/*----------------------------------------------------------------------------*/

int GIF_TryEncodeFramesInto(const FRM_strctFrameSet *frmIn, const GIFOPT_strctEncodeOptions *optIn,
    IMG_strctBytes mbufStack, IMG_strctBytes mbufIndices,
    uint8_t *ppRows[], int iRowsLength, IMG_strctBytes mbufScratch,
    IMG_strctInts mbufWork, uint8_t arrCrop[], uint8_t arrSourceA[], uint8_t arrSourceB[],
    int iFrameLength, IMG_strctBytes mbufTables, GIF_strctEntries mbufSeen, GIF_strctEntries mbufDictionary, IMG_strctInts mbufSearch, IMG_strctBytes mbufOut,
    int iOutOffset, int iOutCapacity, int *piWritten, int *pbOverflow, char sReason[])
{
    uint8_t *pStack;
    int iStackLength;
    uint8_t *pIndices;
    int iIndicesLength;
    uint8_t *pScratch;
    int iScratchLength;
    int *pWork;
    int iWorkLength;
    uint8_t *pTables;
    int iTablesLength;
    GIFD_strctEntry *pSeen;
    int iSeenLength;
    GIFD_strctEntry *pDictionary;
    int iDictionaryLength;
    int *pSearch;
    int iSearchLength;
    uint8_t *pOut;
    int iOutLength;
    IMG_strctBuffer imgStack;
    BYTEW_strctWriter writerRecord;
    BYTEW_strctWriter *bwOut;
    uint8_t *pTable;
    uint8_t *pQuantTables;
    uint8_t *pPending;
    uint8_t *pPrev;
    uint8_t *pThis;
    int iOutputBytes;
    int iStackBytes;
    int iIndexBytes;
    int iScratchBytes;
    int iWorkInts;
    int iFrameBytes;
    int iTableEntries;
    int iColorCount;
    int iMinCodeSize;
    int iFrames;
    int iWidth;
    int iHeight;
    int iPixels;
    int iLoopCount;
    int bHasHoles;
    int bReserve;
    int bDelta;
    int bTooMany;
    int bWriterReady;
    int bOk;
    int i;
    GIFOPT_strctEncodeOptions optDefault;
    const GIFOPT_strctEncodeOptions *optUse;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pStack = mbufStack.IMGBY_pData;
    iStackLength = mbufStack.IMGBY_iCount;
    pIndices = mbufIndices.IMGBY_pData;
    iIndicesLength = mbufIndices.IMGBY_iCount;
    pScratch = mbufScratch.IMGBY_pData;
    iScratchLength = mbufScratch.IMGBY_iCount;
    pWork = mbufWork.IMGIN_pData;
    iWorkLength = mbufWork.IMGIN_iCount;
    pTables = mbufTables.IMGBY_pData;
    iTablesLength = mbufTables.IMGBY_iCount;
    pSeen = mbufSeen.GIFEN_pData;
    iSeenLength = mbufSeen.GIFEN_iCount;
    pDictionary = mbufDictionary.GIFEN_pData;
    iDictionaryLength = mbufDictionary.GIFEN_iCount;
    pSearch = mbufSearch.IMGIN_pData;
    iSearchLength = mbufSearch.IMGIN_iCount;
    pOut = mbufOut.IMGBY_pData;
    iOutLength = mbufOut.IMGBY_iCount;

    /* The two result pointers checked first. */
    if (piWritten == NULL || pbOverflow == NULL)
    {   /* The results have nowhere to go. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Fail closed: nothing written, no overflow, no writer yet. */
    *piWritten = 0;
    *pbOverflow = FALSE;
    bwOut = &writerRecord;
    memset(bwOut, 0, sizeof(*bwOut));
    bWriterReady = FALSE;
    bOk = FALSE;

    if (pOut == NULL || iOutLength < 0 || iOutOffset < 0 || iOutCapacity < 0 ||
        iOutOffset > iOutLength || iOutCapacity > iOutLength - iOutOffset)
    {   /* The window does not lie inside the buffer given. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: the output window is not inside the buffer given");
        goto GIF_TryEncodeFramesInto_cleanup;
    }

    /* Every refusal, and the sizes the buffers are checked against: the   */
    /* sizes call is the encode's own checks.                              */
    if (!GIF_TryEncodeFramesSizes(frmIn, optIn, &iOutputBytes, &iStackBytes, &iIndexBytes,
                                  &iScratchBytes, &iWorkInts, &iFrameBytes, sReason))
    {   /* The set is refused; the reason stands. */
        goto GIF_TryEncodeFramesInto_cleanup;
    }

    /* The set's geometry and the options, as the sizes call read them. */
    iFrames = frmIn->FRM_iFrameCount;
    iWidth  = frmIn->FRM_ppFrames[0]->IMG_iWidth;
    iHeight = frmIn->FRM_ppFrames[0]->IMG_iHeight;
    iPixels = iWidth * iHeight;

    if (optIn == NULL)
    {   /* Null options mean the defaults. */
        optDefault = GIF_DefaultEncodeOptions();
        optUse = &optDefault;
    }
    else
    {   /* The caller's own settings. */
        optUse = optIn;
    }

    /* The table size, the holes and the transparency, as the sizes call   */
    /* settled them (it refused anything that would fail here).            */
    GIF_TryResolveTableSize(optUse->GIFOPT_iPaletteSize, &iTableEntries, sReason);
    GIF_TryCheckFrames(frmIn, &bHasHoles, sReason);
    GIF_TryResolveTransparency(optUse->GIFOPT_iTransparency, bHasHoles, &bReserve, sReason);

    /* Delta encoding, as the sizes call decided it: only when the frames    */
    /* allow it and the caller has not forbidden the index it needs.  It     */
    /* is settled before the buffers are tested, since only a delta encode   */
    /* needs the two previous-frame copies.                                  */
    bDelta = (iFrames > 1) && GIF_CanDeltaEncode(frmIn);

    if (bDelta && optUse->GIFOPT_iTransparency != GIF_TRANSPARENCY_NONE)
    {   /* Delta encoding is on, so an index is required. */
        bReserve = TRUE;
    }
    else
    {   /* No delta: the frames cannot be, or the caller forbade the index. */
        bDelta = FALSE;
    }

    /* THE BUFFERS ARE TESTED IN A FIXED ORDER.  First the fixed tables,   */
    /* each long enough, in one refusal naming every size; a null is       */
    /* refused and the maps are counted in entries.                        */
    if (pTables == NULL || iTablesLength < GIF_ENCODE_TABLE_BYTES ||
        pSeen == NULL || iSeenLength < GIF_EXACT_SEEN_ENTRIES ||
        pDictionary == NULL || iDictionaryLength < GIF_DICTIONARY_SLOTS ||
        pSearch == NULL || iSearchLength < GIF_QUANT_SEARCH_INTS)
    {   /* A fixed table missing or short. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: the tables need a %d-byte color table, %d bytes of palette tables and a %d-byte sub-block buffer, the maps %d and %d entries and the lookup stack %d ints",
            GIF_PALETTE_ENTRIES * GIF_RGB_STRIDE, GIF_QUANT_TABLE_BYTES, GIF_SUB_BLOCK_MAX,
            GIF_EXACT_SEEN_ENTRIES, GIF_DICTIONARY_SLOTS, GIF_QUANT_SEARCH_INTS);
        goto GIF_TryEncodeFramesInto_cleanup;
    }

    /* The row list: a pointer a frame, refused in words of its own. */
    if (ppRows == NULL || iRowsLength < iFrames)
    {   /* No row list, or one shorter than the frame count. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: the row list needs %d entries", iFrames);
        goto GIF_TryEncodeFramesInto_cleanup;
    }

    /* Then the indices, the crop and, for a delta encode only, the two   */
    /* previous-frame copies, in one refusal.  The stack is left to       */
    /* GIF_TryStackFramesInto's refusal and the quantiser's scratch and   */
    /* ints to the quantiser's.                                           */
    if (pIndices == NULL || iIndicesLength < iIndexBytes ||
        arrCrop == NULL || iFrameLength < iFrameBytes ||
        (bDelta && (arrSourceA == NULL || arrSourceB == NULL)))
    {   /* The indices, the crop or a needed previous-frame copy missing   */
        /* or short (the crop and the copies share one length here).       */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: the index buffer must be %d bytes or longer, and the crop and each previous-frame copy %d bytes",
            iIndexBytes, iFrameBytes);
        goto GIF_TryEncodeFramesInto_cleanup;
    }

    /* The three tables within pTables, end to end. */
    pTable = pTables;
    pQuantTables = pTables + (GIF_PALETTE_ENTRIES * GIF_RGB_STRIDE);
    pPending = pQuantTables + GIF_QUANT_TABLE_BYTES;

    /* The frames stacked into the caller's buffer, a picture record        */
    /* laid over it (its samples are that buffer, freed by nothing here),   */
    /* so the palette is chosen over every frame at once.                   */
    if (!GIF_TryStackFramesInto(frmIn, IMG_Bytes(pStack, iStackLength), &imgStack, sReason))
    {   /* The animation cannot be stacked. */
        goto GIF_TryEncodeFramesInto_cleanup;
    }

    /* Frame i's row is the i-th w x h part of the indices. */
    for (i = 0; i < iFrames; i++)
    {   /* One row pointer per iteration. */
        ppRows[i] = pIndices + ((size_t)i * (size_t)iPixels);
    }

    /* THE PALETTE IS CHOSEN OVER EVERY FRAME AT ONCE, exact first; the   */
    /* stacked indices are already the rows laid end to end.              */
    if (!GIF_TryBuildExactPaletteInto(&imgStack, iTableEntries, bReserve,
        IMG_Bytes(pTable, GIF_PALETTE_ENTRIES * GIF_RGB_STRIDE), IMG_Bytes(pIndices, iIndicesLength),
        GIF_Entries(pSeen, GIF_EXACT_SEEN_ENTRIES), &iColorCount, &bTooMany, sReason))
    {   /* The exact palette was refused. */
        if (!bTooMany)
        {   /* Not an overflow: the quantiser would not help. */
            goto GIF_TryEncodeFramesInto_cleanup;
        }

        /* One palette for the animation, every frame mapped into it. */
        if (!GIF_TryQuantiseFramesInto(frmIn, &imgStack, iTableEntries, bReserve,
            optUse->GIFOPT_bDither, IMG_Bytes(pTable, GIF_PALETTE_ENTRIES * GIF_RGB_STRIDE),
            ppRows, iFrames, iPixels, IMG_Bytes(pScratch, iScratchLength), IMG_Ints(pWork, iWorkLength),
            IMG_Bytes(pQuantTables, GIF_QUANT_TABLE_BYTES), IMG_Ints(pSearch, iSearchLength),
            sReason))
        {   /* The quantiser declined; it says why. */
            goto GIF_TryEncodeFramesInto_cleanup;
        }
    }

    /* The table's width in bits, floored at two. */
    iMinCodeSize = GIF_ENCODE_MIN_WIDTH;

    while ((1 << iMinCodeSize) < iTableEntries)
    {   /* One doubling per iteration. */
        iMinCodeSize = iMinCodeSize + 1;
    }

    if (optUse->GIFOPT_iLoopCount == GIFOPT_LOOP_FROM_FRAMES)
    {   /* The default: the animation speaks for itself. */
        iLoopCount = frmIn->FRM_iLoopCount;
    }
    else
    {   /* Any value in range is taken literally, zero included. */
        iLoopCount = optUse->GIFOPT_iLoopCount;
    }

    /* A writer over the window that never grows. */
    if (!BYTEW_OverBuffer(bwOut, IMG_Bytes(pOut + iOutOffset, iOutCapacity)))
    {   /* The window could not be bound. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: the output window could not be written");
        goto GIF_TryEncodeFramesInto_cleanup;
    }

    /* The writer is bound; the cleanup releases it from here on. */
    bWriterReady = TRUE;

    /* The signature, the screen and the global table. */
    if (!GIF_WriteScreenDescriptor(bwOut, iWidth, iHeight, iTableEntries, IMG_Bytes(pTable, iTableEntries * GIF_RGB_STRIDE)))
    {   /* The window filled, or the write was refused. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: native allocation, append or buffer operation failed");
        goto GIF_TryEncodeFramesInto_cleanup;
    }

    if (iLoopCount != 1)
    {   /* NO EXTENSION MEANS PLAY ONCE, so a count of one writes none. */
        if (!GIF_WriteLoopExtension(bwOut, iLoopCount))
        {   /* The window filled, or the write was refused. */
            Gif_SetReason(sReason, IMG_REASON_BYTES,
                "GIF: native allocation, append or buffer operation failed");
            goto GIF_TryEncodeFramesInto_cleanup;
        }
    }

    /* The frames in order.  A delta frame compares against the previous   */
    /* frame's indices as they were before that frame was rewritten, so    */
    /* each is copied first, alternating between the two source buffers.   */
    pPrev = NULL;

    for (i = 0; i < iFrames; i++)
    {   /* One frame per iteration, in order: a delta needs the last. */
        if ((i % 2) == 0)
        {   /* Even frames copy into the first source buffer. */
            pThis = arrSourceA;
        }
        else
        {   /* Odd frames into the second. */
            pThis = arrSourceB;
        }

        if (bDelta)
        {   /* Delta encoding: the copy the next frame compares against. */
            memmove(pThis, ppRows[i], (size_t)iPixels);
        }

        if (!GIF_TryWriteOneFrameInto(bwOut, frmIn, ppRows, iFrames, iPixels, IMG_Bytes(pPrev, iPixels), i,
            iWidth, iHeight, bDelta, bReserve, iMinCodeSize, IMG_Bytes(arrCrop, iFrameLength),
            IMG_Bytes(pPending, GIF_SUB_BLOCK_MAX), GIF_Entries(pDictionary, GIF_DICTIONARY_SLOTS),
            sReason))
        {   /* The frame writer refused; it says why. */
            goto GIF_TryEncodeFramesInto_cleanup;
        }

        if (bDelta)
        {   /* This frame's untouched copy is the next one's previous. */
            pPrev = pThis;
        }
    }

    /* The trailer closes the stream. */
    if (!BYTEW_WriteU8(bwOut, GIF_BLOCK_TRAILER))
    {   /* The window filled, or the write was refused. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: native allocation, append or buffer operation failed");
        goto GIF_TryEncodeFramesInto_cleanup;
    }

    /* A complete animation in the window. */
    *piWritten = BYTEW_Length(bwOut);
    bOk = TRUE;

    /* A refusal for want of room is told apart from every other. */
GIF_TryEncodeFramesInto_cleanup:
    if (bWriterReady && bwOut->BYTEW_bOverflow)
    {   /* The file did not fit the window: refused, naming the bound   */
        /* the sizes call gave, which always                            */
        /* suffices.  The writer is bound only after that call.         */
        *pbOverflow = TRUE;
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: the file does not fit the %d-byte output; %d bytes always suffice",
            iOutCapacity, iOutputBytes);
    }

    /* A fixed writer frees nothing; every buffer is the caller's. */
    BYTEW_Release(bwOut);

    /* TRUE when the whole file is in the window; FALSE with the reason,   */
    /* *pbOverflow set when the only want was room.                        */
    return(bOk);
}

/*----------------------------------------------------------------------------*/
/* GIF_TryEncodeFrames:                                                       */
/*                                                                            */
/* THE PUBLIC ENTRY POINT FOR ANIMATION.  Writes an FRM_strctFrameSet as      */
/* a multi-frame GIF.  Public surface, documented for callers outside the     */
/* library.                                                                   */
/*                                                                            */
/* THE FRAMES ARRIVE FULLY COMPOSITED and are written back as a               */
/* patch sequence, which is the inverse of what GIF_TryDecodeFrames           */
/* does.  A caller never sees the patch form in either direction.             */
/*                                                                            */
/* TWO ENCODINGS, CHOSEN BY ONE PROPERTY OF THE ANIMATION:                    */
/*                                                                            */
/*   DELTA, when no pixel ever goes opaque to transparent between             */
/*   consecutive frames.  Frame 0 covers the screen; every later              */
/*   frame is cropped to the rectangle that changed and marks                 */
/*   unchanged pixels with the transparent index, and every frame             */
/*   carries disposal 1 so the one before it stays on the canvas.             */
/*                                                                            */
/*   FULL CANVAS, otherwise.  Every frame covers the screen and               */
/*   carries disposal 2, which clears the canvas before the next one          */
/*   draws, so each frame's transparency stands on its own as this            */
/*   library's decoder clears it.  Quantisation can still approximate         */
/*   colors.                                                                  */
/*   GIF_CanDeltaEncode's header explains why the delta form cannot           */
/*   express a hole that OPENS.                                               */
/*                                                                            */
/* GIF_TRANSPARENCY_NONE FORCES THE SECOND FORM, because delta                */
/* encoding has nothing to mark unchanged pixels with.  That costs            */
/* coverage and usually size, not transparency; in either form a quantised    */
/* palette can still approximate colors, and the byte size depends on the     */
/* image.                                                                     */
/*                                                                            */
/* THE LOOP COUNT: THE OPTION IS READ LITERALLY, AND ONLY THE                 */
/* SENTINEL DEFERS TO THE FRAME SET.  Both FRM_strctFrameSet.                 */
/* FRM_iLoopCount and GIFOPT_strctEncodeOptions.GIFOPT_iLoopCount exist       */
/* and mean the number of plays.  The default is the frame set: a             */
/* round trip must not silently alter the count, because the decoder          */
/* puts it into FRM_iLoopCount and an encoder that ignored it would           */
/* turn "play 7 times" into "play forever" on every re-encode.                */
/* GIFOPT_LOOP_FROM_FRAMES carries "defer" explicitly, so 0 can mean          */
/* what it says.  Either way the count must fit the NETSCAPE extension's      */
/* two bytes, 0 to GIF_MAX_LOOP_COUNT; one past it is refused rather than     */
/* written.                                                                   */
/*                                                                            */
/* THE ALLOCATING FORM, kept for every existing caller:                       */
/* GIF_TryEncodeFramesSizes makes every refusal and gives the output bound    */
/* and the buffers, this makes them (the quantiser's scratch and the dither's */
/* ints only when Sizes says they are needed), GIF_TryEncodeFramesInto, the   */
/* one implementation, writes the file at the bound so it cannot overflow,    */
/* and the output is shrunk to the file.  The fixed tables and maps are made  */
/* on each call and the lookup stack is this call's own.                      */
/*                                                                            */
/* Arguments:                                                                 */
/*     frmIn       : The animation.  Not modified.  A null pointer is         */
/*                   refused, as GIF_TryEncodeFramesSizes refuses it.         */
/*     optIn       : Encode options, or null for the defaults.                */
/*     ppOut       : Receives the complete file, the caller's to free, or     */
/*                   null on failure.  A null pointer is refused, as for the  */
/*                   next.                                                    */
/*     piOutLength : Receives the file's length in bytes; 0 on failure.       */
/*     sReason     : Receives "" on success, or a short human-readable        */
/*                   cause.                                                   */
/*                                                                            */
/* Returns:                                                                   */
/*     int         : TRUE when ppOut holds a complete animated GIF.           */
/*----------------------------------------------------------------------------*/

int GIF_TryEncodeFrames(const FRM_strctFrameSet *frmIn, const GIFOPT_strctEncodeOptions *optIn,
    uint8_t **ppOut, int *piOutLength, char sReason[])
{
    int aiSearch[GIF_QUANT_SEARCH_INTS];
    uint8_t **ppRows;
    uint8_t *pStack;
    uint8_t *pIndices;
    uint8_t *pScratch;
    int *aiWork;
    uint8_t *pCrop;
    uint8_t *pSourceA;
    uint8_t *pSourceB;
    uint8_t *pTables;
    GIFD_strctEntry *pMaps;
    uint8_t *pOut;
    uint8_t *pShrunk;
    int iOutputBytes;
    int iStackBytes;
    int iIndexBytes;
    int iScratchBytes;
    int iWorkInts;
    int iFrameBytes;
    int iWritten;
    int bOverflow;

    /* The two output pointers checked first. */
    if (ppOut == NULL || piOutLength == NULL)
    {   /* Refused before any array is indexed. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF: invalid native argument or buffer extent");
        return(FALSE);
    }

    /* Fail closed: no file unless the last lines are reached, and   */
    /* nothing made yet.                                             */
    (*ppOut) = NULL;
    *piOutLength = 0;
    ppRows = NULL;
    pStack = NULL;
    pIndices = NULL;
    pScratch = NULL;
    aiWork = NULL;
    pCrop = NULL;
    pSourceA = NULL;
    pSourceB = NULL;
    pTables = NULL;
    pMaps = NULL;
    pOut = NULL;

    /* Every refusal the frames encode makes, and what it needs. */
    if (!GIF_TryEncodeFramesSizes(frmIn, optIn, &iOutputBytes, &iStackBytes, &iIndexBytes,
                                  &iScratchBytes, &iWorkInts, &iFrameBytes, sReason))
    {   /* The set is refused; the reason stands. */
        return(FALSE);
    }

    /* The buffers the sizes name; the quantiser's only when it runs.   */
    /* THEY ARE MADE IN A FIXED ORDER, EACH REFUSED IN ITS OWN WORDS:   */
    /* the stack first, in the image allocator's words with the         */
    /* encoder's prefix.                                                */
    pStack = Gif_Allocate(iStackBytes, sizeof(*pStack));

    if (pStack == NULL)
    {   /* The image allocator's words for the stacked picture. */
        Gif_SetReason(sReason, IMG_REASON_BYTES,
            "GIF encode: image needs %d samples, more memory than is available", iStackBytes);
        goto GIF_TryEncodeFrames_error_cleanup;
    }

    /* The indices next: a byte for each pixel of every frame. */
    pIndices = Gif_Allocate(iIndexBytes, sizeof(*pIndices));

    if (pIndices == NULL)
    {   /* The indexing words, the animation named. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: no memory to index %d frames of %dx%d",
            frmIn->FRM_iFrameCount, frmIn->FRM_ppFrames[0]->IMG_iWidth, frmIn->FRM_ppFrames[0]->IMG_iHeight);
        goto GIF_TryEncodeFrames_error_cleanup;
    }

    /* The fixed tables, the two maps and the frame-row pointer list:   */
    /* made per call here, so refused here, in words of their own.      */
    pTables = Gif_Allocate(GIF_ENCODE_TABLE_BYTES, sizeof(*pTables));
    pMaps = Gif_Allocate(GIF_ENCODE_MAP_ENTRIES, sizeof(*pMaps));

    if (pTables == NULL || pMaps == NULL)
    {   /* The exact palette's table and seen-map, and the dictionary. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: not enough memory for an exact palette");
        goto GIF_TryEncodeFrames_error_cleanup;
    }

    ppRows = Gif_Allocate(frmIn->FRM_iFrameCount, sizeof(*ppRows));

    if (ppRows == NULL)
    {   /* The slicer's words for the per-frame row list. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: not enough memory for per-frame indices");
        goto GIF_TryEncodeFrames_error_cleanup;
    }

    if (iScratchBytes > 0)
    {   /* Colors past the table: the quantiser's scratch over the stack. */
        pScratch = Gif_Allocate(iScratchBytes, sizeof(*pScratch));

        if (pScratch == NULL)
        {   /* The quantiser's words, the stacked pixels counted. */
            Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: no memory for a %d-pixel quantiser scratch copy",
                iScratchBytes / GIF_CHANNELS);
            goto GIF_TryEncodeFrames_error_cleanup;
        }
    }

    if (iWorkInts > 0)
    {   /* Dithering: one frame's working ints, reused per frame. */
        aiWork = Gif_Allocate(iWorkInts, sizeof(*aiWork));

        if (aiWork == NULL)
        {   /* The frames' mapping words. */
            Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: no memory to map %d frames of %d pixels to their palette",
                frmIn->FRM_iFrameCount, iFrameBytes);
            goto GIF_TryEncodeFrames_error_cleanup;
        }
    }

    /* The crop, the two previous-frame copies and the output at its   */
    /* bound, in one refusal: the file's words.                        */
    pCrop = Gif_Allocate(iFrameBytes, sizeof(*pCrop));
    pSourceA = Gif_Allocate(iFrameBytes, sizeof(*pSourceA));
    pSourceB = Gif_Allocate(iFrameBytes, sizeof(*pSourceB));
    pOut = Gif_Allocate(iOutputBytes, sizeof(*pOut));

    if (pCrop == NULL || pSourceA == NULL || pSourceB == NULL || pOut == NULL)
    {   /* No memory for the file's buffers, the animation named. */
        Gif_SetReason(sReason, IMG_REASON_BYTES, "GIF encode: no memory for the file of %d frames of %dx%d",
            frmIn->FRM_iFrameCount, frmIn->FRM_ppFrames[0]->IMG_iWidth, frmIn->FRM_ppFrames[0]->IMG_iHeight);
        goto GIF_TryEncodeFrames_error_cleanup;
    }

    /* The one implementation, into those buffers and an output at its   */
    /* bound, so it cannot overflow.                                     */
    if (!GIF_TryEncodeFramesInto(frmIn, optIn, IMG_Bytes(pStack, iStackBytes), IMG_Bytes(pIndices, iIndexBytes),
                                 ppRows, frmIn->FRM_iFrameCount, IMG_Bytes(pScratch, iScratchBytes),
                                 IMG_Ints(aiWork, iWorkInts), pCrop, pSourceA, pSourceB, iFrameBytes,
                                 IMG_Bytes(pTables, GIF_ENCODE_TABLE_BYTES), GIF_Entries(pMaps, GIF_EXACT_SEEN_ENTRIES), GIF_Entries(pMaps + GIF_EXACT_SEEN_ENTRIES, GIF_DICTIONARY_SLOTS),
                                 IMG_Ints(aiSearch, GIF_QUANT_SEARCH_INTS), IMG_Bytes(pOut, iOutputBytes), 0, iOutputBytes,
                                 &iWritten, &bOverflow, sReason))
    {   /* Refused; its reason stands. */
        goto GIF_TryEncodeFrames_error_cleanup;
    }

    /* The output shrunk to the file; a failed shrink keeps the bound's   */
    /* block, which is still the file.                                    */
    pShrunk = realloc(pOut, (size_t)iWritten);

    if (pShrunk != NULL)
    {   /* The shrunk block replaces the bound. */
        pOut = pShrunk;
    }

    /* The scratch has done its work; the file is handed over. */
    (*ppOut) = pOut;
    *piOutLength = iWritten;
    pOut = NULL;

    /* Everything but a file handed to the caller is freed, on either path. */
GIF_TryEncodeFrames_error_cleanup:
    free(ppRows);
    free(pStack);
    free(pIndices);
    free(pScratch);
    free(aiWork);
    free(pCrop);
    free(pSourceA);
    free(pSourceB);
    free(pTables);
    free(pMaps);
    free(pOut);

    /* TRUE exactly when a file was handed to the caller. */
    return((*ppOut) != NULL);
}

/*----------------------------------------------------------------------------*/
/* GIFS_Init:                                                                 */
/*                                                                            */
/* Clears a state record before its first use: every pointer null, every      */
/* length and flag zero, so it owns nothing.  A record that still owns        */
/* buffers is released first -- this frees nothing.                           */
/*                                                                            */
/* Arguments:                                                                 */
/*     state : The record to clear; null is accepted and does nothing.        */
/*                                                                            */
/* Returns:                                                                   */
/*     void  : The record is all zeros.                                       */
/*----------------------------------------------------------------------------*/
void GIFS_Init(GIFS_strctDecodeState *state)
{
    /* Nothing the record held is read: it is cleared whatever it was. */
    if (state != NULL)
    {   /* A record given: every field to zero. */
        memset(state, 0, sizeof(*state));
    }
}

/*----------------------------------------------------------------------------*/
/* GIFS_Release:                                                              */
/*                                                                            */
/* Frees every vector the state made (its own flag TRUE) and clears the       */
/* record; a vector the caller supplied (its flag FALSE) stays the caller's.  */
/* GIFS_pColorTable is not freed separately: it points at one of the two      */
/* palettes.  The record itself is the caller's, cleared but never freed, so  */
/* a second release is harmless.                                              */
/*                                                                            */
/* Arguments:                                                                 */
/*     state : The record; null, cleared or already released is accepted.     */
/*                                                                            */
/* Returns:                                                                   */
/*     void  : The record is all zeros, its owned vectors freed.              */
/*----------------------------------------------------------------------------*/
void GIFS_Release(GIFS_strctDecodeState *state)
{
    /* A null record owns nothing. */
    if (state == NULL)
    {   /* No record: nothing to free, so a shared cleanup can always call this. */
        return;
    }

    /* The canvas, freed only when the record made it. */
    if (state->GIFS_bOwnOut)
    {   /* The record owns it: freed here. */
        free(state->GIFS_pOut);
    }

    /* The drawn-pixel history, freed only when the record made it. */
    if (state->GIFS_bOwnHistory)
    {   /* The record owns it: freed here. */
        free(state->GIFS_pHistory);
    }

    /* The global color table, freed only when the record made it. */
    if (state->GIFS_bOwnGlobalPalette)
    {   /* The record owns it: freed here. */
        free(state->GIFS_pGlobalPalette);
    }

    /* The local color table, freed only when the record made it. */
    if (state->GIFS_bOwnLocalPalette)
    {   /* The record owns it: freed here. */
        free(state->GIFS_pLocalPalette);
    }

    /* The disposal-3 restore copy, freed only when the record made it. */
    if (state->GIFS_bOwnRestore)
    {   /* The record owns it: freed here. */
        free(state->GIFS_pRestore);
    }

    /* The LZW prefix table, freed only when the record made it. */
    if (state->GIFS_bOwnCodePrefix)
    {   /* The record owns it: freed here. */
        free(state->GIFS_piCodePrefix);
    }

    /* The LZW first-byte table, freed only when the record made it. */
    if (state->GIFS_bOwnCodeFirst)
    {   /* The record owns it: freed here. */
        free(state->GIFS_pCodeFirst);
    }

    /* The LZW suffix table, freed only when the record made it. */
    if (state->GIFS_bOwnCodeSuffix)
    {   /* The record owns it: freed here. */
        free(state->GIFS_pCodeSuffix);
    }

    /* The LZW emit stack, freed only when the record made it. */
    if (state->GIFS_bOwnEmitStack)
    {   /* The record owns it: freed here. */
        free(state->GIFS_pEmitStack);
    }

    /* Every pointer and flag cleared together, so a second release frees   */
    /* nothing.                                                             */
    memset(state, 0, sizeof(*state));
}

/*----------------------------------------------------------------------------*/
/* GIFE_Init:                                                                 */
/*                                                                            */
/* Clears a state record before its first use: every pointer null, every      */
/* length and flag zero, so it owns nothing.  A record that still owns        */
/* buffers is released first -- this frees nothing.                           */
/*                                                                            */
/* Arguments:                                                                 */
/*     state : The record to clear; null is accepted and does nothing.        */
/*                                                                            */
/* Returns:                                                                   */
/*     void  : The record is all zeros.                                       */
/*----------------------------------------------------------------------------*/
void GIFE_Init(GIFE_strctEncodeState *state)
{
    /* Nothing the record held is read: it is cleared whatever it was. */
    if (state != NULL)
    {   /* A record given: every field to zero. */
        memset(state, 0, sizeof(*state));
    }
}

/*----------------------------------------------------------------------------*/
/* GIFE_Release:                                                              */
/*                                                                            */
/* Frees the pending sub-block and the dictionary when the state made them    */
/* and clears the record; a buffer the caller supplied, and the writer, stay  */
/* the caller's.  The record itself is the caller's, cleared but never        */
/* freed, so a second release is harmless.                                    */
/*                                                                            */
/* Arguments:                                                                 */
/*     state : The record; null, cleared or already released is accepted.     */
/*                                                                            */
/* Returns:                                                                   */
/*     void  : The record is all zeros, its owned buffers freed.              */
/*----------------------------------------------------------------------------*/
void GIFE_Release(GIFE_strctEncodeState *state)
{
    /* A null record owns nothing. */
    if (state == NULL)
    {   /* No record: nothing to free, so a shared cleanup can always call this. */
        return;
    }

    /* The pending sub-block, freed only when the record made it. */
    if (state->GIFE_bOwnPending)
    {   /* The record owns it: freed here. */
        free(state->GIFE_pPending);
    }

    /* The dictionary, likewise; the byte writer is the caller's and is   */
    /* never freed here.                                                  */
    if (state->GIFE_bOwnStrings)
    {   /* The record made the dictionary: freed here. */
        free(state->GIFE_pStrings);
    }

    /* Every pointer and flag cleared together, so a second release frees   */
    /* nothing.                                                             */
    memset(state, 0, sizeof(*state));
}

/*-----------------------------------------------------------------------------*/
/* GIFQ_Init:                                                                  */
/*                                                                             */
/* Clears a palette record before its first use: every pointer null, every     */
/* length and flag zero, so it owns nothing.  A record that still owns         */
/* vectors is released first -- this frees nothing.                            */
/*                                                                             */
/* Arguments:                                                                  */
/*     pal  : The record to clear; null is accepted and does nothing.          */
/*                                                                             */
/* Returns:                                                                    */
/*     void : The record is all zeros.                                         */
/*-----------------------------------------------------------------------------*/
void GIFQ_Init(GIFQ_strctQuantPalette *pal)
{
    /* Nothing the record held is read: it is cleared whatever it was. */
    if (pal != NULL)
    {   /* A record given: every field to zero. */
        memset(pal, 0, sizeof(*pal));
    }
}

/*----------------------------------------------------------------------------*/
/* GIFQ_Release:                                                              */
/*                                                                            */
/* Frees every vector the palette made (its own flag TRUE) and clears the     */
/* record; a vector the caller supplied stays the caller's.  The record       */
/* itself is freed only when GIFQ_bOwnRecord says it was made by the library  */
/* (the allocating builder's); a caller's record is cleared and kept.         */
/* Either way the caller's pointer is set to null, so a second release is     */
/* harmless.                                                                  */
/*                                                                            */
/* Arguments:                                                                 */
/*     ppPal : Where the caller holds the palette; null, or holding null, is  */
/*             accepted.  Set to null.                                        */
/*                                                                            */
/* Returns:                                                                   */
/*     void  : The palette's owned vectors are freed and *ppPal is null.      */
/*----------------------------------------------------------------------------*/
void GIFQ_Release(GIFQ_strctQuantPalette **ppPal)
{
    GIFQ_strctQuantPalette *pal;
    int bOwnRecord;

    /* No pointer, or one already null: a failed build or a second release. */
    if (ppPal == NULL || *ppPal == NULL)
    {   /* No palette held there: nothing to free. */
        return;
    }

    /* Whether the library made the record, read before its fields are   */
    /* cleared below.                                                    */
    pal = *ppPal;
    bOwnRecord = pal->GIFQ_bOwnRecord;

    /* The red table, freed only when the record made it. */
    if (pal->GIFQ_bOwnRed)
    {   /* The record owns it: freed here. */
        free(pal->GIFQ_pRed);
    }

    /* The green table, likewise. */
    if (pal->GIFQ_bOwnGreen)
    {   /* The record owns it: freed here. */
        free(pal->GIFQ_pGreen);
    }

    /* The blue table, likewise. */
    if (pal->GIFQ_bOwnBlue)
    {   /* The record owns it: freed here. */
        free(pal->GIFQ_pBlue);
    }

    /* The tree's split axes, likewise. */
    if (pal->GIFQ_bOwnSplitElt)
    {   /* The record owns it: freed here. */
        free(pal->GIFQ_pSplitElt);
    }

    /* The tree's split values, likewise. */
    if (pal->GIFQ_bOwnSplitValue)
    {   /* The record owns it: freed here. */
        free(pal->GIFQ_pSplitValue);
    }

    /* The lookup's node stack, likewise. */
    if (pal->GIFQ_bOwnSearchNode)
    {   /* The record owns it: freed here. */
        free(pal->GIFQ_piSearchNode);
    }

    /* The lookup's distance stack, likewise. */
    if (pal->GIFQ_bOwnSearchDist)
    {   /* The record owns it: freed here. */
        free(pal->GIFQ_piSearchDist);
    }

    /* Every pointer and flag cleared together, so a second release frees   */
    /* nothing.                                                             */
    memset(pal, 0, sizeof(*pal));

    if (bOwnRecord)
    {   /* A record the allocating builder made: the record itself freed too. */
        free(pal);
    }

    /* A caller's record is only cleared; either way the caller's pointer   */
    /* is left null.                                                        */
    *ppPal = NULL;
}

/*-------------------------------------------------------------------------------*/
/* Gif_Allocate:                                                                 */
/*                                                                               */
/* Allocates zero-filled storage for iCount elements, the byte size checked so   */
/* the multiplication cannot wrap.  A count of zero still allocates (one         */
/* element's bytes), so an empty array is a real pointer the caller frees like   */
/* any other, with nothing in it to read.                                        */
/*                                                                               */
/* Arguments:                                                                    */
/*     iCount       : Elements wanted, zero or more; a negative count is         */
/*                    refused.                                                   */
/*     uElementSize : Bytes per element; zero is refused.                        */
/*                                                                               */
/* Returns:                                                                      */
/*     void *       : The storage, the caller's to free; null when refused or    */
/*                    memory runs out.                                           */
/*-------------------------------------------------------------------------------*/
static void *Gif_Allocate(int iCount, size_t uElementSize)
{
    size_t uCount;

    /* The count checked in elements, before calloc multiplies it into bytes. */
    if (iCount < 0 || uElementSize == 0 ||
        (size_t)iCount > SIZE_MAX / uElementSize)
    {   /* A negative count, a zero size, or a byte size that would wrap. */
        return(NULL);
    }

    /* An empty array still gets a real block, one element long. */
    uCount = (size_t)iCount;

    if (uCount == 0)
    {   /* Zero elements: one allocated, none of it part of the array. */
        uCount = 1;
    }

    /* Zero-filled; the caller frees it and keeps its own count of it. */
    return(calloc(uCount, uElementSize));
}

/*-------------------------------------------------------------------------------*/
/* Gif_AllocateByteVector:                                                       */
/*                                                                               */
/* Attaches a new zero-filled byte vector to a record, marking it the record's   */
/* to free -- or, when the caller has already attached one of its own (its own   */
/* flag FALSE), keeps that one if it holds the count, cleared over it as a new   */
/* one would be.  That is how a buffer form hands the decode its own storage     */
/* with nothing allocated.  A refusal changes nothing.                           */
/*                                                                               */
/* Arguments:                                                                    */
/*     ppData       : Null, to receive a new vector, or holding the caller's     */
/*                    own to keep.  A null pointer, or one holding a vector the  */
/*                    record made, is refused.                                   */
/*     piLength     : Receives the vector's length in elements; on entry, the    */
/*                    caller's vector's length.                                  */
/*     pbOwn        : Receives TRUE for a new vector; FALSE on entry marks the   */
/*                    caller's own.                                              */
/*     iCount       : Elements wanted.                                           */
/*     uElementSize : The element size, which must be this vector's.             */
/*                                                                               */
/* Returns:                                                                      */
/*     int          : TRUE when a vector is attached; FALSE when refused, out of */
/*                    memory, or the caller's is shorter than iCount.            */
/*-------------------------------------------------------------------------------*/
static int Gif_AllocateByteVector(uint8_t **ppData, int *piLength,
    int *pbOwn, int iCount, size_t uElementSize)
{
    uint8_t *pData;

    if (ppData != NULL && piLength != NULL && pbOwn != NULL && *ppData != NULL &&
        !(*pbOwn) && uElementSize == sizeof(**ppData))
    {   /* The caller's vector: kept when it holds the count, its extent then   */
        /* the count, so every walk stays inside what the decode needs.         */
        if (iCount < 0 || *piLength < iCount)
        {   /* Shorter than the decode needs: refused, nothing changed. */
            return(FALSE);
        }

        /* Cleared over the count, as calloc clears a fresh one. */
        memset(*ppData, 0, (size_t)iCount * uElementSize);
        *piLength = iCount;

        /* The caller's vector, still the caller's. */
        return(TRUE);
    }

    /* The pointers present, the slot empty, and the size this vector's --   */
    /* the typed slot is why each element type has its own function.         */
    if (ppData == NULL || piLength == NULL || pbOwn == NULL ||
        *ppData != NULL || uElementSize != sizeof(**ppData))
    {   /* A missing pointer, a slot already holding a vector, or a wrong   */
        /* size: refused, nothing changed.                                  */
        return(FALSE);
    }

    /* The vector, attached only once it exists. */
    pData = Gif_Allocate(iCount, uElementSize);

    if (pData == NULL)
    {   /* Out of memory: the record is untouched. */
        return(FALSE);
    }

    /* The pointer, its length and the record's ownership, set together. */
    *ppData = pData;
    *piLength = iCount;
    *pbOwn = TRUE;

    /* The record now owns the zero-filled vector. */
    return(TRUE);
}

/*-------------------------------------------------------------------------------*/
/* Gif_AllocateIntVector:                                                        */
/*                                                                               */
/* Attaches a new zero-filled int vector to a record, marking it the record's    */
/* to free.  Unlike the byte and short forms it keeps no vector of the           */
/* caller's: its one user, the palette's search stack, is made only when none    */
/* is attached.  A refusal changes nothing.                                      */
/*                                                                               */
/* Arguments:                                                                    */
/*     ppData       : Null, to receive the vector.  A null pointer, or one       */
/*                    already holding a vector, is refused.                      */
/*     piLength     : Receives the vector's length in elements.                  */
/*     pbOwn        : Receives TRUE.                                             */
/*     iCount       : Elements wanted.                                           */
/*     uElementSize : The element size, which must be an int's.                  */
/*                                                                               */
/* Returns:                                                                      */
/*     int          : TRUE when the vector is attached; FALSE when refused or    */
/*                    out of memory.                                             */
/*-------------------------------------------------------------------------------*/
static int Gif_AllocateIntVector(int **ppData, int *piLength,
    int *pbOwn, int iCount, size_t uElementSize)
{
    int *pData;

    /* The pointers present, the slot empty, and the size this vector's --   */
    /* the typed slot is why each element type has its own function.         */
    if (ppData == NULL || piLength == NULL || pbOwn == NULL ||
        *ppData != NULL || uElementSize != sizeof(**ppData))
    {   /* A missing pointer, a slot already holding a vector, or a wrong   */
        /* size: refused, nothing changed.                                  */
        return(FALSE);
    }

    /* The vector, attached only once it exists. */
    pData = Gif_Allocate(iCount, uElementSize);

    if (pData == NULL)
    {   /* Out of memory: the record is untouched. */
        return(FALSE);
    }

    /* The pointer, its length and the record's ownership, set together. */
    *ppData = pData;
    *piLength = iCount;
    *pbOwn = TRUE;

    /* The record now owns the zero-filled vector. */
    return(TRUE);
}

/*-------------------------------------------------------------------------------*/
/* Gif_AllocateShortVector:                                                      */
/*                                                                               */
/* Attaches a new zero-filled int16_t vector to a record, marking it the         */
/* record's to free -- or keeps one the caller attached itself (its own flag     */
/* FALSE) that holds the count, cleared over it, exactly as                      */
/* Gif_AllocateByteVector does.  A refusal changes nothing.                      */
/*                                                                               */
/* Arguments:                                                                    */
/*     ppData       : Null, to receive a new vector, or holding the caller's     */
/*                    own to keep.  A null pointer, or one holding a vector the  */
/*                    record made, is refused.                                   */
/*     piLength     : Receives the vector's length in elements; on entry, the    */
/*                    caller's vector's length.                                  */
/*     pbOwn        : Receives TRUE for a new vector; FALSE on entry marks the   */
/*                    caller's own.                                              */
/*     iCount       : Elements wanted.                                           */
/*     uElementSize : The element size, which must be this vector's.             */
/*                                                                               */
/* Returns:                                                                      */
/*     int          : TRUE when a vector is attached; FALSE when refused, out of */
/*                    memory, or the caller's is shorter than iCount.            */
/*-------------------------------------------------------------------------------*/
static int Gif_AllocateShortVector(int16_t **ppData, int *piLength,
    int *pbOwn, int iCount, size_t uElementSize)
{
    int16_t *pData;

    if (ppData != NULL && piLength != NULL && pbOwn != NULL && *ppData != NULL &&
        !(*pbOwn) && uElementSize == sizeof(**ppData))
    {   /* The caller's vector: kept when it holds the count, its extent then   */
        /* the count, so every walk stays inside what the decode needs.         */
        if (iCount < 0 || *piLength < iCount)
        {   /* Shorter than the decode needs: refused, nothing changed. */
            return(FALSE);
        }

        /* Cleared over the count, as calloc clears a fresh one. */
        memset(*ppData, 0, (size_t)iCount * uElementSize);
        *piLength = iCount;

        /* The caller's vector, still the caller's. */
        return(TRUE);
    }

    /* The pointers present, the slot empty, and the size this vector's --   */
    /* the typed slot is why each element type has its own function.         */
    if (ppData == NULL || piLength == NULL || pbOwn == NULL ||
        *ppData != NULL || uElementSize != sizeof(**ppData))
    {   /* A missing pointer, a slot already holding a vector, or a wrong   */
        /* size: refused, nothing changed.                                  */
        return(FALSE);
    }

    /* The vector, attached only once it exists. */
    pData = Gif_Allocate(iCount, uElementSize);

    if (pData == NULL)
    {   /* Out of memory: the record is untouched. */
        return(FALSE);
    }

    /* The pointer, its length and the record's ownership, set together. */
    *ppData = pData;
    *piLength = iCount;
    *pbOwn = TRUE;

    /* The record now owns the zero-filled vector. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Gif_ValidPalette:                                                          */
/*                                                                            */
/* Whether a palette record can be walked: an entry count that is a power of  */
/* two from 2 to 256, a first entry of 0 or 1, and its five tables present    */
/* and each as long as the entry count.  A caller's record may not be.        */
/*                                                                            */
/* Arguments:                                                                 */
/*     pal : The palette to check; not changed.                               */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when every table holds the entries, FALSE otherwise.        */
/*----------------------------------------------------------------------------*/
static int Gif_ValidPalette(const GIFQ_strctQuantPalette *pal)
{
    /* The split and search share one heap-indexed tree over the declared entries. */
    if (pal == NULL || pal->GIFQ_iEntries < GIF_PALETTE_MINIMUM ||
        pal->GIFQ_iEntries > GIF_PALETTE_ENTRIES ||
        (pal->GIFQ_iEntries & (pal->GIFQ_iEntries - 1)) != 0 ||
        pal->GIFQ_iFirstEntry < 0 || pal->GIFQ_iFirstEntry > 1 ||
        pal->GIFQ_pRed == NULL || pal->GIFQ_pGreen == NULL ||
        pal->GIFQ_pBlue == NULL || pal->GIFQ_pSplitElt == NULL ||
        pal->GIFQ_pSplitValue == NULL ||
        pal->GIFQ_iRedLength < pal->GIFQ_iEntries ||
        pal->GIFQ_iGreenLength < pal->GIFQ_iEntries ||
        pal->GIFQ_iBlueLength < pal->GIFQ_iEntries ||
        pal->GIFQ_iSplitEltLength < pal->GIFQ_iEntries ||
        pal->GIFQ_iSplitValueLength < pal->GIFQ_iEntries)
    {   /* A count or first entry out of range, or a table missing or short:   */
        /* not walkable, and nothing in the record is changed.                 */
        return(FALSE);
    }

    /* The lookup stack is checked separately because it is allocated lazily. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Gif_ReleaseIndices:                                                        */
/*                                                                            */
/* Frees a list of frame index rows -- every row, then the list -- and sets   */
/* the caller's pointer to null.  A row not yet made must be null, which is   */
/* what lets a build that failed part way share this cleanup.                 */
/*                                                                            */
/* Arguments:                                                                 */
/*     pppRows : Where the caller holds the list; null, or holding null, is   */
/*               accepted.  Set to null.                                      */
/*     iFrames : How many row slots the list has.                             */
/*                                                                            */
/* Returns:                                                                   */
/*     void    : Every row and the list are freed, and *pppRows is null.      */
/*----------------------------------------------------------------------------*/
static void Gif_ReleaseIndices(uint8_t ***pppRows, int iFrames)
{
    int i;

    /* No pointer, or no list held there: nothing to free. */
    if (pppRows == NULL || *pppRows == NULL)
    {   /* Safe for a failed allocation or a second release. */
        return;
    }

    /* Every row freed; a null one (not yet made when a build failed part   */
    /* way) frees nothing, so the same cleanup serves a whole list too.     */
    for (i = 0; i < iFrames; i++)
    {   /* One frame's row, made on its own, per iteration. */
        free((*pppRows)[i]);
    }

    /* The list itself, then the caller's pointer left null. */
    free(*pppRows);
    *pppRows = NULL;
}

/*----------------------------------------------------------------------------*/
/* Gif_Signed32:                                                              */
/*                                                                            */
/* The signed value of 32 bits of wrapping arithmetic -- what two's           */
/* complement gives when it wraps -- found without the conversion of an       */
/* out-of-range unsigned value to int, which C leaves to the implementation.  */
/*                                                                            */
/* Arguments:                                                                 */
/*     uValue : The low 32 bits of the result.                                */
/*                                                                            */
/* Returns:                                                                   */
/*     int    : The same 32 bits read as a two's-complement signed value.     */
/*----------------------------------------------------------------------------*/
static int Gif_Signed32(uint32_t uValue)
{
    /* Both casts stay in the representable positive range. */
    if (uValue <= INT32_MAX)
    {   /* Nonnegative values have the same representation and value. */
        return((int)uValue);
    }

    /* Subtracting from -1 also represents INT32_MIN without overflowing. */
    return(-1 - (int)(UINT32_MAX - uValue));
}

/*----------------------------------------------------------------------------*/
/* Gif_ArithmeticShift32:                                                     */
/*                                                                            */
/* A right shift that copies the sign bit in from the top (an arithmetic      */
/* shift), on either C target: C leaves a negative value's right shift to the */
/* implementation, so it is built from an unsigned shift and an explicit      */
/* fill.                                                                      */
/*                                                                            */
/* Arguments:                                                                 */
/*     iValue : The value to shift.                                           */
/*     iCount : The shift count; only its low five bits are used.             */
/*                                                                            */
/* Returns:                                                                   */
/*     int    : The shifted value, its sign kept.                             */
/*----------------------------------------------------------------------------*/
static int Gif_ArithmeticShift32(int iValue, int iCount)
{
    uint32_t uValue;
    unsigned int uCount;

    /* The count's low five bits; a zero count is                */
    /* answered first, since the fill below would shift by 32.   */
    uCount = (unsigned int)iCount & 31u;

    if (uCount == 0)
    {   /* A zero shift is the original signed value. */
        return(iValue);
    }

    /* Logical shift first, followed by an explicit high-bit fill if negative. */
    uValue = (uint32_t)iValue >> uCount;

    if (iValue < 0)
    {   /* No implementation-defined signed right shift is required. */
        uValue |= UINT32_MAX << (32u - uCount);
    }

    /* Reconstruct the signed result from its exact low 32 bits. */
    return(Gif_Signed32(uValue));
}

/*-----------------------------------------------------------------------------*/
/* Gif_SetReason:                                                              */
/*                                                                             */
/* Formats the reason text into the caller's reason buffer, cut to fit and     */
/* always terminated, allocating nothing.  A null buffer is allowed: the       */
/* answer travels in the return value, and the reason is only for a log line.  */
/*                                                                             */
/* Arguments:                                                                  */
/*     sReason         : The reason buffer, or null.                           */
/*     iReasonCapacity : Its size in bytes, the terminator included.           */
/*     sFormat         : A printf-style format, then its values.               */
/*                                                                             */
/* Returns:                                                                    */
/*     void            : The text is in the buffer, or nothing when there is   */
/*                       none.                                                 */
/*-----------------------------------------------------------------------------*/
static void Gif_SetReason(char sReason[], int iReasonCapacity,
    const char *sFormat, ...)
{
    va_list args;

    /* Status remains authoritative when diagnostic storage is absent. */
    if (sReason == NULL || iReasonCapacity <= 0)
    {   /* No storage may be touched. */
        return;
    }

    /* The bounded formatter retains a terminator even when text is truncated. */
    va_start(args, sFormat);
    vsnprintf(sReason, (size_t)iReasonCapacity, sFormat, args);
    va_end(args);
    sReason[iReasonCapacity - 1] = '\0';
}

/*-------------------------------------------------------------------------------*/
/* Gif_PrefixReason:                                                             */
/*                                                                               */
/* Puts a prefix in front of the reason text already in the buffer -- the        */
/* callee's reason, told where it came from -- keeping as much of both as fits.  */
/*                                                                               */
/* Arguments:                                                                    */
/*     sReason         : The reason buffer, holding terminated text; or null.    */
/*     iReasonCapacity : Its size in bytes, the terminator included.             */
/*     sFormat         : The prefix's printf-style format, then its values (at   */
/*                       most two ints, which the local prefix buffer is sized   */
/*                       for).                                                   */
/*                                                                               */
/* Returns:                                                                      */
/*     void            : The prefix, then as much of the old text as fits.       */
/*-------------------------------------------------------------------------------*/
static void Gif_PrefixReason(char sReason[], int iReasonCapacity,
    const char *sFormat, ...)
{
    char sPrefix[sizeof(int) * CHAR_BIT * 2 + 32];
    size_t uPrefix;
    size_t uDetail;
    size_t uCapacity;
    va_list args;

    /* Error reporting must work even when a caller omitted diagnostic storage. */
    if (sReason == NULL || iReasonCapacity <= 0)
    {   /* The failure status travels separately. */
        return;
    }

    /* Fixed context plus two worst-case integers fits this derived local buffer. */
    va_start(args, sFormat);
    vsnprintf(sPrefix, sizeof(sPrefix), sFormat, args);
    va_end(args);
    sPrefix[sizeof(sPrefix) - 1] = '\0';
    uPrefix = strlen(sPrefix);
    uCapacity = (size_t)iReasonCapacity - 1;

    if (uPrefix > uCapacity)
    {   /* A small output buffer can hold only the start of the context. */
        uPrefix = uCapacity;
    }

    /* Move overlapping detail first, preserving only what follows the prefix. */
    uDetail = strlen(sReason);

    if (uDetail > uCapacity - uPrefix)
    {   /* Reserve the terminator before shifting the existing diagnostic. */
        uDetail = uCapacity - uPrefix;
    }

    /* memmove preserves the original diagnostic while its start shifts right. */
    memmove(sReason + uPrefix, sReason, uDetail);
    memcpy(sReason, sPrefix, uPrefix);
    sReason[uPrefix + uDetail] = '\0';
}
