/*------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                       */
/* Copyright (c) 2026 B. C. Services                                      */
/*                                                                        */
/* Dual-licensed at the recipient's choice -- see LICENSE in              */
/* this folder for the full terms of both licences.                       */
/* GPL-2.0 full text in GPL-2.0.txt.                                      */
/*------------------------------------------------------------------------*/
/* JpegCodec.h -- JPEG records, bit I/O, container and pixel codec API.   */

/* The guard lets a translation unit include this header more than once safely. */
#ifndef JPEG_JPEGCODEC_H
#define JPEG_JPEGCODEC_H

/* ImageBuffer.h for the picture record, ByteReader.h for the decoder's byte   */
/* reader, and ByteWriter.h for the encoder's: its bit writer sinks into a     */
/* byte writer.                                                                */
#include "../Core/ImageBuffer.h"
#include "../Core/ByteReader.h"
#include "../Core/ByteWriter.h"

/*----------------------------------------------------------------------------*/
/* JPEGC_strctComponent:                                                      */
/* One color component as the frame header declares it.  A grayscale          */
/* image has one, a color image three, and a CMYK or YCCK image four.         */
/*                                                                            */
/* THE SAMPLING FACTORS ARE THE WHOLE REASON THIS TYPE EXISTS.  Every         */
/* component may be stored at a different resolution -- that is what          */
/* chroma subsampling IS -- and the factors are RELATIVE, not absolute.       */
/* A 4:2:0 image has luma at h=2,v=2 and both chroma at h=1,v=1, which        */
/* means chroma is stored at half width and half height.  Nothing in the      */
/* file states "4:2:0"; that name is a reading of these four numbers.         */
/*----------------------------------------------------------------------------*/

typedef struct JPEGC_strctComponent
{
    int JPEGC_iId;                            // component identifier byte from SOF; 1,2,3 by convention but not by rule
    int JPEGC_iHorizontalFactor;              // 1 to 4; relative horizontal sampling
    int JPEGC_iVerticalFactor;                // 1 to 4; relative vertical sampling
    int JPEGC_iQuantTable;                    // 0 to 3; which DQT table dequantises this component
} JPEGC_strctComponent;

/*----------------------------------------------------------------------------*/
/* JPEGH_strctHeader:                                                         */
/* Everything the container layer learns about a file, which is               */
/* everything needed to decide whether to decode it and how much memory       */
/* that would take.                                                           */
/*----------------------------------------------------------------------------*/

typedef struct JPEGH_strctHeader
{
    /*------------------------------------------------------------------------*/
    /* Straight from the frame header (SOF).                                  */
    /*------------------------------------------------------------------------*/

    int JPEGH_iWidth;                        // pixels across, at least 1
    int JPEGH_iHeight;                       // pixel rows, at least 1
    int JPEGH_iPrecision;                    // bits per sample; only 8 is supported
    int JPEGH_iComponentCount;               // 1 grayscale, 3 color, 4 CMYK or YCCK
    int JPEGH_bProgressive;                  // true when the frame marker was SOF2

    JPEGC_strctComponent ** JPEGH_ppComponents;      // exactly JPEGH_iComponentCount entries

    /*------------------------------------------------------------------------*/
    /* Derived from the sampling factors.  Pure header arithmetic, kept       */
    /* here because every later stage needs it and the derivation is a        */
    /* small thing that is easy to get subtly wrong.                          */
    /*------------------------------------------------------------------------*/

    int JPEGH_iMaxHorizontalFactor;           // largest h across the components
    int JPEGH_iMaxVerticalFactor;             // largest v across the components
    int JPEGH_iMcuWidth;                      // pixels across one MCU: max h times 8
    int JPEGH_iMcuHeight;                     // pixel rows in one MCU: max v times 8
    int JPEGH_iMcuCountX;                     // MCUs across the image, rounded up
    int JPEGH_iMcuCountY;                     // MCU rows in the image, rounded up

    /*------------------------------------------------------------------------*/
    /* Gathered from the other header segments.                               */
    /*------------------------------------------------------------------------*/

    int JPEGH_iRestartInterval;              // MCUs between RSTn markers; 0 means none (no DRI)
    int JPEGH_bHasJfif;                      // an APP0 segment tagged "JFIF\0" was seen
    int JPEGH_iAdobeTransform;               // Adobe APP14 color transform: -1 none, else its byte as read (0, 1 and 2 the codes in use)
    int JPEGH_iRgbComponentIds;              // of a 3-component frame, how many components are named 'R', 'G', 'B' in that order

    /* What the record holds and who frees it -- documentation table. */
    int JPEGH_iComponentsLength;  // entries the component array holds; a parsed header's equals JPEGH_iComponentCount
    int JPEGH_bOwnComponents;     // TRUE: the codec made the component array and its records, and the release frees them
    int JPEGH_bOwnRecord;         // TRUE only for a record the codec made itself
} JPEGH_strctHeader;

/*-------------------------------------------------------------------------------*/
/* JPEGS_strctScanHeader:                                                        */
/* What one SOS segment says: which components this scan carries, which          */
/* Huffman tables each of them uses, and which coefficients it covers.           */
/*                                                                               */
/* WHY THIS IS SEPARATE FROM JPEGH_strctHeader, which is the thing to understand */
/* before using either.  A frame header describes the IMAGE and there is         */
/* one of them.  A scan header describes ONE PASS over some of that              */
/* image's components, and a file may contain many -- a progressive JPEG         */
/* is nothing but a stack of scans over the same coefficients.  So the           */
/* per-component quantisation table lives on JPEGC_strctComponent, where it      */
/* belongs to the frame, while the DC and AC HUFFMAN table indices live          */
/* here, because a later scan may legitimately use different ones for the        */
/* same component.  Putting the Huffman indices on JPEGC_strctComponent would    */
/* work for every baseline file, where each component sits in one scan, and      */
/* quietly break on a progressive one that gives a component different tables    */
/* in different scans.                                                           */
/*                                                                               */
/* JPEGS_piComponentIndex IS AN INDIRECTION AND NOT A COMPONENT ID.  SOS         */
/* names components by the id byte SOF gave them, which is conventionally        */
/* 1, 2, 3 but is not required to be; this array holds the INDEX into            */
/* JPEGH_strctHeader.JPEGH_ppComponents that each id resolved to, in the order   */
/* the scan interleaves them.  Confusing the id with the index is the            */
/* classic way to decode a file whose components are numbered oddly into         */
/* color-swapped rubbish.                                                        */
/*-------------------------------------------------------------------------------*/

typedef struct JPEGS_strctScanHeader
{
    int JPEGS_iComponentCount;     // 1 to 4; how many components this scan carries
    int * JPEGS_piComponentIndex;  // per scanned component: index into JPEGH_ppComponents, in interleave order
    int * JPEGS_piDcTable;         // per scanned component: which of the four DC Huffman tables it uses
    int * JPEGS_piAcTable;         // per scanned component: which of the four AC Huffman tables it uses

    /*------------------------------------------------------------------------*/
    /* The spectral selection and successive approximation, which are         */
    /* meaningful only for progressive scans.  A baseline scan must give      */
    /* Ss 0 and Ah and Al 0, and is refused otherwise; its Se is tolerated    */
    /* at any value and forced to 63, as stb forces it.  Those three bytes    */
    /* -- Ss, Se, and Ah and Al packed into one -- are where a progressive    */
    /* file wearing a baseline frame marker gives itself away, so they are    */
    /* validated rather than skipped.                                         */
    /*------------------------------------------------------------------------*/

    int JPEGS_iSpectralStart;                 // Ss: first coefficient in zig-zag order this scan codes
    int JPEGS_iSpectralEnd;                   // Se: last one; 63 for a baseline scan
    int JPEGS_iApproxHigh;                    // Ah: the bit position the previous scan for these coefficients stopped at
    int JPEGS_iApproxLow;                     // Al: the bit position this scan codes down to

    /* What the record holds and who frees it -- documentation table. */
    int JPEGS_iVectorsLength;  // entries each of the three arrays holds
    int JPEGS_bOwnVectors;     // TRUE: the codec made all three arrays (even when a set-up stopped part way), and the release frees them
    int JPEGS_bOwnRecord;      // TRUE only for a record the codec made itself
} JPEGS_strctScanHeader;

/*----------------------------------------------------------------------------*/
/* JPEGCS_strctCoefficientStore:                                              */
/* One component's coefficients for a whole frame: every 8x8 block's 64       */
/* samples in one run of memory, and one byte per block saying whether a      */
/* scan has decoded it.                                                       */
/*                                                                            */
/* THE DECODED BYTE IS THE WHOLE REASON THIS IS MORE THAN AN ARRAY.  A        */
/* baseline file cut short, or a component's grid wider than the scans        */
/* that reached it, leaves blocks no scan ever coded, and such a block        */
/* must leave its rectangle of the plane at 0.  An all-zero coefficient       */
/* block is NOT the same thing: its inverse transform is mid-grey (128).      */
/* So the plane builder transforms only the blocks whose byte is set.  A      */
/* progressive frame decodes every block (a block no scan wrote holds         */
/* real, zero coefficients), so its store has every byte set.                 */
/*                                                                            */
/* THE ROOM IS MCU-ALIGNED, THE GRID IS THE SCAN's.  The storage holds the    */
/* component's MCU-aligned blocks -- the MCU count across times its h,        */
/* and down times its v -- the larger of the two shapes a scan can give       */
/* it.  JPEGCS_iBlocksX / _iBlocksY are the grid of the scan that supplied    */
/* the component: an interleaved scan walks the MCU-aligned grid, a           */
/* non-interleaved one the component's own (smaller) grid.  Block (x, y)      */
/* lives at ((y * JPEGCS_iBlocksX) + x) * 64 -- the grid's own stride.        */
/*                                                                            */
/* WHO FREES THE MEMORY.  A store's two arrays are either the caller's        */
/* (JPEGCS_bOwnStorage FALSE, never freed here) or made by the decoder when   */
/* it found them null (freed by JPEGCS_Release).  The record itself is plain  */
/* data, normally in an array on the caller's stack.                          */
/*----------------------------------------------------------------------------*/

typedef struct JPEGCS_strctCoefficientStore
{
    int16_t * JPEGCS_pCoefficients;  // the blocks, 64 samples each in natural order; dequantised except in a progressive frame before its end
    uint8_t * JPEGCS_pDecoded;       // one byte per block slot: nonzero when a scan has decoded that block
    int JPEGCS_iBlocksX;             // block columns of the supplying scan's grid, and the grid's stride; 0 until supplied
    int JPEGCS_iBlocksY;             // block rows of the supplying scan's grid; 0 until supplied
    int JPEGCS_bHave;                // TRUE once a scan has supplied this component; later scans of it are decoded and discarded

    /* The arrays' lengths and who frees them -- documentation table. */
    int JPEGCS_iCoefficientsLength;  // samples JPEGCS_pCoefficients holds (at least the MCU-aligned blocks x 64)
    int JPEGCS_iDecodedLength;       // bytes JPEGCS_pDecoded holds (at least the MCU-aligned block count)
    int JPEGCS_bOwnStorage;          // TRUE when both arrays were made by the decoder and JPEGCS_Release frees them
} JPEGCS_strctCoefficientStore;

/*----------------------------------------------------------------------------*/
/* JPEGPG_strctProgressiveState:                                              */
/* The coefficients of a whole progressive frame, plus the one piece of       */
/* entropy state that outlives a single block.                                */
/*                                                                            */
/* WHY THIS EXISTS AT ALL, AND IT IS THE WHOLE OF WHAT MAKES PROGRESSIVE      */
/* DIFFERENT.  A baseline scan codes every block once and completely, so      */
/* the coefficients can be a local that dies with the block.  A               */
/* progressive frame spreads the SAME coefficients over several scans --      */
/* one carries the DC, often at reduced precision, later ones add bands of    */
/* AC and extra low-order bits -- so the buffer has to belong to the FRAME    */
/* and every scan refines what the previous ones left.  That is the           */
/* structural change; the block decoders themselves are small.                */
/*                                                                            */
/* THE COEFFICIENTS HERE ARE RAW, NOT DEQUANTISED, which is the opposite      */
/* of the baseline path.  JPEG_TryDecodeBlock multiplies by the               */
/* quantisation table as it scatters, because it sees the block once and      */
/* is finished with it.  A progressive block is revisited, and                */
/* multiplying on the first visit would then have every later refinement      */
/* adding un-scaled bits to scaled ones.  So dequantisation moves to the      */
/* end, in Jpeg_DequantizeProgressive, once no scan can touch the block       */
/* again.  They ARE already in natural order -- the scatter through the       */
/* dezigzag table happens per coefficient as it is decoded, exactly as        */
/* baseline does it.                                                          */
/*                                                                            */
/* THE COEFFICIENTS LIVE IN THE CALLER's STORES, one per component (see       */
/* JPEGCS_strctCoefficientStore), which this state uses for the frame and     */
/* never frees.                                                               */
/*                                                                            */
/* EACH STORE's GRID IS MCU-ALIGNED FOR EVERY COMPONENT, EVEN THOUGH A        */
/* NON-INTERLEAVED SCAN MAY WALK FEWER BLOCKS THAN THAT.  A progressive file  */
/* can mix the two interleave modes over one buffer: a DC scan may            */
/* interleave its components, MCU-aligned, or not, while every AC scan is     */
/* per-component.  One buffer takes the larger shape, and a non-interleaved   */
/* scan walks its own smaller extent while indexing at the MCU-aligned        */
/* STRIDE.  Walking and striding by the same number is                        */
/* the classic way to decode a progressive file into a picture that           */
/* shears progressively further right the further down it goes.               */
/*                                                                            */
/* JPEGPG_iEobRun IS A COUNT OF BLOCKS, NOT OF COEFFICIENTS.  An              */
/* end-of-band run says "this band is empty in the next N blocks too",        */
/* so it is consumed one whole block at a time and legitimately spans         */
/* many of them.  It does NOT survive a restart marker or a scan              */
/* boundary -- both reset it, and forgetting that silently swallows the       */
/* first blocks after every restart.                                          */
/*----------------------------------------------------------------------------*/

typedef struct JPEGPG_strctProgressiveState
{
    JPEGCS_strctCoefficientStore * JPEGPG_pStores;  // the caller's, never freed here: one store per frame component, MCU-aligned, every block decoded; raw coefficients until the frame ends
    int JPEGPG_iEobRun;                             // blocks still covered by the current end-of-band run; 0 when none

    /* The stores' count and who frees the record -- documentation table. */
    int JPEGPG_iStoresLength;  // stores JPEGPG_pStores holds (the frame's component count)
    int JPEGPG_bOwnRecord;     // TRUE only for a record the codec made itself; the stores are never this record's to free
} JPEGPG_strctProgressiveState;

/*----------------------------------------------------------------------------*/
/* JPEGRS_strctResamplerState:                                                */
/* Everything one component needs while its rows are being upsampled to       */
/* the image's full size.                                                     */
/*                                                                            */
/* WHY THIS IS STATE AND NOT ARGUMENTS.  Upsampling is not a per-row          */
/* function of the row: producing output row j needs to know WHICH source     */
/* rows straddle it and WHICH of the two is nearer, and that walks            */
/* forward at a different rate for every component -- a 4:2:0 chroma          */
/* plane advances one source row for every two output rows, while luma        */
/* advances one for one.  The counters below are that walk.                   */
/*                                                                            */
/* JPEGRS_iYStep IS A PHASE, NOT A POSITION.  It counts 0, 1, ... up to       */
/* JPEGRS_iVs-1 and then wraps, and its value decides which of the two        */
/* source rows is the near one.  Starting it at vs >> 1 rather than at        */
/* zero is deliberate and is stb's choice: it centres the output              */
/* rows between the source rows instead of aligning them to the top,          */
/* which is what stops a subsampled image drifting half a chroma row          */
/* upward against its luma.                                                   */
/*----------------------------------------------------------------------------*/

typedef struct JPEGRS_strctResamplerState
{
    int JPEGRS_iHs;                // horizontal expansion: h_max / this component's h
    int JPEGRS_iVs;                // vertical expansion: v_max / this component's v
    int JPEGRS_iYStep;             // phase within the vertical expansion, 0 to Vs-1
    int JPEGRS_iYPos;              // the source row line1 points at; it counts on past the last row, where line1 stays
    int JPEGRS_iLine0;             // offset of the first of the two straddling source rows
    int JPEGRS_iLine1;             // offset of the second
    int JPEGRS_iWidthLores;        // this component's own width in samples, before expansion
    int JPEGRS_iHeightLores;       // and its own height, which bounds the row walk
    int JPEGRS_iStride;            // samples per row of the component's plane
    int JPEGRS_iKind;              // which resampler: one of JPEG_RESAMPLE_*
    uint8_t * JPEGRS_pLineBuffer;  // scratch for one expanded row

    /* The line buffer's length and who frees what -- documentation table. */
    int JPEGRS_iLineBufferLength;  // bytes the line buffer holds
    int JPEGRS_bOwnLineBuffer;     // TRUE: the codec made the line buffer and the release frees it; FALSE: the caller's, never freed here
    int JPEGRS_bOwnRecord;         // TRUE only for a record the codec made itself
} JPEGRS_strctResamplerState;

/*----------------------------------------------------------------------------*/
/* JPEGHT_strctHuffmanTable:                                                  */
/* One Huffman table, in the decode-ready form stb builds rather than in      */
/* the form DHT stores.                                                       */
/*                                                                            */
/* DHT STORES A HISTOGRAM, NOT A TREE, and that is the thing to               */
/* understand about this type.  The segment gives sixteen counts -- how       */
/* many codes are one bit long, how many are two bits long, and so on --      */
/* followed by the symbol values in code order.  The CODES THEMSELVES         */
/* ARE NOT STORED because they are completely determined by the counts:       */
/* the specification's algorithm assigns them canonically, shortest           */
/* first, incrementing and shifting left at each length.  So the table        */
/* has to be RECONSTRUCTED on load, which is what                             */
/* Jpeg_TryBuildHuffmanTable does.                                            */
/*                                                                            */
/* JPEGHT_pFastAc IS A SECOND ACCELERATOR AND IT IS NOT THE SAME THING        */
/* AS JPEGHT_pFast.  The plain fast table turns a peek at the next nine       */
/* bits into a SYMBOL INDEX; the values array supplies the symbol.            */
/* In an AC scan a symbol is only half the work: the                          */
/* symbol names a run length and a magnitude WIDTH, and the coefficient       */
/* itself is the next few bits after the code.  The fast-AC table folds       */
/* both halves into one lookup, so the common case -- a short code with a     */
/* small coefficient -- costs one array read and no bit-by-bit walking at     */
/* all.  Each entry packs three things, or is zero when the pair does not     */
/* fit in nine bits and the slow path must run:                               */
/*                                                                            */
/*     bits 15..8  the signed coefficient, already sign-extended, -128..127   */
/*     bits  7..4  the run of zero coefficients that precedes it, 0..15       */
/*     bits  3..0  total bits to consume: code length plus magnitude bits     */
/*                                                                            */
/* Built only for AC tables, so it is NULL on a DC table and a decoder        */
/* that consults it on one has confused its table classes.                    */
/*----------------------------------------------------------------------------*/

typedef struct JPEGHT_strctHuffmanTable
{
    uint16_t * JPEGHT_pFast;      // JPEG_HUFFMAN_FAST_SIZE entries: symbol index 0..255, or JPEG_HUFFMAN_NOT_FAST (256) for "not accelerated"
    int * JPEGHT_piCode;          // the canonical code for each symbol, in DHT order
    uint8_t * JPEGHT_pValues;     // the symbol values, straight from DHT
    uint8_t * JPEGHT_pSize;       // code length in bits for each symbol; a 0 terminator follows the last
    uint32_t * JPEGHT_puMaxCode;  // per length 1..16: first code too large for that length, pre-shifted to bit 16
    int * JPEGHT_piDelta;         // per length 1..16: add to a code to get its symbol index
    int JPEGHT_iSymbolCount;      // how many symbols the table defines, 0 to 256
    int16_t * JPEGHT_pFastAc;     // AC TABLES ONLY: see the note above.  Null on a DC table.

    /* The arrays' lengths and who frees them -- documentation table. */
    int JPEGHT_iFastLength;     // entries the fast table holds (JPEG_HUFFMAN_FAST_SIZE)
    int JPEGHT_iCodeLength;     // entries the code array holds
    int JPEGHT_iValuesLength;   // entries the values array holds
    int JPEGHT_iSizeLength;     // entries the size array holds, its 0 terminator included
    int JPEGHT_iMaxCodeLength;  // entries the max-code array holds, its sentinel included
    int JPEGHT_iDeltaLength;    // entries the delta array holds
    int JPEGHT_iFastAcLength;   // entries the fast-AC table holds; 0 on a DC table
    int JPEGHT_bOwnArrays;      // TRUE: the codec made all seven arrays (even when a build stopped part way), and the release frees them
    int JPEGHT_bOwnRecord;      // TRUE only for a record the codec made itself
} JPEGHT_strctHuffmanTable;

/*----------------------------------------------------------------------------*/
/* JPEGTS_strctTableStore:                                                    */
/* Storage the segment parsers fill in place of allocating: room for the      */
/* four quantisation tables and for the eight Huffman tables -- their         */
/* records and every array of each -- and for the frame header a SOF fills    */
/* (its record, component records and their pointer array) and the scan       */
/* header an SOS fills (its record and three per-component vectors).  A       */
/* header pointer left null makes that header the old way, allocated.         */
/*                                                                            */
/* THE SCAN RECORD IS ONE, REBUILT FOR EACH SCAN: a later scan's SOS fills    */
/* the same record the first scan's did, as a DHT redefinition rebuilds its   */
/* table, so a caller holding the first scan's header holds the last one      */
/* read once the later-scan walks return.                                     */
/*                                                                            */
/* A SLOT STAYS NULL UNTIL ITS SEGMENT DEFINES IT, store or no store: the     */
/* parsers point a DQT slot at its row here, and a DHT slot at its record     */
/* here, only when the file defines that table, so "a scan needs a table      */
/* the file never defined" is still told by the slot.  A redefinition         */
/* rebuilds the same record over the same arrays.  Every array is the         */
/* store's (JPEGHT_bOwnArrays FALSE), so nothing a parser puts here is        */
/* freed by a release.                                                        */
/*                                                                            */
/* Each pointer holds its table count times one table's size, the sizes       */
/* the JPEG_DECODE_* constants name.                                          */
/*----------------------------------------------------------------------------*/

typedef struct JPEGTS_strctTableStore
{
    int * JPEGTS_piQuant;                         // 4 tables x 64 ints, natural order
    JPEGHT_strctHuffmanTable * JPEGTS_pHuffman;   // 8 records, DC tables 0-3 then AC tables 0-3
    uint16_t * JPEGTS_pFast;                      // 8 x JPEG_HUFFMAN_FAST_SIZE: each table's plain fast lookup
    int16_t * JPEGTS_pFastAc;                     // 8 x JPEG_HUFFMAN_FAST_SIZE: each table's fast-AC lookup (unused by a DC table)
    int * JPEGTS_piCode;                          // 8 x 256: each table's canonical codes
    uint8_t * JPEGTS_pValues;                     // 8 x 256: each table's symbol values
    uint8_t * JPEGTS_pSize;                       // 8 x 257: each table's code lengths and terminator
    uint32_t * JPEGTS_puMaxCode;                  // 8 x 18: each table's per-length bounds and sentinel
    int * JPEGTS_piDelta;                         // 8 x 17: each table's per-length offsets
    JPEGH_strctHeader * JPEGTS_pFrame;            // one: the frame header record a SOF fills, or null to allocate it
    JPEGC_strctComponent * JPEGTS_pComponents;    // JPEG_DECODE_COMPONENTS: the frame's component records
    JPEGC_strctComponent ** JPEGTS_ppComponents;  // JPEG_DECODE_COMPONENTS: the pointer array the header holds, one per record
    JPEGS_strctScanHeader * JPEGTS_pScan;         // one: the scan header record every SOS fills, or null to allocate each
    int * JPEGTS_piScanVectors;                   // JPEG_DECODE_SCAN_INTS: the scan's component indices, DC selectors, AC selectors, a run each
} JPEGTS_strctTableStore;

/*----------------------------------------------------------------------------*/
/* JPEGBR_strctBitReader:                                                     */
/* The entropy-coded bit stream: a sliding 32-bit window over the bytes       */
/* between SOS and the next marker, and the four ways a JPEG decoder          */
/* takes bits out of it.                                                      */
/*                                                                            */
/* Transcoded from stb_image.h v2.30 (commit 2c980bb5): the buffer refill     */
/* from stbi__grow_buffer_unsafe, the Huffman walk from                       */
/* stbi__jpeg_huff_decode, and the three bit-taking calls from                */
/* stbi__extend_receive, stbi__jpeg_get_bits and stbi__jpeg_get_bit.          */
/*                                                                            */
/* WHY THE WINDOW IS LEFT-ALIGNED, because nothing else here makes sense      */
/* until that is clear.  Incoming bytes are packed into the TOP of a          */
/* 32-bit register and consumed from the top downward, so the next bit to     */
/* be read is always bit 31.  That is what lets a Huffman code of unknown     */
/* length be compared against a table without shifting first -- the           */
/* comparison value is pre-shifted to match instead, once, when the table     */
/* is built.  A right-aligned buffer would need a shift per candidate         */
/* length on every symbol.                                                    */
/*                                                                            */
/* TWO BYTES ARE NOT DATA, AND BOTH MATTER:                                   */
/*                                                                            */
/*   0xFF 0x00  a STUFFED literal.  Entropy data can produce a 0xFF byte,     */
/*              which would otherwise look like the start of a marker, so     */
/*              the encoder writes a zero after it.  The 0xFF is data;        */
/*              the 0x00 is not and is dropped.                               */
/*   0xFF <m>   a real MARKER, where m is neither 0x00 nor 0xFF.  The         */
/*              entropy stream has ended.  Both bytes are taken from the      */
/*              source, the value is REMEMBERED in JPEGBR_iMarker for the     */
/*              caller, and the reader stalls: future refill bytes are        */
/*              zero until a reset, and buffered real bits remain readable.   */
/*                                                                            */
/* THE STALL IS NOT AN ERROR AND MUST NOT BE MADE ONE.  A JPEG's last         */
/* entropy byte is padded with one-bits and the marker follows                */
/* immediately, so the final MCU of a perfectly good file routinely asks      */
/* for bits that are not there.  Refusing at that point would reject          */
/* files that stb reads, so a read past a marker -- a lookahead or a          */
/* consuming read alike -- takes zero bits, as stb's does; a scan cut         */
/* short at a marker therefore decodes its remaining reads as zeroes.  What   */
/* IS an error here is running out of BYTES without ever meeting a marker,    */
/* which means the file was cut short -- and the two are distinguished here,  */
/* which stb does not do.                                                     */
/*----------------------------------------------------------------------------*/

typedef struct JPEGBR_strctBitReader
{
    /*------------------------------------------------------------------------*/
    /* State: plain fields, as IMG_strctBuffer and the rest of this           */
    /* library's records have them.                                           */
    /*------------------------------------------------------------------------*/

    BYTER_strctReader * JPEGBR_brSource;  // the bytes of the entropy segment
    uint32_t JPEGBR_uCodeBuffer;          // the window; next bit to read is bit 31
    int JPEGBR_iCodeBits;                 // how many of the window's bits are loaded, real or padding
    int JPEGBR_iRealBits;                 // how many of those came from actual file bytes
    int JPEGBR_iMarker;                   // the marker that ended the stream, or JPEG_MARKER_NONE
    int JPEGBR_bStalled;                  // true after a marker or byte exhaustion; future refill bytes are zero
    int JPEGBR_bTruncated;                // true if the BYTES ran out with no marker -- a broken file

    /*------------------------------------------------------------------------*/
    /* WHY THERE ARE TWO BIT COUNTS, which is not in the source.              */
    /*                                                                        */
    /* On byte exhaustion the refill tops the window up past 24 bits,         */
    /* padding with zeroes.  That means a read never SEES the shortage -- it  */
    /* asks for eight bits, the window has thirty-two, and it is handed       */
    /* padding as though it were data.  stb's refill does not tell the cases  */
    /* apart: its byte source returns zeroes past the end, and the refill     */
    /* takes them as data.                                                    */
    /*                                                                        */
    /* Counting the REAL bits separately makes them distinguishable: a        */
    /* request that reaches past them, in a stream that never met a           */
    /* marker, is reading a file that was cut short and says so.  In a        */
    /* stream that DID meet a marker the same request is read as the          */
    /* encoder's padding, as stb reads it -- usually that is what it is,      */
    /* though the reader cannot prove it, and a scan cut short just before    */
    /* a marker reads on as zero bits too -- which is why the refusal is      */
    /* conditioned on truncation and not on the shortfall.                    */
    /*------------------------------------------------------------------------*/
} JPEGBR_strctBitReader;

/*----------------------------------------------------------------------------*/
/* JPEGOPT_strctEncodeOptions:                                                */
/* What a caller may ask of JPEG_TryEncode.  A null options argument is       */
/* legal and means the defaults, as this library has no overloads to          */
/* carry optional arguments.                                                  */
/*----------------------------------------------------------------------------*/

typedef struct JPEGOPT_strctEncodeOptions
{
    int JPEGOPT_iQuality;                     // 1 to 100 on libjpeg's scale for Annex K tables; 0 means the default
    int JPEGOPT_iSubsampling;                 // JPEG_SUBSAMPLE_444 / _422 / _420
} JPEGOPT_strctEncodeOptions;

/*----------------------------------------------------------------------------*/
/* JPEGET_strctEncoderTables:                                                 */
/* One component class's expanded Huffman codes -- DC and AC, code and        */
/* length per symbol.                                                         */
/*                                                                            */
/* WHY A TYPE RATHER THAN FOUR ARGUMENTS OR A BOOLEAN.  The block coder       */
/* needs four parallel arrays and they are only ever used as a set, so        */
/* passing them individually is four chances to hand it a luma DC table       */
/* beside a chroma AC one -- a file that decodes to plausible rubbish in      */
/* the color planes alone.  A boolean `bChroma` would be worse still:         */
/* it hides a lookup inside the callee and makes the call site say            */
/* nothing about which tables are in play.  A named pair says it at the       */
/* call site, so a mismatch would have to be written there to happen.         */
/*----------------------------------------------------------------------------*/

typedef struct JPEGET_strctEncoderTables
{
    int * JPEGET_piDcCode;                   // DC symbol -> code bits
    int * JPEGET_piDcSize;                   // DC symbol -> code length; 0 means the table defines none
    int * JPEGET_piAcCode;                   // AC symbol -> code bits
    int * JPEGET_piAcSize;                   // AC symbol -> code length; 0 means the table defines none

    /* The arrays' length and who frees what -- documentation table. */
    int JPEGET_iArraysLength;  // entries each of the four arrays holds: one per possible symbol
    int JPEGET_bOwnArrays;     // TRUE: the codec made all four arrays, and the release frees them
    int JPEGET_bOwnRecord;     // TRUE only for a record the codec made itself
} JPEGET_strctEncoderTables;

/*-------------------------------------------------------------------------------*/
/* JPEGBW_strctBitWriter:                                                        */
/* The entropy stream's bit sink: packs codes MSB first and stuffs the           */
/* zero byte that a literal 0xFF requires.                                       */
/*                                                                               */
/* IT IS THE MIRROR OF JPEGBR_strctBitReader AND IS DELIBERATELY NOT ITS INVERSE */
/* IN CODE.  The reader keeps a left-aligned 32-bit window so a code of          */
/* unknown length can be compared without shifting; a writer always KNOWS        */
/* the length it is emitting, so it needs no window at all -- just an            */
/* accumulator and a count.                                                      */
/*                                                                               */
/* BYTE STUFFING IS THE PART THAT MUST NOT BE FORGOTTEN.  Any 0xFF that          */
/* falls out of the entropy stream has to be followed by a literal 0x00,         */
/* because 0xFF begins a marker everywhere else in the format.  Omitting         */
/* it produces a file that decodes correctly right up to the first 0xFF          */
/* byte.                                                                         */
/*                                                                               */
/* THE FLUSH PADS WITH ONE-BITS, not zeroes.  The standard assigns no symbol     */
/* a code word of all one-bits, so a segment's padding of ones cannot be read    */
/* as a valid code -- as libjpeg-turbo's jchuff.c states it; T.81 itself is      */
/* not opened here.                                                              */
/*                                                                               */
/* WHOLE CODES AT A TIME, AND BYTES IN RUNS.  A code goes into the accumulator   */
/* in one shift, not a bit at a time, and the bytes it completes gather in a     */
/* stage inside this record; the stage goes to the sink in ONE append when it    */
/* nears full, and at the flush.  So the sink's room is checked once a run of a  */
/* few hundred bytes rather than once a byte -- the entropy coder calls this     */
/* for every code and every coefficient's bits, so the per-bit loop and the      */
/* per-byte append were its largest cost after the arithmetic.  The bytes are    */
/* the same either way; only WHEN they reach the sink changes, which is why the  */
/* flush is the one point at which the sink holds them all.  The stage is part   */
/* of the record, so the writer allocates nothing.                               */
/*-------------------------------------------------------------------------------*/

/* The stage's size and its headroom -- documentation table.  One             */
/* JPEGBW_WriteBits takes at most 32 bits, which with the seven a byte can    */
/* leave pending complete at most four bytes, each of which can be 0xFF and   */
/* carry its stuffed zero: eight.                                             */
#define JPEGBW_STAGE_BYTES (512)             // bytes gathered in the record before they go to the sink in one append
#define JPEGBW_STAGE_HEADROOM (8)            // the most bytes one JPEGBW_WriteBits can add to the stage
#define JPEGBW_CHUNK_BITS (16)               // bits taken into the accumulator at most this many at a time, so pending bits plus a chunk fit 32

typedef struct JPEGBW_strctBitWriter
{
    BYTEW_strctWriter * JPEGBW_bwSink;                  // where finished bytes go; the caller's writer, never freed here
    uint32_t JPEGBW_uAccumulator;                       // the bits not yet whole, right-aligned; fewer than eight between calls
    int JPEGBW_iBitCount;                               // how many of them there are
    uint8_t JPEGBW_arrStage[JPEGBW_STAGE_BYTES];        // finished bytes, stuffing included, not yet in the sink
    int JPEGBW_iStageCount;                             // how many of them there are
} JPEGBW_strctBitWriter;

/*----------------------------------------------------------------------------*/
/* MARKERS.  Only the second byte is given; every one of these is             */
/* preceded by 0xFF in the file.                                              */
/*                                                                            */
/* THE VALUES ARE NOT ARBITRARY and the groupings matter more than            */
/* the individual numbers.  0xC0 to 0xCF are the frame and table              */
/* markers, with 0xC4 (DHT), 0xC8 (reserved) and 0xCC (DAC) carved            */
/* out of the run; everything else in that range is a START OF FRAME          */
/* whose low bits say which compression the frame uses.  That is why          */
/* JPEG_IsUnsupportedFrame tests a range rather than a list -- the whole      */
/* run, less the three supported frames and the three carve-outs -- and why   */
/* the refusals in JpegCodec.c can name the exact coding a file asked for.    */
/*----------------------------------------------------------------------------*/

#define JPEG_MARKER_SOI 0xD8                                  // start of image; two bytes, no segment
#define JPEG_MARKER_EOI 0xD9                                  // end of image; two bytes, no segment
#define JPEG_MARKER_SOS 0xDA                                  // start of scan; entropy-coded data follows the segment
#define JPEG_MARKER_DQT 0xDB                                  // define quantisation table(s)
#define JPEG_MARKER_DNL 0xDC                                  // define number of lines; the deferred-height form
#define JPEG_MARKER_DRI 0xDD                                  // define restart interval
#define JPEG_MARKER_DHT 0xC4                                  // define Huffman table(s)
#define JPEG_MARKER_DAC 0xCC                                  // define arithmetic coding conditioning -- not supported
#define JPEG_MARKER_COM 0xFE                                  // comment
#define JPEG_MARKER_TEM 0x01                                  // temporary private use; two bytes, no segment
#define JPEG_MARKER_SOF0 0xC0                                 // baseline DCT, Huffman
#define JPEG_MARKER_SOF1 0xC1                                 // extended sequential DCT, Huffman
#define JPEG_MARKER_SOF2 0xC2                                 // progressive DCT, Huffman
#define JPEG_MARKER_APP0 0xE0                                 // first of the sixteen application segments
#define JPEG_MARKER_APP14 0xEE                                // the Adobe one, which carries the color transform
#define JPEG_MARKER_APP15 0xEF                                // last of the sixteen
#define JPEG_MARKER_RST0 0xD0                                 // first of the eight restart markers; two bytes, no segment
#define JPEG_MARKER_RST7 0xD7                                 // last of the eight

/*----------------------------------------------------------------------------*/
/* The two bytes that are never markers.                                      */
/*                                                                            */
/* 0xFF00 is a STUFFED BYTE -- inside entropy-coded data a literal            */
/* 0xFF is written as 0xFF 0x00 so it cannot be mistaken for a                */
/* marker -- and 0xFFFF is fill.  Neither ends a marker scan.                 */
/*----------------------------------------------------------------------------*/

#define JPEG_MARKER_STUFF 0x00                                // 0xFF 0x00 is a literal 0xFF in entropy data
#define JPEG_MARKER_FILL 0xFF                                 // a run of 0xFF before a marker is legal padding
#define JPEG_MARKER_NONE -1                                   // no marker found; not a value the file can hold

/*----------------------------------------------------------------------------*/
/* THE FAST HUFFMAN TABLE'S WIDTH.                                            */
/*                                                                            */
/* Transcoded from stb's FAST_BITS.  The idea is that most Huffman            */
/* codes in a real JPEG are short, so a direct-mapped table indexed           */
/* by the next nine bits resolves them in one lookup and only the             */
/* long codes need the bit-by-bit walk.  Nine is stb's figure.                */
/*                                                                            */
/* THE ENTRIES ARE SIXTEEN BITS, NOT stb's EIGHT, so the                      */
/* not-accelerated flag can sit outside every symbol index.  A table          */
/* defines up to 256 symbols, indices 0 to 255, so an eight-bit entry         */
/* has no value left for the flag.  stb uses 255, so in stb a table           */
/* of all 256 symbols whose last one has a short code -- legal, if no         */
/* encoder writes it -- stores that symbol as the flag, and the slow          */
/* walk, which starts past the fast width, never meets its code: the          */
/* symbol decodes as another.  With the flag at 256 every symbol is           */
/* stored as itself.  The table is 1 KiB per Huffman table.                   */
/*                                                                            */
/* THIS TABLE IS BUILT AT DHT TIME, not when the bit reader first             */
/* needs it, because it is a pure function of that segment.                   */
/*                                                                            */
/* PUBLIC because JPEGBR_strctBitReader indexes the fast table and            */
/* compares against the not-accelerated flag.                                 */
/*----------------------------------------------------------------------------*/

#define JPEG_HUFFMAN_FAST_BITS 9                              // number of leading entropy bits selecting a fast-table entry
#define JPEG_HUFFMAN_FAST_SIZE (1 << JPEG_HUFFMAN_FAST_BITS)  // one entry per fast prefix
#define JPEG_HUFFMAN_NOT_FAST 256                             // the "walk it the slow way" flag in the fast table, one past the last symbol index

/* The table store's sizes (JPEGTS_strctTableStore): one table's share of   */
/* each array, times the table count, so a caller can make the store.       */
#define JPEG_DECODE_QUANT_TABLES 4                                                   // DQT's Tq is two bits: four quantisation tables
#define JPEG_DECODE_HUFF_TABLES 8                                                    // four DC and four AC Huffman tables
#define JPEG_DECODE_QUANT_INTS (JPEG_DECODE_QUANT_TABLES * 64)                       // JPEGTS_piQuant: every quantisation table's 64 ints
#define JPEG_DECODE_FAST_ENTRIES (JPEG_DECODE_HUFF_TABLES * JPEG_HUFFMAN_FAST_SIZE)  // JPEGTS_pFast and JPEGTS_pFastAc: every table's fast lookup
#define JPEG_DECODE_CODE_INTS (JPEG_DECODE_HUFF_TABLES * 256)                        // JPEGTS_piCode: every table's 256 canonical codes
#define JPEG_DECODE_VALUE_BYTES (JPEG_DECODE_HUFF_TABLES * 256)                      // JPEGTS_pValues: every table's 256 symbol values
#define JPEG_DECODE_SIZE_BYTES (JPEG_DECODE_HUFF_TABLES * 257)                       // JPEGTS_pSize: every table's 256 code lengths and terminator
#define JPEG_DECODE_MAXCODE_WORDS (JPEG_DECODE_HUFF_TABLES * 18)                     // JPEGTS_puMaxCode: every table's 18 per-length bounds (the sixteen lengths plus two, the parser's own extent)
#define JPEG_DECODE_DELTA_INTS (JPEG_DECODE_HUFF_TABLES * 17)                        // JPEGTS_piDelta: every table's 17 per-length offsets (the sixteen lengths plus one, the parser's own extent)
#define JPEG_DECODE_COMPONENTS 4                                                     // JPEGTS_pComponents / _ppComponents: a frame's most components (CMYK and YCCK carry four)
#define JPEG_DECODE_SCAN_INTS (3 * JPEG_DECODE_COMPONENTS)                           // JPEGTS_piScanVectors: a scan's three per-component vectors, a run of four each

/*----------------------------------------------------------------------------*/
/* The encoder's quality limits and its chroma subsampling modes.             */
/*----------------------------------------------------------------------------*/

#define JPEG_QUALITY_MIN 1                                    // heaviest quantisation the scaler will produce
#define JPEG_QUALITY_MAX 100                                  // no quantisation beyond rounding
#define JPEG_QUALITY_DEFAULT 90                               // what JPEG_DefaultEncodeOptions returns

/*----------------------------------------------------------------------------*/
/* THE SPECIFICATION'S ANNEX K TABLES, read by the encoder in JpegCodec.c:    */
/* its quantisation scaling and the DHT segment it writes.  They live here    */
/* as static constants: a file that does not read them gets no copy in        */
/* the executable, and the compiler's unused-constant warning does not apply  */
/* to a header's definitions.                                                 */
/*                                                                            */
/* Table K.1, the luminance quantisation table, and K.2, the chrominance one, */
/* are in NATURAL (row-major) order, as libjpeg uses them at quality 50.  The */
/* chrominance table suppresses color detail -- the eye resolves brightness   */
/* far better than color, so its high frequencies sit at 99.                  */
/*                                                                            */
/* Tables K.3 to K.6, the Huffman tables: BITS[i] is how many codes have      */
/* length i+1; VALS lists the symbols in increasing code order -- what a DHT  */
/* segment carries.  They match stb_image_write.h's tables (2c980bb5, lines   */
/* 1400 to 1466), less the LEADING ZERO BYTE stb's BITS arrays carry: the     */
/* arrays here are the sixteen real counts.                                   */
/*----------------------------------------------------------------------------*/
static const int JPEG_arrQuantLumaBase[] =
{
    16, 11, 10, 16,  24,  40,  51,  61,           // the top row: vertical frequency 0, horizontal rising to the right
    12, 12, 14, 19,  26,  58,  60,  55,
    14, 13, 16, 24,  40,  57,  69,  56,
    14, 17, 22, 29,  51,  87,  80,  62,
    18, 22, 37, 56,  68, 109, 103,  77,
    24, 35, 55, 64,  81, 104, 113,  92,
    49, 64, 78, 87, 103, 121, 120, 101,
    72, 92, 95, 98, 112, 100, 103,  99            // the bottom row: the highest vertical frequency
};

static const uint8_t JPEG_arrDcLumaBits[] =
{
    0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0
};

static const uint8_t JPEG_arrDcLumaVals[] =
{
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11          // DC categories, in code order
};

static const uint8_t JPEG_arrAcLumaBits[] =
{
    0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7D
};

static const uint8_t JPEG_arrAcLumaVals[] =
{
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12,
    0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07,
    0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xA1, 0x08,
    0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0,
    0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0A, 0x16,
    0x17, 0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28,
    0x29, 0x2A, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39,
    0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
    0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
    0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
    0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79,
    0x7A, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
    0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98,
    0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7,
    0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6,
    0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5,
    0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4,
    0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2,
    0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA,
    0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8,
    0xF9, 0xFA
};

static const int JPEG_arrQuantChromaBase[] =
{
    17, 18, 24, 47, 99, 99, 99, 99,
    18, 21, 26, 66, 99, 99, 99, 99,
    24, 26, 56, 99, 99, 99, 99, 99,
    47, 66, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99
};

static const uint8_t JPEG_arrDcChromaBits[] =
{
    0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0
};

static const uint8_t JPEG_arrDcChromaVals[] =
{
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11
};

static const uint8_t JPEG_arrAcChromaBits[] =
{
    0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77
};

static const uint8_t JPEG_arrAcChromaVals[] =
{
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21,
    0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71,
    0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91,
    0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33, 0x52, 0xF0,
    0x15, 0x62, 0x72, 0xD1, 0x0A, 0x16, 0x24, 0x34,
    0xE1, 0x25, 0xF1, 0x17, 0x18, 0x19, 0x1A, 0x26,
    0x27, 0x28, 0x29, 0x2A, 0x35, 0x36, 0x37, 0x38,
    0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48,
    0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58,
    0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68,
    0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78,
    0x79, 0x7A, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
    0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96,
    0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5,
    0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4,
    0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3,
    0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2,
    0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA,
    0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9,
    0xEA, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8,
    0xF9, 0xFA
};

#define JPEG_SUBSAMPLE_444 0                                  // no chroma subsampling; chroma planes are full size
#define JPEG_SUBSAMPLE_422 1                                  // chroma halved horizontally
#define JPEG_SUBSAMPLE_420 2                                  // chroma halved both ways

/* The encoded output's provable bound -- documentation table.  An output      */
/* buffer of JPEG_ENCODE_HEADER_BOUND plus JPEG_ENCODE_BLOCK_BOUND bytes for   */
/* every 8 x 8 block always holds the file (JPEG_TryEncodeSizes states it).    */
#define JPEG_ENCODE_BLOCK_BOUND 432    // bytes an 8x8 block can code to at most: 64 x (16 + 11) bits, doubled for 0xFF stuffing
#define JPEG_ENCODE_HEADER_BOUND 1024  // bytes the markers and tables take at most (about 625 for color), with headroom

/* The public functions -- a documentation table.  A record the caller makes    */
/* is emptied by its Init before anything is attached to it, Init never runs    */
/* over a record that still owns memory, and a record that owns memory is       */
/* never copied by value.  A Release takes a NULL or already-released           */
/* pointer and never frees the caller's.  The image, the options and the        */
/* file's bytes stay the caller's; a decoded image is freed with IMG_Release    */
/* and encoded bytes with free().  A reason or output buffer must not           */
/* overlap the file's bytes.  An output pointer must be empty on entry --       */
/* free an earlier result first.  A table slot keeps what was parsed into it;   */
/* a later definition of the same table replaces it -- a quantisation row is    */
/* overwritten in place, a Huffman table freed or, where a table store holds    */
/* it, rebuilt in place -- and any view of the old one goes with it.  The       */
/* scan and transform helpers trust fully parsed, consistent header and table   */
/* records, and a caller-made record is emptied before buffers are lent to      */
/* it.  The quantisation slots number four, the Huffman slots eight.  A bit     */
/* writer refused part-way leaves partial bits and bytes: abandon it and its    */
/* sink rather than writing again.  C cannot see how long a caller's buffer     */
/* is, so the lengths given with it are trusted.                                */
int JPEGBR_Init(JPEGBR_strctBitReader *brd, BYTER_strctReader *brSource);  // bind the caller's bit-reader record to the caller's byte reader, never freed here
void JPEGBR_Reset(JPEGBR_strctBitReader *brd);                             // discard buffered bits and marker stall; retain the truncation flag
int JPEGBR_TryDecodeHuffman(JPEGBR_strctBitReader *brd, JPEGHT_strctHuffmanTable *tblIn,
                            int *piSymbolOut, char sReason[]);                                        // consume one Huffman symbol or report a decode failure
int JPEGBR_TryReceiveExtend(JPEGBR_strctBitReader *brd, int iBits, int *piValueOut, char sReason[]);  // consume zero to fifteen bits with JPEG's coefficient sign rule
int JPEGBR_TryGetBits(JPEGBR_strctBitReader *brd, int iBits, int *piValueOut, char sReason[]);        // consume zero to sixteen unsigned raw bits
int JPEGBR_TryGetBit(JPEGBR_strctBitReader *brd, int *pbValueOut, char sReason[]);                    // consume one bit into the supplied integer flag
void JPEGBR_PeekFast(JPEGBR_strctBitReader *brd, int *piPrefixOut);                                   // look at the next nine bits without spending them; a refill may read on in the file
void JPEGBR_TopUp(JPEGBR_strctBitReader *brd);                                                        // refill, noting a marker met, without spending bits
int JPEGBR_TrySpendBits(JPEGBR_strctBitReader *brd, int iBits, char sReason[]);                       // spend the bits a fast-AC entry counted; a shortfall is refused only in a truncated file
int JPEGBW_Init(JPEGBW_strctBitWriter *bwr, BYTEW_strctWriter *bwSink);                               // bind the caller's bit-writer record to the caller's byte sink, never freed here
int JPEGBW_WriteBits(JPEGBW_strctBitWriter *bwr, int iValue, int iCount);                             // append low value bits MSB first, whole bytes staged and stuffed, the stage appended to the sink in runs
int JPEGBW_Flush(JPEGBW_strctBitWriter *bwr);                                                         // pad a partial byte with ones and append every staged byte to the sink
int JPEG_TryReadHeader(IMG_strctBytes mbufData, int iOffset, int iLength,
                       JPEGH_strctHeader **ppHdrOut, char sReason[]); // read the frame header (made here, freed with JPEGH_Release) without decoding pixels
int JPEG_TryWalkToFrameHeader(BYTER_strctReader *brIo, int *arrQuantIo[],
                              JPEGHT_strctHuffmanTable *arrHuffIo[], JPEGTS_strctTableStore *tsIo,
                              JPEGH_strctHeader **ppHdrOut, char sReason[]);        // walk to the frame header, made here; the tables met are kept in the slots given
int JPEG_TryReadMarker(BYTER_strctReader *brIo, int *piMarkerOut, char sReason[]);  // consume a marker including preceding fill bytes
int JPEG_TryDecodeBlock(JPEGBR_strctBitReader *brdIo, JPEGHT_strctHuffmanTable *tblDc,
                        JPEGHT_strctHuffmanTable *tblAc, IMG_strctInts mbufDequant, IMG_strctInts mbufDcPredIo, int iComponent, IMG_strctShorts mbufBlockOut,
                        char sReason[]); // decode one baseline block into caller storage with explicit extents
int JPEG_TryDecodeBlockProgDc(JPEGBR_strctBitReader *brdIo, JPEGHT_strctHuffmanTable *tblDc,
                              IMG_strctInts mbufDcPredIo, int iComponent, JPEGS_strctScanHeader *schIn,
                              IMG_strctShorts mbufBlockIo, char sReason[]); // refine one progressive DC block using the supplied scan state
int JPEG_TryDecodeBlockProgAc(JPEGBR_strctBitReader *brdIo, JPEGHT_strctHuffmanTable *tblAc,
                              JPEGS_strctScanHeader *schIn, JPEGPG_strctProgressiveState *pgIo, IMG_strctShorts mbufBlockIo, char sReason[]); // refine one progressive AC band and its cross-block EOB run
int JPEG_TryWalkToScan(BYTER_strctReader *brIo, JPEGH_strctHeader *hdrIo, int *arrQuantIo[],
                       JPEGHT_strctHuffmanTable *arrHuffIo[], JPEGTS_strctTableStore *tsIo,
                       JPEGS_strctScanHeader **ppSchOut, char sReason[]); // read the next scan header (made here) and the segments before it
int JPEG_TryDecodeScanBlocks(BYTER_strctReader *brIo, JPEGH_strctHeader *hdrIn,
                             JPEGS_strctScanHeader *schIn, int *arrQuantIn[], JPEGHT_strctHuffmanTable *arrHuffIn[],
                             JPEGCS_strctCoefficientStore arrStoresIo[], int *piMarkerOut,
                             char sReason[]); // decode one baseline scan into the frame's component stores; a component already supplied is decoded and discarded
int JPEG_TryReadLaterScans(BYTER_strctReader *brIo, JPEGH_strctHeader *hdrIn, int *arrQuantIo[],
                           JPEGHT_strctHuffmanTable *arrHuffIo[], JPEGTS_strctTableStore *tsIo, int iMarkerIn,
                           JPEGCS_strctCoefficientStore arrStoresIo[], char sReason[]); // fill the stores no scan has supplied yet, with stb's tolerance of a damaged tail
int JPEG_TryDecodeScanProgressive(BYTER_strctReader *brIo, JPEGH_strctHeader *hdrIn,
                                  JPEGS_strctScanHeader *schIn, JPEGHT_strctHuffmanTable *arrHuffIn[],
                                  JPEGPG_strctProgressiveState *pgIo, int *piMarkerOut, char sReason[]); // apply one scan to the caller's progressive state
int JPEG_TryDecodeProgressiveFrame(BYTER_strctReader *brIo, JPEGH_strctHeader *hdrIn,
                                   JPEGS_strctScanHeader *schFirst, int *arrQuantIo[], JPEGHT_strctHuffmanTable *arrHuffIo[],
                                   JPEGTS_strctTableStore *tsIo, JPEGCS_strctCoefficientStore arrStoresIo[], char sReason[]);  // refine the frame's stores over every scan reached, then dequantise them
int JPEG_IdctBlock(IMG_strctShorts mbufBlockIn, IMG_strctBytes mbufPlaneIo, int iOffset, int iStride);                         // inverse-transform one block into a plane span, both lengths checked
const uint8_t * JPEG_ResampleRow1(IMG_strctBytes mbufOutIo, int iOutOffset,
                                  IMG_strctBytes mbufNear, int iNearOffset, IMG_strctBytes mbufFar, int iFarOffset, int iWidth, int iStep, int *piResultOffset); // return the near row itself, uncopied, and its offset
const uint8_t * JPEG_ResampleRowV2(IMG_strctBytes mbufOutIo, int iOutOffset,
                                   IMG_strctBytes mbufNear, int iNearOffset, IMG_strctBytes mbufFar, int iFarOffset, int iWidth, int iStep, int *piResultOffset); // return the output row after vertical interpolation
const uint8_t * JPEG_ResampleRowH2(IMG_strctBytes mbufOutIo, int iOutOffset,
                                   IMG_strctBytes mbufNear, int iNearOffset, IMG_strctBytes mbufFar, int iFarOffset, int iWidth, int iStep, int *piResultOffset); // return the output row after horizontal interpolation
const uint8_t * JPEG_ResampleRowHV2(IMG_strctBytes mbufOutIo, int iOutOffset,
                                    IMG_strctBytes mbufNear, int iNearOffset, IMG_strctBytes mbufFar, int iFarOffset, int iWidth, int iStep, int *piResultOffset); // return the output row after interpolation in both directions
const uint8_t * JPEG_ResampleRowGeneric(IMG_strctBytes mbufOutIo, int iOutOffset,
                                        IMG_strctBytes mbufNear, int iNearOffset, IMG_strctBytes mbufFar, int iFarOffset, int iWidth, int iStep, int *piResultOffset); // return the output row after whole-factor nearest-neighbour expansion
int JPEG_TryMeasureDecode(IMG_strctBytes mbufData, int iOffset, int iLength,
                          int *piWidthOut, int *piHeightOut, int *piChannelsOut, int *piCoefficientsOut,
                          int *piDecodedOut, int *piPlaneBytesOut, int *piLineBytesOut, char sReason[]); // the decode's buffer form, first half: the picture's shape and every working buffer's size, from the frame header
int JPEG_TryDecodeInto(IMG_strctBytes mbufData, int iOffset, int iLength,
                       IMG_strctBuffer *imgIo, IMG_strctShorts mbufCoefficients, IMG_strctBytes mbufDecoded,
                       IMG_strctBytes mbufPlanes, IMG_strctBytes mbufLines, IMG_strctUShorts mbufFast,
                       IMG_strctShorts mbufFastAc, IMG_strctInts mbufCodes, IMG_strctBytes mbufValues,
                       IMG_strctBytes mbufSizes, char sReason[]); // the decode's buffer form, second half: into the caller's exact-shape picture with the caller's working buffers
int JPEG_TryDecode(IMG_strctBytes mbufData, int iOffset, int iLength,
                   IMG_strctBuffer **ppImgOut, char sReason[]);         // decode a supported JPEG into a new image, freed with IMG_Release
int JPEG_IsStartOfFrame(int iMarker);                                   // identify SOF0, SOF1 and SOF2, the supported frame markers
int JPEG_IsUnsupportedFrame(int iMarker);                               // identify every other frame marker: the range less its three supported frames and three carve-outs
int JPEG_IsRestart(int iMarker);                                        // identify one of the eight consecutive RSTn marker values
char * JPEG_MarkerToText(int iMarker, char sTextOut[], int iTextSize);  // write a marker's name into the caller's buffer and return the buffer
JPEGOPT_strctEncodeOptions JPEG_DefaultEncodeOptions(void);             // return the default quality and subsampling as a value
int JPEG_TryEncodeSizes(const IMG_strctBuffer *imgIn, const JPEGOPT_strctEncodeOptions *optIn,
                        int *piPlaneBytesOut, int *piChromaBytesOut, int *piOutputBytesOut, char sReason[]); // the buffer form's sizes: each full plane, each reduced chroma plane, an output that always suffices
int JPEG_TryEncodeInto(const IMG_strctBuffer *imgIn, const JPEGOPT_strctEncodeOptions *optIn,
                       IMG_strctBytes mbufFullY, IMG_strctBytes mbufFullCb, IMG_strctBytes mbufFullCr, IMG_strctBytes mbufCb, IMG_strctBytes mbufCr, IMG_strctBytes mbufOut, int iOutOffset, int iOutCapacity, int *piOutLengthOut, int *pbOverflowOut, char sReason[]);  // encode into the caller's buffers, the file into the output window; a window too small is refused with *pbOverflowOut set
/* The NEON self-checks, DEBUG builds only: a test of a NEON build's   */
/* vector stages on the device, compiled into no release build.        */
#if defined(DEBUG) && DEBUG
int JPEG_CheckNeon(int iBlocks);  // the NEON DCT against the scalar code on iBlocks test blocks: the blocks that differed, or -1 with no NEON DCT built
int JPEG_CheckNeonColor(void);    // the NEON color conversion against the scalar code on every RGB triple: the pixels that differed, -1 with no NEON color stage, -2 out of memory
int JPEG_CheckNeonQuant(void);    // the NEON quantiser against the scalar code on every divisor and coefficient: the blocks that differed, or -1 with no NEON quantiser
int JPEG_CheckNeonLoad(void);     // the NEON block loader against the scalar loader on every interior block of a test plane: the blocks that differed, or -1 with no NEON loader
int JPEG_CheckNeonDown(void);     // the NEON 2 x 2 reduction against the scalar one on planes 1..40 x 1..9: the planes that differed, or -1 with no NEON reduction
#endif
int JPEG_TryEncode(const IMG_strctBuffer *imgIn, const JPEGOPT_strctEncodeOptions *optIn,
                   uint8_t **ppOut, int *piLengthOut, char sReason[]); // the cover: encode the image into new bytes, the caller's to free(), and their length

/* Each record's Init and Release -- a documentation table.  Init only    */
/* empties; Release frees only what the record's own flags say it made.   */
void JPEGH_Init(JPEGH_strctHeader *state);                                                 // empty the record: every field zero; the parser sets the fields it fills
void JPEGH_Release(JPEGH_strctHeader **ppState);                                           // free what the record made, and the record if made here; NULL the pointer
void JPEGS_Init(JPEGS_strctScanHeader *state);                                             // empty the record: every field zero
void JPEGS_Release(JPEGS_strctScanHeader **ppState);                                       // free what the record made, and the record if made here; NULL the pointer
void JPEGPG_Init(JPEGPG_strctProgressiveState *state);                                     // empty the record: every field zero
void JPEGPG_Release(JPEGPG_strctProgressiveState **ppState);                               // free the record if made here, never the caller's stores; NULL the pointer
void JPEGCS_Init(JPEGCS_strctCoefficientStore *store);                                     // set an empty store: no storage, no grid, not supplied
void JPEGCS_Release(JPEGCS_strctCoefficientStore *store);                                  // free the storage only when the decoder made it, then set the store empty
void JPEGRS_Init(JPEGRS_strctResamplerState *state);                                       // empty the record: every field zero
void JPEGRS_Release(JPEGRS_strctResamplerState **ppState);                                 // free what the record made, and the record if made here; NULL the pointer
void JPEGHT_Init(JPEGHT_strctHuffmanTable *state);                                         // empty the record: every field zero
void JPEGHT_Release(JPEGHT_strctHuffmanTable **ppState);                                   // free what the record made, and the record if made here; NULL the pointer
void JPEGET_Init(JPEGET_strctEncoderTables *state);                                        // empty the record: every field zero
void JPEGET_Release(JPEGET_strctEncoderTables **ppState);                                  // free what the record made, and the record if made here; NULL the pointer
void JPEG_ReleaseScanBlocks(JPEGCS_strctCoefficientStore arrStoresIo[], int iComponents);  // release each component's store (JPEGCS_Release) up to the given count

#endif
