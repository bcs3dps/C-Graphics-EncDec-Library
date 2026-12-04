/*-----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                            */
/* Copyright (c) 2026 B. C. Services                                           */
/*                                                                             */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for   */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.         */
/*-----------------------------------------------------------------------------*/
/* GifCodec.h -- GIF decode and encode, stills and animations: the codec's     */
/* constants, records and prototypes.                                          */

/* The guard lets a translation unit include this header more than once safely. */
#ifndef GIF_GIFCODEC_H
#define GIF_GIFCODEC_H

/* The fixed-width types (uint8_t, int16_t, UINT8_MAX); the byte reader the   */
/* parse functions take; the byte writer the encode helpers append to; the    */
/* picture record and the memory buffers; and the frame set.                  */
#include <stdint.h>
#include "../Core/ByteReader.h"
#include "../Core/ByteWriter.h"
#include "../Core/ImageBuffer.h"
#include "../Core/ImageFrameSet.h"

/*----------------------------------------------------------------------------*/
/* Block introducers, from the GIF89a specification.  Every one of            */
/* these is the FIRST byte of a block, read where a block is expected.        */
/*----------------------------------------------------------------------------*/

#define GIF_BLOCK_IMAGE (0x2C)      // image descriptor: a frame's geometry, flags, optional local table and LZW raster
#define GIF_BLOCK_EXTENSION (0x21)  // extension introducer; the next byte names which extension
#define GIF_BLOCK_TRAILER (0x3B)    // end of the GIF stream; nothing follows

/*----------------------------------------------------------------------------*/
/* Extension labels, the byte after GIF_BLOCK_EXTENSION.  A Graphic Control   */
/* Extension governs the graphic block that follows it, a Plain Text block    */
/* included.  This decoder skips comments and plain text, and reads the loop  */
/* count from the NETSCAPE2.0 application extension.                          */
/*----------------------------------------------------------------------------*/

#define GIF_EXT_GRAPHIC_CONTROL (0xF9)  // disposal method, transparent index and delay
#define GIF_EXT_COMMENT (0xFE)          // human-readable text; skipped
#define GIF_EXT_PLAIN_TEXT (0x01)       // an obsolete text-rendering block; skipped
#define GIF_EXT_APPLICATION (0xFF)      // application data; NETSCAPE2.0's loop count is read from here

/*----------------------------------------------------------------------------*/
/* Bit masks in the packed bytes.  The logical screen descriptor and          */
/* the image descriptor use the SAME bit for "a color table                   */
/* follows" and the same low three bits for its size, which is why            */
/* one pair of constants serves both.                                         */
/*----------------------------------------------------------------------------*/

#define GIF_FLAG_COLOR_TABLE (0x80)  // bit 7: a color table follows this descriptor
#define GIF_FLAG_INTERLACED (0x40)   // bit 6, IMAGE DESCRIPTOR ONLY: the raster arrives in four passes
#define GIF_FLAG_TABLE_SIZE (0x07)   // bits 0-2: the table holds 2 << n entries
#define GIF_FLAG_TRANSPARENT (0x01)  // bit 0 of the Graphic Control Extension: the transparent index is meaningful
#define GIF_FLAG_DISPOSAL (0x1C)     // bits 2-4 of the same byte: the disposal method
#define GIF_DISPOSAL_SHIFT (2)       // how far to shift GIF_FLAG_DISPOSAL down to read it as a number

/*----------------------------------------------------------------------------*/
/* THE FOUR DISPOSAL METHODS, from the GIF89a specification.  They            */
/* say what happens to the canvas AFTER a frame has been shown, so            */
/* they are applied when the NEXT frame arrives.                              */
/*----------------------------------------------------------------------------*/

#define GIF_DISPOSE_UNSPECIFIED (0)  // no method given; treated exactly as "do not dispose"
#define GIF_DISPOSE_KEEP (1)         // leave the frame on the canvas
#define GIF_DISPOSE_BACKGROUND (2)   // clear the frame's own rectangle
#define GIF_DISPOSE_PREVIOUS (3)     // put the frame's rectangle back as it was before the frame drew

/*-----------------------------------------------------------------------------*/
/* LZW limits.  The dictionary is capped at 4096 codes by the format           */
/* -- twelve bits -- and stb sizes its table at 8192, which this file          */
/* keeps so the two can be diffed.  The spare half is never written:           */
/* once the twelve-bit table is full the decoder learns nothing until          */
/* a clear code, as the GIF89a specification's cover sheet has it              */
/* ("Deferred Clear Code in LZW Compression").  GIF_LZW_MAX_CODES is           */
/* what the allocation and the depth bound use, and GIF_LZW_CODE_LIMIT         */
/* is the twelve-bit ceiling the code size stops growing at.                   */
/*-----------------------------------------------------------------------------*/

#define GIF_LZW_MAX_CODES (8192)                             // entries in the dictionary arrays, matching stb's codes[8192]
#define GIF_LZW_CODE_LIMIT (0x0FFF)                          // 4095: the largest code a twelve-bit stream can name
#define GIF_DICTIONARY_SLOTS ((GIF_LZW_CODE_LIMIT + 1) * 2)  // GIFD_strctEntry slots of the LZW encoder's string map: twice the complete twelve-bit code space
#define GIF_LZW_MAX_MINIMUM (12)                             // largest LZW minimum code size the decoder tolerates; its first codes are then 13 bits wide; an encoder writes 2..8; anything above is refused as corrupt

/*----------------------------------------------------------------------------*/
/* A color table entry is four bytes here -- RGBA -- although the             */
/* file stores three.  The alpha is synthesised: 255 for every entry          */
/* except the transparent index, which gets 0.                                */
/*----------------------------------------------------------------------------*/

#define GIF_PALETTE_ENTRIES (256)  // the largest table the format allows
#define GIF_PALETTE_STRIDE (4)     // bytes per entry once alpha is attached
#define GIF_CHANNELS (4)           // the canvas is always RGBA; see GIF_TryBuildImage for why

/* The fixed-size scratch GIF_TryDecodeInto takes -- documentation table.   */
/* The LZW prefix table is GIF_LZW_MAX_CODES int16_t entries of its own.    */
#define GIF_DECODE_PALETTE_BYTES (GIF_PALETTE_ENTRIES * GIF_PALETTE_STRIDE)  // bytes; ONE color table, RGBA -- the global and the local are each this size
#define GIF_DECODE_CODE_TABLE_BYTES (GIF_LZW_MAX_CODES)                      // bytes; ONE of the dictionary's first-character, suffix and emit-stack tables

/*----------------------------------------------------------------------------*/
/* THE ALPHA TEST stb APPLIES WHEN DRAWING, kept exactly.  A palette          */
/* entry's alpha is only ever 0 or 255 here, so any threshold between         */
/* them behaves the same -- but the constant is named rather than             */
/* written as a bare 128, because the reason it is a THRESHOLD rather         */
/* than a comparison against zero is not obvious and would invite             */
/* someone to "simplify" it.                                                  */
/*----------------------------------------------------------------------------*/

#define GIF_ALPHA_DRAW_ABOVE (128)  // a palette entry with alpha above this is drawn; at or below, the pixel is left alone

/*----------------------------------------------------------------------------*/
/* THE TRANSPARENCY TRI-STATE.                                                */
/*                                                                            */
/* WHY THREE VALUES AND NOT A BOOL.  Three separate things hide               */
/* behind "is palette entry 0 a color": whether the file DECLARES a           */
/* transparent index, whether an index is RESERVED out of the table,          */
/* and whether an animation can DELTA-ENCODE, which needs an index to         */
/* mark unchanged pixels.  One of them is not the caller's to choose          */
/* -- a source carrying real transparency needs an index, and                 */
/* producing a file without one would turn transparent pixels into            */
/* some opaque color.  That is the silent lossy narrowing this                */
/* library refuses everywhere else, so GIF_TRANSPARENCY_NONE asked of         */
/* such an image is a REFUSAL rather than an override -- which is             */
/* precisely why AUTO has to exist as the default.                            */
/*----------------------------------------------------------------------------*/

#define GIF_TRANSPARENCY_AUTO (0)     // default: reserve for source holes or multi-frame delta encoding
#define GIF_TRANSPARENCY_NONE (1)     // never declare one, so every table entry is a color; refused when the source has transparent pixels
#define GIF_TRANSPARENCY_RESERVE (2)  // always reserve index 0, even for a fully opaque image

/*-----------------------------------------------------------------------------*/
/* THE LOOP-COUNT SENTINEL.                                                    */
/*                                                                             */
/* GIFOPT_iLoopCount is read LITERALLY for 0 to 65535, and ZERO MEANS          */
/* FOREVER.  Only this sentinel defers to                                      */
/* FRM_strctFrameSet.FRM_iLoopCount.                                           */
/*                                                                             */
/* WHY A SENTINEL IS SAFE HERE WHEN GIFOPT_iPaletteSize REFUSES ONE,           */
/* which is the obvious objection since the two sit in the same record. Two    */
/* reasons, and the second is the load-bearing one:                            */
/*                                                                             */
/*   - It is NAMED, not implied.  The harm to avoid is a zeroed                */
/*     object falling SILENTLY into a meaning, not sentinels as such           */
/*     -- the same line the resampler's                                        */
/*     RESAMP_ALPHA_PREMULTIPLIED draws at zero.                               */
/*                                                                             */
/*   - A ZEROED STRUCT CANNOT REACH THE ENCODER AT ALL.                        */
/*     GIFOPT_iPaletteSize refuses 0, so a zeroed GIFOPT_strctEncodeOptions is */
/*     rejected long before the loop count is                                  */
/*     read.  A caller must go through GIF_DefaultEncodeOptions or             */
/*     set the fields deliberately -- which is exactly the condition           */
/*     under which -1 cannot be mistaken for "uninitialised".                  */
/*                                                                             */
/* ANY OTHER NEGATIVE VALUE IS REFUSED by GIF_TryEncodeFrames rather than      */
/* read as the sentinel: this is a documented constant, not "negative means    */
/* default".  The single-frame GIF_TryEncode ignores the field, so it refuses  */
/* nothing there.                                                              */
/*-----------------------------------------------------------------------------*/

#define GIFOPT_LOOP_FROM_FRAMES (-1)  // take the count from FRM_strctFrameSet.FRM_iLoopCount; the default

/*----------------------------------------------------------------------------*/
/* ENCODE LIMITS AND THE WIRE CONSTANTS THAT GO WITH THEM.                    */
/*----------------------------------------------------------------------------*/

#define GIF_SUB_BLOCK_MAX (255)      // the largest sub-block the one-byte length prefix can describe
#define GIF_ENCODE_MIN_WIDTH (2)     // the smallest LZW minimum code size the format allows, even for a two-color table
#define GIF_ENCODE_MAX_WIDTH (8)     // the largest one an encoder can need: a 256-entry table
#define GIF_PALETTE_MINIMUM (2)      // the smallest color table the size field can describe
#define GIF_RGB_STRIDE (3)           // bytes per entry ON THE WIRE, where there is no alpha
#define GIF_MAX_DIMENSION (65535)    // the logical screen fields are unsigned 16-bit
#define GIF_MAX_LOOP_COUNT (65535)   // the NETSCAPE extension's count is two little-endian bytes
#define GIF_BLOCK_TERMINATOR (0x00)  // the zero length that ends a sub-block chain
#define GIF_GCE_PAYLOAD_SIZE (4)     // the Graphic Control Extension's fixed block size byte

/*----------------------------------------------------------------------------*/
/* QUANTISATION CONSTANTS.                                                    */
/*----------------------------------------------------------------------------*/

/* The starting "best" distance for a palette search.  The search         */
/* clamps its wanted color into 0..255 before measuring anything, so      */
/* every L1 distance it measures is at most 765 -- three channels, 255    */
/* apart each -- and any entry beats this.  The round number is gif-h's   */
/* and is kept so the two can be diffed.                                  */
#define GIF_QUANT_WORST_DIFF (1000000)  // initial best-distance sentinel; larger than any distance a clamped query can measure

/* Floyd-Steinberg works in a buffer scaled by this, so that error     */
/* smaller than one color count survives being carried to the next     */
/* pixel.  Any scale of 16 or more keeps a 1/16 share of a one-count   */
/* error non-zero; 256 is gif-h's, kept so the two diff, and carries   */
/* eight bits of fraction where 16 would carry four.                   */
#define GIF_DITHER_SCALE (256)  // fixed-point scale for the dither's working buffer

/* The highest value a channel of the dither's working buffer may        */
/* hold: twice the color range, scaled.  Ordinary dithering overshoots   */
/* 255 by at most one pixel's error and never comes near it.  It binds   */
/* only where the palette has no entry bright enough in a channel to     */
/* pay that channel's error back, which then grows on every pixel of a   */
/* flat run without limit and, in a long enough run, past an int's       */
/* range -- so the buffer is held here instead, every value below it     */
/* untouched.                                                            */
#define GIF_DITHER_CEILING (2 * UINT8_MAX * GIF_DITHER_SCALE)  // 130560: the working buffer's per-channel ceiling, scaled

/* The palette tree is walked by loops over explicit stacks, never by   */
/* recursion.  Each walk pushes only the children of the node in hand   */
/* and takes the newest entry first, so what waits on a stack is at     */
/* most one sibling for each level above that node.  A 256-entry        */
/* table's tree has GIF_ENCODE_MAX_WIDTH interior levels, so a stack    */
/* one longer than that can never overflow.                             */
#define GIF_QUANT_STACK_DEPTH (GIF_ENCODE_MAX_WIDTH + 1)  // entries in the split's and the search's stacks

/* The fixed-size scratch GIF_TryQuantiseToPaletteInto takes --   */
/* documentation table.                                           */
#define GIF_QUANT_TABLE_BYTES (5 * GIF_PALETTE_ENTRIES)    // bytes; the palette's red, green and blue, then its split axes and split values
#define GIF_QUANT_SEARCH_INTS (2 * GIF_QUANT_STACK_DEPTH)  // ints; the lookup stack's node numbers, then its plane distances
#define GIF_EXACT_SEEN_ENTRIES (GIF_PALETTE_ENTRIES * 2)   // GIFD_strctEntry slots of GIF_TryBuildExactPaletteInto's colors-seen map, twice the colors it can hold

/* The fixed-size scratch GIF_TryEncodeInto takes -- documentation   */
/* table.  Each is several tables end to end, in the order given.    */
#define GIF_ENCODE_TABLE_BYTES ((GIF_PALETTE_ENTRIES * GIF_RGB_STRIDE) + GIF_QUANT_TABLE_BYTES + GIF_SUB_BLOCK_MAX)  // bytes; the wire-form color table, the quantiser's palette tables, the LZW pending sub-block
#define GIF_ENCODE_MAP_ENTRIES (GIF_EXACT_SEEN_ENTRIES + GIF_DICTIONARY_SLOTS)                                       // GIFD_strctEntry slots; the exact palette's colors-seen map, then the LZW string dictionary

/* A search-stack entry's plane distance when its node is to be         */
/* visited whatever the best distance so far.  Every real distance to   */
/* a split plane is 0 or more, so this one can never be mistaken for    */
/* a far side waiting on the prune test.                                */
#define GIF_QUANT_VISIT_ALWAYS (-1)  // the search stack's "no prune test" distance

/* One slot of the encoder's two maps -- the exact palette's colors-seen map   */
/* and the LZW string dictionary -- documentation table.  A key of -1 marks    */
/* an empty slot; every real key is zero or more.                              */
typedef struct GIFD_strctEntry
{
    int GIFD_iKey;    // the packed key: an RGB color (r << 16 | g << 8 | b) or a prefix code and a byte (code << 8 | byte); -1 when empty
    int GIFD_iValue;  // the number the caller gave the key -- a palette entry or an LZW code -- whichever slot it lands in
} GIFD_strctEntry;

/* A memory buffer of map entries -- a caller's seen-map or LZW dictionary   */
/* and its length in ENTRIES -- as ImageBuffer.h's memory buffers carry      */
/* other element types, passed by value and unpacked at each function's      */
/* entry.                                                                    */
typedef struct GIF_strctEntries
{
    GIFD_strctEntry *GIFEN_pData;  // the entries; the caller's, never freed through the record
    int GIFEN_iCount;              // how many entries the caller's table holds
} GIF_strctEntries;

/*----------------------------------------------------------------------------*/
/* GIF_Entries:                                                               */
/*                                                                            */
/* A map-entry memory buffer over a caller's table, for handing it to the     */
/* library as one argument; a plain local filled and returned, as             */
/* ImageBuffer.h's constructors are.                                          */
/*                                                                            */
/* Arguments:                                                                 */
/*     pData  : the table; NULL where the function makes its own.             */
/*     iCount : how many entries it holds.                                    */
/*                                                                            */
/* Returns:                                                                   */
/*     GIF_strctEntries : the memory buffer, by value.                        */
/*----------------------------------------------------------------------------*/
static inline GIF_strctEntries GIF_Entries(GIFD_strctEntry *pData, int iCount)
{
    GIF_strctEntries mbufOut;

    /* The two fields, as given. */
    mbufOut.GIFEN_pData  = pData;
    mbufOut.GIFEN_iCount = iCount;

    /* The memory buffer, by value. */
    return(mbufOut);
}

/*----------------------------------------------------------------------------*/
/* GIFH_strctHeader:                                                          */
/* The logical screen descriptor, which is what a GIF says about itself       */
/* before any frame appears.                                                  */
/*                                                                            */
/* THE SCREEN IS NOT THE FRAME.  These dimensions describe the canvas         */
/* every frame is composited onto; an individual frame carries its own        */
/* origin and size in its image descriptor and may be smaller, may be         */
/* offset, and in an animation usually is both.  A decoder that returned      */
/* the frame's size would disagree with every other reader about how big      */
/* the picture is.                                                            */
/*----------------------------------------------------------------------------*/

typedef struct GIFH_strctHeader
{
    int GIFH_iWidth;               // logical screen width in pixels, 1..65535
    int GIFH_iHeight;              // logical screen height in pixels, 1..65535
    int GIFH_iFlags;               // packed byte: bit 7 global table, bits 0-2 its size exponent
    int GIFH_iBackgroundIndex;     // the descriptor's background index as read; the decode state takes it only when inside the global table
    int GIFH_iAspectRatio;         // pixel aspect ratio byte; 0 means "not specified", and is what this writer emits; read, never used
    int GIFH_bIs89a;               // TRUE for "GIF89a", FALSE for "GIF87a" (89a is the version with extension blocks); set by the header parse, read by nothing in this library
    int GIFH_bHasGlobalTable;      // bit 7 of GIFH_iFlags, used by the header parser's table checks
    int GIFH_iGlobalTableEntries;  // 2 << (flags & 7) when present, else 0
} GIFH_strctHeader;

/*----------------------------------------------------------------------------*/
/* GIFS_strctDecodeState:                                                     */
/* Everything one decode carries between the blocks of a GIF stream.          */
/*                                                                            */
/* IT IS PUBLIC so a caller can drive the LZW raster and the interlace walk   */
/* directly; most callers use GIF_TryDecode or GIF_TryDecodeFrames instead.   */
/* Being public, it is held to the same compatibility as the functions: a     */
/* field present here keeps its name and its meaning.                         */
/*                                                                            */
/* ONE CANVAS-SIZED BUFFER AND A ONE-BYTE-PER-PIXEL HISTORY ARE HELD, AND A   */
/* SECOND CANVAS WHEN A FRAME REQUESTS DISPOSAL 3 -- each the caller's,       */
/* attached by the Into decodes, or made by the state, as its GIFS_bOwn       */
/* flag says.                                                                 */
/* GIFS_pOut is the picture, and GIFS_pHistory tells the first-frame          */
/* background fill which pixels the frame did NOT draw.  GIFS_pRestore        */
/* serves disposal 3, made when a frame first asks for it -- a still's        */
/* one frame included, though no later frame will use it.                     */
/*                                                                            */
/* THE RASTER COORDINATE FIELDS ARE IN BYTES, NOT PIXELS, and that is stb's   */
/* choice kept deliberately.  GIFS_iCurX advances by four per pixel and       */
/* GIFS_iCurY by a whole row at a time, so the interlace advance is plain     */
/* arithmetic on GIFS_iLineSize rather than a multiply at every step.         */
/* Converting the walk to pixel units would touch every index expression      */
/* in the one part of this codec whose control flow is hardest to check       */
/* by eye, which is a poor trade for tidiness.  The one place it matters      */
/* to a reader is GIFS_pHistory, which is indexed in PIXELS -- so an          */
/* index into it is a byte offset divided by four.                            */
/*----------------------------------------------------------------------------*/

typedef struct GIFS_strctDecodeState
{
    int GIFS_iWidth;   // logical screen width, copied from the header
    int GIFS_iHeight;  // logical screen height, copied from the header

    uint8_t *GIFS_pOut;       // the canvas, width * height * 4 bytes, RGBA, zero-filled means fully transparent
    int GIFS_iOutLength;      // its length in elements: how much of it the state may use
    int GIFS_bOwnOut;         // TRUE: the state made it and Release frees it; FALSE: the caller's, left alone by Release
    uint8_t *GIFS_pHistory;   // one byte per PIXEL: 1 where any frame so far drew, never cleared; only the first frame's fill reads it
    int GIFS_iHistoryLength;  // its length in elements: how much of it the state may use
    int GIFS_bOwnHistory;     // TRUE: the state made it and Release frees it; FALSE: the caller's, left alone by Release

    uint8_t *GIFS_pGlobalPalette;   // 256 entries of RGBA; only the first GIFH_iGlobalTableEntries are meaningful
    int GIFS_iGlobalPaletteLength;  // its length in elements: how much of it the state may use
    int GIFS_bOwnGlobalPalette;     // TRUE: the state made it and Release frees it; FALSE: the caller's, left alone by Release
    uint8_t *GIFS_pLocalPalette;    // 256 entries of RGBA, rebuilt per frame that carries a local table
    int GIFS_iLocalPaletteLength;   // its length in elements: how much of it the state may use
    int GIFS_bOwnLocalPalette;      // TRUE: the state made it and Release frees it; FALSE: the caller's, left alone by Release
    uint8_t *GIFS_pColorTable;      // REFERENCE to whichever of the two the current frame uses; never its own array
    int GIFS_iColorTableLength;     // its length in elements: how much of it the state may use

    int GIFS_iFlags;             // the logical screen descriptor's packed byte
    int GIFS_iBackgroundIndex;   // palette index for pixels the first frame leaves undrawn; 0 (nothing painted) with no global table or an index past its end
    int GIFS_iTransparentIndex;  // palette index that must not be drawn, or -1 when none is in force
    int GIFS_iExtFlags;          // the Graphic Control Extension's packed byte
    int GIFS_iDelayMs;           // this frame's delay, already converted from hundredths to milliseconds
    int GIFS_iLocalFlags;        // the current image descriptor's packed byte

    /*------------------------------------------------------------------------*/
    /* ANIMATION STATE, kept by the frame walk that the still and the         */
    /* multi-frame decode both run; only a multi-frame decode reaches a       */
    /* second frame for it to act on.                                         */
    /*                                                                        */
    /* DISPOSAL IS APPLIED BEFORE THE NEXT FRAME, NOT AFTER THIS ONE, and     */
    /* that ordering is the whole of the bookkeeping below.  A Graphic        */
    /* Control Extension names what to do with the frame it introduces        */
    /* ONCE THAT FRAME HAS BEEN SHOWN -- so the frame is emitted first,       */
    /* and its disposal is remembered and carried out when the following      */
    /* frame arrives.  Applying it immediately would erase the frame          */
    /* before anyone saw it.                                                  */
    /*------------------------------------------------------------------------*/

    int GIFS_iDisposal;         // the CURRENT frame's disposal method, 0 to 7, from its own extension
    int GIFS_iPendingDisposal;  // what to do to the canvas before the NEXT frame is drawn
    int GIFS_iPendingX;         // the rectangle that disposal applies to: the previous frame's own bounds
    int GIFS_iPendingY;         // in PIXELS, unlike the byte-scaled walk cursor above
    int GIFS_iPendingW;         // width in pixels; zero means there is nothing pending
    int GIFS_iPendingH;         // height in pixels

    uint8_t *GIFS_pRestore;   // disposal 3's snapshot: the canvas as it stood before the current frame drew; null until a frame first needs it
    int GIFS_iRestoreLength;  // its length in elements: how much of it the state may use
    int GIFS_bOwnRestore;     // TRUE: the state made it and Release frees it; FALSE: the caller's, left alone by Release
    int GIFS_iLoopCount;      // from the NETSCAPE application extension; 0 means forever
    int GIFS_bHasLoopCount;   // false when no NETSCAPE extension was present, which is not the same as a count of zero

    int16_t *GIFS_piCodePrefix;  // LZW dictionary: index of the code this one extends, or -1 for a root
    int GIFS_iCodePrefixLength;  // its length in elements: how much of it the state may use
    int GIFS_bOwnCodePrefix;     // TRUE: the state made it and Release frees it; FALSE: the caller's, left alone by Release
    uint8_t *GIFS_pCodeFirst;    // LZW dictionary: first character of this code's string, used by the KwKwK case
    int GIFS_iCodeFirstLength;   // its length in elements: how much of it the state may use
    int GIFS_bOwnCodeFirst;      // TRUE: the state made it and Release frees it; FALSE: the caller's, left alone by Release
    uint8_t *GIFS_pCodeSuffix;   // LZW dictionary: the single character this code appends to its prefix
    int GIFS_iCodeSuffixLength;  // its length in elements: how much of it the state may use
    int GIFS_bOwnCodeSuffix;     // TRUE: the state made it and Release frees it; FALSE: the caller's, left alone by Release

    uint8_t *GIFS_pEmitStack;   // scratch for the iterative prefix walk; see deviation 1 in GifCodec.c's file header
    int GIFS_iEmitStackLength;  // its length in elements: how much of it the state may use
    int GIFS_bOwnEmitStack;     // TRUE: the state made it and Release frees it; FALSE: the caller's, left alone by Release

    int GIFS_iLineSize;  // bytes in one canvas row, always width * 4
    int GIFS_iStartX;    // frame origin, in BYTES across the canvas
    int GIFS_iStartY;    // frame origin, in BYTES down the canvas (a whole number of rows)
    int GIFS_iMaxX;      // one past the frame's right edge, in bytes
    int GIFS_iMaxY;      // one past the frame's bottom edge, in bytes
    int GIFS_iCurX;      // the write cursor, in bytes across
    int GIFS_iCurY;      // the write cursor, in bytes down
    int GIFS_iStep;      // how far GIFS_iCurY advances per row: one row normally, eight on an interlaced first pass
    int GIFS_iParse;     // interlace passes still to come; 0 on a non-interlaced frame
} GIFS_strctDecodeState;

/*----------------------------------------------------------------------------*/
/* GIFOPT_strctEncodeOptions:                                                 */
/* What a caller may ask of GIF_TryEncode.  This shape is part of the         */
/* public contract.  A null options argument means these defaults, which      */
/* GIF_DefaultEncodeOptions supplies.                                         */
/*                                                                            */
/* NOTE THAT ZERO IS NOT A DEFAULT HERE, unlike PNGOPT_iBitDepth and          */
/* PNGOPT_iColorType, where zero means "match the source".  A                 */
/* zeroed GIFOPT_strctEncodeOptions carrying zero is REFUSED                  */
/* the way BMPOPT_iBitsPerPixel refuses zero -- a caller who wants the        */
/* defaults calls the factory or passes null.                                 */
/*----------------------------------------------------------------------------*/

typedef struct GIFOPT_strctEncodeOptions
{
    /*------------------------------------------------------------------------*/
    /* HOW MANY ENTRIES THE COLOR TABLE HOLDS -- not how many colors          */
    /* are usable, which is one fewer when an index is reserved for           */
    /* transparency.  Entries is the meaning the format's own size field      */
    /* expresses and the one a caller managing file size cares about.         */
    /*                                                                        */
    /* 2 to 256, rounded UP to a power of two, because the size field is      */
    /* a three-bit exponent and 2 << n is the only shape it can name.         */
    /* The table is written at exactly this size; unused entries are          */
    /* zero-filled.                                                           */
    /*                                                                        */
    /* IT IS BOTH A CAP AND A TARGET, and which one depends on the image.     */
    /* The exact palette is tried first, so an image whose colors FIT is      */
    /* written losslessly and this is simply the table size.  An image        */
    /* with more distinct colors than the table can hold goes to the          */
    /* quantiser instead, and the same number becomes the target it aims      */
    /* at.  The field means the same thing either way; only the path          */
    /* through the encoder changes.                                           */
    /*------------------------------------------------------------------------*/

    int GIFOPT_iPaletteSize; // 2..256, rounded up to a power of two; counts TABLE ENTRIES

    /*------------------------------------------------------------------------*/
    /* Floyd-Steinberg dithering, which only has meaning once colors are      */
    /* being APPROXIMATED.  On the exact-palette path every drawn pixel gets  */
    /* the entry holding its own color (a fully transparent one's RGB is      */
    /* ignored), so there is no error to                                      */
    /* diffuse and this field cannot change a single output byte.  It         */
    /* takes effect only when an image goes to the quantiser, which is        */
    /* what gives it something to do.                                         */
    /*------------------------------------------------------------------------*/

    int GIFOPT_bDither; // true applies Floyd-Steinberg; no effect on the exact-palette path

    /*------------------------------------------------------------------------*/
    /* How many times an animation plays.  0 to 65535 is taken literally      */
    /* and ZERO MEANS FOREVER; GIFOPT_LOOP_FROM_FRAMES defers to              */
    /* FRM_strctFrameSet.FRM_iLoopCount instead and is the default.  The      */
    /* single-frame call ignores this field; GIF_TryEncodeFrames is where     */
    /* it takes effect.                                                       */
    /*------------------------------------------------------------------------*/

    int GIFOPT_iLoopCount; // 0..65535 plays (0 = forever), or GIFOPT_LOOP_FROM_FRAMES

    /*------------------------------------------------------------------------*/
    /* Whether palette entry 0 is a color or the transparent index, as        */
    /* one of the codec's GIF_TRANSPARENCY_* constants.  The reasoning        */
    /* behind a tri-state rather than a plain on/off is that three            */
    /* separate things hide behind the question; the                          */
    /* short form is that a source carrying real transparency NEEDS an        */
    /* index, so "none" asked of such an image is a refusal and not an        */
    /* override, and AUTO therefore has to exist to be the right default.     */
    /*------------------------------------------------------------------------*/

    int GIFOPT_iTransparency; // GIF_TRANSPARENCY_*; 0 is AUTO and is the default
} GIFOPT_strctEncodeOptions;

/*-------------------------------------------------------------------------------*/
/* GIFE_strctEncodeState:                                                        */
/* Everything the LZW encoder carries between one code and the next.             */
/*                                                                               */
/* IT IS PUBLIC on the same footing as GIFS_strctDecodeState, so a caller        */
/* could drive the LZW writer directly, and it is held to the same               */
/* compatibility: a field present here keeps its name and its meaning.           */
/*                                                                               */
/* THE DICTIONARY IS THE DECODER'S RUN BACKWARDS, AND IS A DIFFERENT             */
/* SHAPE FOR THAT REASON.  GIFS_strctDecodeState carries three arrays indexed BY */
/* CODE -- prefix, first character, suffix -- because decoding asks "what        */
/* string is code N?".  Encoding asks the inverse, "which code names the         */
/* string I have?", so the natural structure is a map FROM a string TO a         */
/* code.  A string being always a known code plus one character, the key         */
/* is exactly that pair packed into one integer.  The two structures are         */
/* inverses rather than copies, which is why they do not look alike.             */
/*-------------------------------------------------------------------------------*/

typedef struct GIFE_strctEncodeState
{
    BYTEW_strctWriter *GIFE_bwOut;   // where finished sub-blocks are written; not owned
    uint8_t *GIFE_pPending;          // bytes waiting for a sub-block length header, at most GIF_SUB_BLOCK_MAX of them
    int GIFE_iPendingLength;         // its length in elements: how much of it the state may use
    int GIFE_bOwnPending;            // TRUE: the state made it and Release frees it; FALSE: the caller's, left alone by Release
    int GIFE_iPendingLen;            // how many of GIFE_pPending are live

    int GIFE_iBits;       // the bit accumulator, filled LEAST SIGNIFICANT BIT FIRST to match the decoder
    int GIFE_iValidBits;  // how many low bits of GIFE_iBits are live; always under 8 between codes

    int GIFE_iMinCodeSize;  // the width the dictionary resets to, minus one; also the byte that opens the raster
    int GIFE_iCodeSize;     // current code width in bits, from GIFE_iMinCodeSize + 1 up to twelve
    int GIFE_iCodeMask;     // (1 << GIFE_iCodeSize) - 1, kept beside the width so the growth test reads as one comparison
    int GIFE_iClear;        // the clear code, 1 << GIFE_iMinCodeSize
    int GIFE_iEnd;          // the end-of-information code, one above the clear code
    int GIFE_iNext;         // the dictionary slot the NEXT learned string will be given

    GIFD_strctEntry *GIFE_pStrings;  // (prefix code << 8) | next character  ->  the code naming that string
    int GIFE_iStringsLength;         // the dictionary's slots: GIF_DICTIONARY_SLOTS when the state made it, a caller's own length (that or more)
    int GIFE_bOwnStrings;            // TRUE: the state made it and Release frees it; FALSE: the caller's, left alone by Release
} GIFE_strctEncodeState;

/*----------------------------------------------------------------------------*/
/* GIFQ_strctQuantPalette:                                                    */
/* An ADAPTIVE palette, and the k-d tree over RGB space that was built        */
/* alongside it to look colors up in.                                         */
/*                                                                            */
/* THE TREE IS STORED AS A HEAP, which is gif-h's arrangement kept            */
/* deliberately: the children of node n are nodes 2n and 2n+1, the root       */
/* is node 1, and nodes from (1 << bitDepth) upward are implicitly the        */
/* LEAVES -- node (1 << bitDepth) + e holds palette entry e.  So the          */
/* interior nodes are 1 to (1 << bitDepth) - 1 and the two split arrays       */
/* only ever need entries for those.                                          */
/*                                                                            */
/* IT IS NOT A PROPER k-d TREE AND ITS AUTHOR SAYS SO.  Each interior         */
/* node splits on whichever axis had the widest range among the pixels        */
/* that reached it, usually at their median, else by a partition around a     */
/* mean as an escape; each LEAF then holds its pixels' average, or for the    */
/* dither their channel extremes.  An average of bounded pixels alone stays   */
/* inside its ancestors' planes, but the mean partition leaves its range's    */
/* last pixel on the right whatever its value, and an empty leaf keeps zero,  */
/* so a leaf can lie across an ancestor's plane.  That makes the pruned       */
/* descent an APPROXIMATE nearest-neighbour search rather than an exact one;  */
/* GifCodec.c's file header gives the disagreement rate.                      */
/*                                                                            */
/* IT IS PUBLIC on the same footing as GIFS_strctDecodeState and              */
/* GIFE_strctEncodeState, so a caller could build a palette and drive the     */
/* lookup directly.                                                           */
/*                                                                            */
/* IT ALSO CARRIES THE LOOKUP's STACK.  The search runs once per pixel,       */
/* so its explicit stack is made on a palette's first search and reused       */
/* by every search after it, rather than allocated for each pixel.  One       */
/* search at a time per palette, which is how the encoder uses it.            */
/*----------------------------------------------------------------------------*/

typedef struct GIFQ_strctQuantPalette
{
    int GIFQ_bOwnRecord;   // TRUE: Release also frees this palette record
    int GIFQ_iBitDepth;    // 1 to 8; the table holds 1 << GIFQ_iBitDepth entries
    int GIFQ_iEntries;     // 1 << GIFQ_iBitDepth, kept beside it because every loop wants it
    int GIFQ_iFirstEntry;  // 0 normally; 1 when index 0 is reserved for transparency and is not a color

    uint8_t *GIFQ_pRed;     // GIF_PALETTE_ENTRIES entries; only 0 .. GIFQ_iEntries-1 are meaningful
    int GIFQ_iRedLength;    // its length in elements: how much of it the palette may use
    int GIFQ_bOwnRed;       // TRUE: made for this palette, and Release frees it; FALSE: the caller's, left alone by Release
    uint8_t *GIFQ_pGreen;   // the green channel of the same entries
    int GIFQ_iGreenLength;  // its length in elements: how much of it the palette may use
    int GIFQ_bOwnGreen;     // TRUE: made for this palette, and Release frees it; FALSE: the caller's, left alone by Release
    uint8_t *GIFQ_pBlue;    // the blue channel of the same entries
    int GIFQ_iBlueLength;   // its length in elements: how much of it the palette may use
    int GIFQ_bOwnBlue;      // TRUE: made for this palette, and Release frees it; FALSE: the caller's, left alone by Release

    uint8_t *GIFQ_pSplitElt;     // per INTERIOR node: which axis it splits on, 0 red, 1 green, 2 blue
    int GIFQ_iSplitEltLength;    // its length in elements: how much of it the palette may use
    int GIFQ_bOwnSplitElt;       // TRUE: made for this palette, and Release frees it; FALSE: the caller's, left alone by Release
    uint8_t *GIFQ_pSplitValue;   // per INTERIOR node: the value on that axis the split falls at
    int GIFQ_iSplitValueLength;  // its length in elements: how much of it the palette may use
    int GIFQ_bOwnSplitValue;     // TRUE: made for this palette, and Release frees it; FALSE: the caller's, left alone by Release

    int *GIFQ_piSearchNode;      // the lookup's stack of node numbers, GIF_QUANT_STACK_DEPTH long; null until the first search makes it
    int GIFQ_iSearchNodeLength;  // its length in elements: how much of it the palette may use
    int GIFQ_bOwnSearchNode;     // TRUE: made for this palette, and Release frees it; FALSE: the caller's, left alone by Release
    int *GIFQ_piSearchDist;      // the same stack's plane distances, GIF_QUANT_VISIT_ALWAYS for a node visited whatever the best so far
    int GIFQ_iSearchDistLength;  // its length in elements: how much of it the palette may use
    int GIFQ_bOwnSearchDist;     // TRUE: made for this palette, and Release frees it; FALSE: the caller's, left alone by Release
} GIFQ_strctQuantPalette;

/* Public operations -- documentation table.  Every pointer and buffer a       */
/* caller passes stays the caller's: read, or written where it is an output,   */
/* never freed.  What a function hands out is the caller's to release: a       */
/* picture with IMG_Release, a frame set with FRM_Release, a byte array with   */
/* free.  A state record (GIFS_, GIFE_, GIFQ_) starts from its Init and is     */
/* released by its Release, after a refusal as after success, and is never     */
/* copied while it owns a buffer.  The reason buffer is IMG_REASON_BYTES       */
/* long, or null for no text -- the answer is always the return value.  A      */
/* refused write leaves the writer or the window unfinished, to be             */
/* abandoned.  Every length is counted in the buffer's own elements.           */
int GIF_TryParseHeader(BYTER_strctReader *rdrIo, GIFS_strctDecodeState *stateIo,
                       GIFH_strctHeader *hdrOut, char sReason[]); // the signature, the logical screen and any global table, into the state; released by its owner after a refusal too
int GIF_TryParseColorTable(BYTER_strctReader *rdrIo, IMG_strctBytes mbufPaletteIo,
                           int iEntries, int iTransparent, char sReason[]);   // one color table's entries, stored RGBA; entries past iEntries left as they were
int GIF_TryAllocateCanvas(GIFS_strctDecodeState *stateIo, char sReason[]);    // the zero-filled canvas, history and LZW dictionary; what was made stays the state's after a refusal
int GIF_EmitCode(GIFS_strctDecodeState *stateIo, int iCode, char sReason[]);  // draw one code's whole string, its prefix chain walked without recursion
int GIF_PutPixel(GIFS_strctDecodeState *stateIo, int iIndex);                 // draw or pass over one index and move the cursor on; TRUE too below the frame
int GIF_TryDecodeLzwRaster(BYTER_strctReader *rdrIo, GIFS_strctDecodeState *stateIo,
                           char sReason[]);                                               // decode one frame's LZW raster onto the canvas
int GIF_TrySkipSubBlockChain(BYTER_strctReader *rdrIo, int iPendingLen, char sReason[]);  // step over a sub-block chain to its zero terminator
int GIF_TryParseGraphicControl(BYTER_strctReader *rdrIo, GIFS_strctDecodeState *stateIo,
                               char sReason[]); // a Graphic Control Extension: the next frame's transparency, disposal and delay in ms; a reserved disposal kept as read
int GIF_TrySetUpFrameWalk(GIFS_strctDecodeState *stateIo, int iLeft, int iTop, int iWidth,
                          int iHeight, char sReason[]);            // the byte-scaled raster walk for a frame inside the logical screen
int GIF_FillFirstFrameBackground(GIFS_strctDecodeState *stateIo);  // paint the first frame's undrawn pixels when the background index is not zero
int GIF_TryDecodeNextFrame(BYTER_strctReader *rdrIo, GIFS_strctDecodeState *stateIo,
                           int bFirstFrame, int *pbEndedOut, char sReason[]);  // the last frame's disposal, then the next frame; *pbEndedOut TRUE at the trailer
int GIF_ApplyPendingDisposal(GIFS_strctDecodeState *stateIo);                  // carry out the previous frame's disposal over its rectangle; a reserved method leaves the canvas
int GIF_TryParseApplicationExtension(BYTER_strctReader *rdrIo, GIFS_strctDecodeState *stateIo,
                                     char sReason[]); // the NETSCAPE2.0 loop count, or another application's data stepped over
int GIF_TryBuildImage(const GIFS_strctDecodeState *stateIn, int bCopy,
                      IMG_strctBuffer **ppImgOut, char sReason[]); // a new image record over the canvas: its own copy (bCopy), or a view of the canvas itself
int GIF_TryMeasureDecode(IMG_strctBytes mbufData, int iOffset, int iLength,
                         int *piWidth, int *piHeight, char sReason[]); // the logical screen's size from the header; the picture is RGBA 8-bit; allocates nothing
int GIF_TryDecodeInto(IMG_strctBytes mbufData, int iOffset, int iLength,
                      IMG_strctBytes mbufHistory, IMG_strctBytes mbufRestore,
                      IMG_strctBytes mbufGlobalPalette, IMG_strctBytes mbufLocalPalette, IMG_strctShorts mbufCodePrefix,
                      IMG_strctBytes mbufCodeFirst, IMG_strctBytes mbufCodeSuffix, IMG_strctBytes mbufEmitStack,
                      IMG_strctBuffer *imgOut, char sReason[]); // the first frame into the caller's picture of exactly the screen's shape; mbufRestore null makes one only if disposal 3 asks
int GIF_TryDecode(IMG_strctBytes mbufData, int iOffset, int iLength,
                  IMG_strctBuffer **ppImgOut, char sReason[]); // allocating cover over GIF_TryDecodeInto: the first frame as a new RGBA picture; later frames are not read
int GIF_TryMeasureDecodeFrames(IMG_strctBytes mbufData, int iOffset,
                               int iLength, int *piWidth, int *piHeight, int *piFrames, char sReason[]); // the screen's size and the frame count, the LZW data stepped over; allocates nothing
int GIF_TryDecodeFramesInto(IMG_strctBytes mbufData, int iOffset, int iLength,
                            IMG_strctBytes mbufCanvas, IMG_strctBytes mbufHistory,
                            IMG_strctBytes mbufRestore, IMG_strctBytes mbufGlobalPalette, IMG_strctBytes mbufLocalPalette,
                            IMG_strctShorts mbufCodePrefix, IMG_strctBytes mbufCodeFirst, IMG_strctBytes mbufCodeSuffix,
                            IMG_strctBytes mbufEmitStack, FRM_strctFrameSet *frmIo, char sReason[]);  // every frame into the caller's set of screen-shaped pictures and its delays, drawn on the caller's canvas; mbufRestore null makes one only if disposal 3 asks
int GIF_TryDecodeFrames(IMG_strctBytes mbufData, int iOffset, int iLength,
                        FRM_strctFrameSet **ppFrmOut, char sReason[]);                             // allocating cover over GIF_TryDecodeFramesInto: every frame, composited, in a new frame set with delays in ms
GIFOPT_strctEncodeOptions GIF_DefaultEncodeOptions(void);                                          // the null-options defaults, a fresh value: a full table, no dither, the frame set's loop count, AUTO transparency
int GIF_TryResolveTableSize(int iRequested, int *piEntriesOut, char sReason[]);                    // a requested 2..256 entries rounded up to a power of two
int GIF_TryClassifyAlpha(const IMG_strctBuffer *imgIn, int *pbHasHolesOut, char sReason[]);        // refuse partial alpha in an RGBA 8-bit picture; say whether any pixel is fully transparent
int GIF_TryResolveTransparency(int iRequested, int bHasHoles, int *pbReserveOut, char sReason[]);  // AUTO / NONE / RESERVE against the image; NONE refused when it has holes
int GIF_TryBuildExactPalette(const IMG_strctBuffer *imgIn, int iTableEntries, int bReserve,
                             uint8_t **ppTableOut, int *piColorCountOut, uint8_t **ppIndicesOut, int *pbTooManyOut,
                             char sReason[]); // allocating cover over GIF_TryBuildExactPaletteInto: a new RGB table and indices; only *pbTooManyOut sends the image to the quantiser
int GIF_TryBuildExactPaletteInto(const IMG_strctBuffer *imgIn, int iTableEntries, int bReserve,
                                 IMG_strctBytes mbufTable, IMG_strctBytes mbufIndices,
                                 GIF_strctEntries mbufSeen, int *piColorCountOut, int *pbTooManyOut,
                                 char sReason[]); // the same into the caller's table, indices and colors-seen map; allocates nothing
int GIF_EncodeInitLzw(GIFE_strctEncodeState *stateIo, BYTEW_strctWriter *bwOut,
                      int iMinCodeSize);                                                                             // ready a cleared state for one raster: the writer held, the pending buffer and dictionary kept if the caller's, else made
int GIF_ResetLzwDictionary(GIFE_strctEncodeState *stateIo);                                                          // the code width, the next code and the dictionary as a clear code leaves them; the buffers kept
int GIF_FlushLzwSubBlock(GIFE_strctEncodeState *stateIo);                                                            // write the pending bytes as one sub-block; nothing when none are pending
int GIF_PushLzwByte(GIFE_strctEncodeState *stateIo, int iByte);                                                      // hold one byte, writing the sub-block when it is full; FALSE when that write fails
int GIF_EmitLzwCode(GIFE_strctEncodeState *stateIo, int iCode);                                                      // one code at the current width, least significant bit first; FALSE when a write fails
int GIF_FinishLzwRaster(GIFE_strctEncodeState *stateIo);                                                             // pad the last byte, write the last sub-block and the chain's terminator
int GIF_TryEncodeLzwRaster(BYTEW_strctWriter *bwOut, IMG_strctBytes mbufIndices, int iMinCodeSize, char sReason[]);  // allocating cover over GIF_TryEncodeLzwRasterInto: a whole raster from the caller's indices; minimum code size 2..8; a refusal leaves the writer unfinished
int GIF_TryEncodeLzwRasterInto(BYTEW_strctWriter *bwOut, IMG_strctBytes mbufIndices, int iMinCodeSize, IMG_strctBytes mbufPending,
                               GIF_strctEntries mbufStrings, char sReason[]); // the same with the caller's pending sub-block and dictionary, each null to have it made
int GIF_WriteScreenDescriptor(BYTEW_strctWriter *bwOut, int iWidth, int iHeight,
                              int iTableEntries, IMG_strctBytes mbufTableIn);     // the GIF89a signature, the logical screen and the global RGB table
int GIF_WriteGraphicControl(BYTEW_strctWriter *bwOut, int iTransparentIndex);     // a still image's Graphic Control Extension: the transparent index, no delay or disposal
int GIF_WriteImageDescriptor(BYTEW_strctWriter *bwOut, int iWidth, int iHeight);  // a whole-screen, non-interlaced image descriptor with no local table
int GIF_QuantSwapPixels(IMG_strctBytes mbufIo, int iPixA, int iPixB);             // exchange two RGBA pixels in the quantiser's scratch copy
int GIF_QuantPartition(IMG_strctBytes mbufIo, int iLeft, int iRight, int iElt,
                       int iPivot); // one partition step on one axis, equals sent left and right in turn; the boundary, or -1 when refused
int GIF_QuantPartitionByMedian(IMG_strctBytes mbufIo, int iLeft, int iRight,
                               int iCom, int iNeededCenter); // put the pixel at iNeededCenter where a sort on one axis would, by a loop rather than recursion
int GIF_QuantPartitionByMean(IMG_strctBytes mbufIo, int iLeft, int iRight, int iCom,
                             int iNeededMean); // partition all but the range's last pixel around a given value; the split, or -1 when refused
int GIF_QuantSplitPalette(IMG_strctBytes mbufIo, int iOffset, int iNumPixels,
                          int iTreeNode, int iTreeLevel, int bForDither, GIFQ_strctQuantPalette *palIo); // build the palette and its tree by the median split, walked from an explicit stack
int GIF_FindClosestPaletteColor(GIFQ_strctQuantPalette *palIn, int iRed, int iGreen, int iBlue,
                                int *piBestInd, int *piBestDiff, int iTreeRoot); // improve the running best by the tree's approximate search; makes the palette's search stack on first use
int GIF_TryBuildQuantPalette(const IMG_strctBuffer *imgIn, int iTableEntries, int bReserve,
                             int bDither, GIFQ_strctQuantPalette **ppPalOut, char sReason[]); // allocating cover over GIF_TryBuildQuantPaletteInto: a new adaptive palette over the drawn pixels
int GIF_TryBuildQuantPaletteInto(const IMG_strctBuffer *imgIn, int iTableEntries, int bReserve,
                                 int bDither, GIFQ_strctQuantPalette *palIo, IMG_strctBytes mbufScratch,
                                 char sReason[]); // the same into the caller's record (vectors the caller's or made) and scratch, four bytes a pixel or more
int GIF_QuantiseThreshold(const IMG_strctBuffer *imgIn, GIFQ_strctQuantPalette *palIn,
                          IMG_strctBytes mbufIndicesOut); // each pixel mapped on its own into the caller's indices; holes name the reserved index
int GIF_QuantiseDither(const IMG_strctBuffer *imgIn, GIFQ_strctQuantPalette *palIn,
                       IMG_strctBytes mbufIndicesOut); // allocating cover over GIF_QuantiseDitherInto: Floyd-Steinberg into the caller's indices
int GIF_QuantiseDitherInto(const IMG_strctBuffer *imgIn, GIFQ_strctQuantPalette *palIn,
                           IMG_strctBytes mbufIndicesOut, IMG_strctInts mbufWork); // the same with the caller's working buffer, four ints a pixel or more
int GIF_DiffuseError(IMG_strctInts mbufQuantIo, int iPixels, int iTarget, int iRedErr,
                     int iGreenErr, int iBlueErr, int iWeight); // add one weighted share of an error to a pixel, held to 0..GIF_DITHER_CEILING; a target past the image's end is skipped
int GIF_TryQuantiseToPalette(const IMG_strctBuffer *imgIn, int iTableEntries, int bReserve,
                             int bDither, uint8_t **ppTableOut, uint8_t **ppIndicesOut, char sReason[]);                                                              // allocating cover over GIF_TryQuantiseToPaletteInto: a new adaptive RGB table and every pixel's index in it
int GIF_TryQuantiseToPaletteInto(const IMG_strctBuffer *imgIn, int iTableEntries, int bReserve,
                                 int bDither, IMG_strctBytes mbufTable, IMG_strctBytes mbufIndices,
                                 IMG_strctBytes mbufScratch, IMG_strctInts mbufWork,
                                 IMG_strctBytes mbufPaletteTables, IMG_strctInts mbufSearch,
                                 char sReason[]);                                      // the same into the caller's table, indices, scratch, dither ints and fixed tables; allocates nothing
uint8_t *GIF_BuildQuantTable(const GIFQ_strctQuantPalette *palIn, int iTableEntries);  // allocating cover over GIF_TryFillQuantTable: a new wire-form RGB table, the caller's to free; null when refused
int GIF_TryFillQuantTable(const GIFQ_strctQuantPalette *palIn, int iTableEntries,
                          IMG_strctBytes mbufTable);                                             // the same RGB wire bytes into the caller's buffer, entries * 3 or more
int GIF_TryEncodeSizes(const IMG_strctBuffer *imgIn, const GIFOPT_strctEncodeOptions *optIn,
                       int *piOutputBytes, int *piIndexBytes, int *piRgbaBytes, int *piScratchBytes,
                       int *piWorkInts, char sReason[]); // every refusal; the output bound and the image-sized buffers GIF_TryEncodeInto needs (0 where unused)
int GIF_TryEncodeInto(const IMG_strctBuffer *imgIn, const GIFOPT_strctEncodeOptions *optIn,
                      IMG_strctBytes mbufRgba, IMG_strctBytes mbufIndices,
                      IMG_strctBytes mbufScratch, IMG_strctInts mbufWork,
                      IMG_strctBytes mbufTables, GIF_strctEntries mbufSeen, GIF_strctEntries mbufDictionary,
                      IMG_strctInts mbufSearch, IMG_strctBytes mbufOut, int iOutOffset,
                      int iOutCapacity, int *piWritten, int *pbOverflow, char sReason[]); // one still GIF into the caller's output window with the caller's buffers; allocates nothing
int GIF_TryEncode(const IMG_strctBuffer *imgIn, const GIFOPT_strctEncodeOptions *optIn,
                  uint8_t **ppOut, int *piOutLength, char sReason[]); // allocating cover over GIF_TryEncodeInto: a new still GIF, the caller's to free; the exact palette first
int GIF_TryStackFrames(const FRM_strctFrameSet *frmIn, IMG_strctBuffer **ppImgOut,
                       char sReason[]);                  // allocating cover over GIF_TryStackFramesInto: a new RGBA picture of every frame in order, for choosing one palette
int GIF_TryStackFramesInto(const FRM_strctFrameSet *frmIn, IMG_strctBytes mbufStack,
                           IMG_strctBuffer *imgViewOut, char sReason[]);  // the frames end to end in the caller's buffer, described as one picture h x N tall over that buffer
int GIF_CanDeltaEncode(const FRM_strctFrameSet *frmIn);                   // whether no pixel goes opaque to transparent between frames, the loop's restart included; FALSE too for a refused set
int GIF_FindChangedBounds(IMG_strctBytes mbufPrevIn, IMG_strctBytes mbufThisIo, int iWidth, int iHeight, int iTransparent, int *piLeftOut, int *piTopOut,
                          int *piRightOut, int *piBottomOut, int *pbAnyOut);  // the smallest rectangle of changed indices; unchanged ones rewritten to iTransparent when it is 0 or more; TRUE once compared
int GIF_WriteLoopExtension(BYTEW_strctWriter *bwOut, int iLoopCount);         // the NETSCAPE2.0 extension carrying the loop count's low sixteen bits; 0 plays forever
int GIF_WriteFrameControl(BYTEW_strctWriter *bwOut, int iDelayMs, int iDisposal,
                          int iTransparentIndex); // a frame's Graphic Control Extension: delay (ms, a multiple of ten the caller has checked), disposal, transparency
int GIF_WriteFrameDescriptor(BYTEW_strctWriter *bwOut, int iLeft, int iTop, int iWidth,
                             int iHeight); // a non-interlaced image descriptor for the given rectangle, with no local table
uint8_t *GIF_CropIndices(IMG_strctBytes mbufIn, int iStride, int iLeft,
                         int iTop, int iWidth, int iHeight); // allocating cover over GIF_TryCropIndicesInto: the rectangle's indices in a new array, the caller's to free; null when refused
int GIF_TryCropIndicesInto(IMG_strctBytes mbufIn, int iStride, int iLeft,
                           int iTop, int iWidth, int iHeight, IMG_strctBytes mbufOut);       // the same rectangle into the caller's buffer, width x height or more
int GIF_TryCheckFrames(const FRM_strctFrameSet *frmIn, int *pbHasHolesOut, char sReason[]);  // every frame 8-bit RGBA with binary alpha and a delay GIF can carry; whether any has a hole
uint8_t **GIF_SliceFrameIndices(IMG_strctBytes mbufAllIn, int iFrames,
                                int iPixels); // a new list of new per-frame index rows, the caller's to free (every row, then the list)
int GIF_TryQuantiseFrames(const FRM_strctFrameSet *frmIn, const IMG_strctBuffer *imgStackIn,
                          int iTableEntries, int bReserve, int bDither, uint8_t **ppTableOut, uint8_t ***pppFramesOut,
                          char sReason[]); // allocating cover over GIF_TryQuantiseFramesInto: a new RGB table and index rows, each frame mapped, and dithered, on its own
int GIF_TryQuantiseFramesInto(const FRM_strctFrameSet *frmIn, const IMG_strctBuffer *imgStackIn,
                              int iTableEntries, int bReserve, int bDither, IMG_strctBytes mbufTable,
                              uint8_t *const ppFramesIo[], int iFramesLength, int iFrameIndexLength,
                              IMG_strctBytes mbufScratch, IMG_strctInts mbufWork,
                              IMG_strctBytes mbufPaletteTables, IMG_strctInts mbufSearch,
                              char sReason[]); // the same into the caller's table, rows, scratch, one frame's dither ints and fixed tables; allocates nothing
int GIF_TryWriteOneFrame(BYTEW_strctWriter *bwOut, const FRM_strctFrameSet *frmIn,
                         uint8_t *const ppFramesIo[], int iFramesLength, int iFramePixels, IMG_strctBytes mbufPrevIn, int iFrame, int iWidth, int iHeight, int bDelta, int bReserve,
                         int iMinCodeSize, char sReason[]); // allocating cover over GIF_TryWriteOneFrameInto: one frame's control, descriptor and raster; a delta rewrites the frame's unchanged indices
int GIF_TryWriteOneFrameInto(BYTEW_strctWriter *bwOut, const FRM_strctFrameSet *frmIn,
                             uint8_t *const ppFramesIo[], int iFramesLength, int iFramePixels, IMG_strctBytes mbufPrevIn, int iFrame, int iWidth, int iHeight, int bDelta, int bReserve,
                             int iMinCodeSize, IMG_strctBytes mbufCrop, IMG_strctBytes mbufPending, GIF_strctEntries mbufStrings, char sReason[]); // the same with the caller's crop and LZW buffers, each null to have it made
int GIF_TryEncodeFramesSizes(const FRM_strctFrameSet *frmIn, const GIFOPT_strctEncodeOptions *optIn,
                             int *piOutputBytes, int *piStackBytes, int *piIndexBytes, int *piScratchBytes,
                             int *piWorkInts, int *piFrameBytes, char sReason[]); // every refusal; the output bound and the buffers GIF_TryEncodeFramesInto needs (0 where unused)
int GIF_TryEncodeFramesInto(const FRM_strctFrameSet *frmIn, const GIFOPT_strctEncodeOptions *optIn,
                            IMG_strctBytes mbufStack, IMG_strctBytes mbufIndices,
                            uint8_t *ppRows[], int iRowsLength, IMG_strctBytes mbufScratch,
                            IMG_strctInts mbufWork, uint8_t arrCrop[], uint8_t arrSourceA[], uint8_t arrSourceB[],
                            int iFrameLength, IMG_strctBytes mbufTables, GIF_strctEntries mbufSeen, GIF_strctEntries mbufDictionary, IMG_strctInts mbufSearch, IMG_strctBytes mbufOut,
                            int iOutOffset, int iOutCapacity, int *piWritten, int *pbOverflow, char sReason[]); // an animation into the caller's output window with the caller's buffers; allocates nothing
int GIF_TryEncodeFrames(const FRM_strctFrameSet *frmIn, const GIFOPT_strctEncodeOptions *optIn,
                        uint8_t **ppOut, int *piOutLength, char sReason[]); // allocating cover over GIF_TryEncodeFramesInto: a new animated GIF, the caller's to free; one global table, delta frames when they can be

/* The three state records' set-up and release -- documentation table.  An    */
/* Init clears a record and frees nothing, so a record still owning buffers   */
/* is released first; a Release is harmless on a cleared record.              */
void GIFS_Init(GIFS_strctDecodeState *state);       // clear a decode state before its first use
void GIFS_Release(GIFS_strctDecodeState *state);    // free the vectors the state made, leave the caller's, clear the record
void GIFE_Init(GIFE_strctEncodeState *state);       // clear an LZW encoder state before its first use
void GIFE_Release(GIFE_strctEncodeState *state);    // free the pending buffer and dictionary when owned; the writer is never the state's
void GIFQ_Init(GIFQ_strctQuantPalette *pal);        // clear a palette record before its first use
void GIFQ_Release(GIFQ_strctQuantPalette **ppPal);  // free the owned vectors, and the record when the builder made it; *ppPal left null

#endif
