/*-----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                            */
/* Copyright (c) 2026 B. C. Services                                           */
/*                                                                             */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for   */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.         */
/*-----------------------------------------------------------------------------*/
/* JpegCodec.c -- JPEG decode and encode                          (JPEG_)      */
/*-----------------------------------------------------------------------------*/
/* Transcoded from stb_image.h v2.30 (nothings/stb, commit 2c980bb5), the      */
/* JPEG decode path at lines 1914 to 4090.  Structure and variable roles are   */
/* kept so this file can be diffed against its source when it misbehaves;      */
/* naming and commentary are this library's own.                               */
/*                                                                             */
/* stb is dual-licensed MIT / public domain, either of which permits its use   */
/* under this file's MIT OR GPL-2.0-or-later.                                  */
/*-----------------------------------------------------------------------------*/
/* FOUR DELIBERATE DEVIATIONS FROM stb ARE NUMBERED HERE: THE FIRST TWO ARE    */
/* libjpeg-turbo's, THE THIRD IS ADOBE's AND, BUT FOR ONE CODE,                */
/* libjpeg-turbo's, AND THE FOURTH MENDS A COLLISION IN stb's OWN TABLE.       */
/* Smaller departures -- in the entropy reader's checks, the error handling    */
/* and the saturation -- are stated where they occur.                          */
/*                                                                             */
/*   1. THE LAST COLUMN OF JPEG_ResampleRowH2.  stb's horizontal chroma        */
/*      upsampler ends its row with                                            */
/*                                                                             */
/*          out[2*(w-1)] = (3 * in[w-2] + in[w-1] + 2) >> 2                    */
/*                                                                             */
/*      weighting the FARTHER of the two samples by three.  Every other        */
/*      output in the same function -- the first column and both halves of     */
/*      every interior pair -- weights the NEARER one, so the file             */
/*      contradicts itself at exactly one place.  This library writes          */
/*                                                                             */
/*          out[2*(w-1)] = (3 * in[w-1] + in[w-2] + 1) >> 2                    */
/*                                                                             */
/*      which is libjpeg-turbo 3.1.4's h2v1_fancy_upsample (src/jdsample.c).   */
/*                                                                             */
/* IT IS WRONG RATHER THAN MERELY DIFFERENT, by this file's judgement.  A      */
/* chroma filter is not prescribed by T.81, so two decoders may legitimately   */
/* disagree -- but stb's form flattens a steadily rising input where it        */
/* should keep rising, weighting the wrong neighbour at the row's end.  On     */
/* {0, 100, 200} it yields                                                     */
/*                                                                             */
/*      0, 25, 75, 125, 125, 200      stb -- the fifth sample stalls at 125    */
/*      0, 25, 75, 125, 175, 200      libjpeg, and this file                   */
/*                                                                             */
/* row_hv_2 (the 4:2:0 path) has no such slip: it copies each end's vertical   */
/* blend rather than using a special formula.                                  */
/*                                                                             */
/*   2. THE INTERIOR ROUNDING BIAS.  libjpeg adds 1 to the LEFT output of      */
/*      each interpolated pair and 2 to the RIGHT, so a value landing exactly  */
/*      halfway rounds DOWN at even output positions and UP at odd ones --     */
/*      its own comment calls that "a simple ordered dither pattern".  stb     */
/*      adds 2 to both.                                                        */
/*                                                                             */
/* THE SECOND ONE WAS SETTLED BY COMPARISON, NOT BY LINEAGE.  Against 30 4:2:2 */
/* reference images, the worst single sample against GDI+ came to (as found;   */
/* not re-run here):                                                           */
/*                                                                             */
/*      stb, uniform +2               4 photographs    3 synthetics            */
/*      libjpeg, +1 even / +2 odd     3 photographs    1 synthetic             */
/*                                                                             */
/*   3. FOUR COMPONENTS ARE READ AS ADOBE's NOTE HAS THEM.  T.81 leaves color  */
/*      to the file format and JFIF covers one and three components only, so   */
/*      a four-component file's colors come from Adobe's APPE (APP14) marker,  */
/*      which records the color transform its encoder applied (Adobe           */
/*      Technical Note #5116, "Supporting the DCT Filters in PostScript Level  */
/*      2", 24 Nov 92, section 18).  Transform 2 is YCCK: the note's CMYK-to-  */
/*      YCCK is its RGB-to-YCC run on 255-C, 255-M and 255-Y with K passed     */
/*      through (section 13.1), so undoing the YCbCr step gives each channel's */
/*      complement back.  Transform 0 and an absent marker are read as CMYK    */
/*      here, applying no YCCK transform unless told to; section 13 is the     */
/*      recorded reference for that reading (as found).                        */
/*      stb reads every four-component file but transform 0 or 2 as YCbCr and  */
/*      drops the fourth channel.  ONE CODE PARTS FROM libjpeg-turbo: any      */
/*      other transform -- 1, or a code the note does not define -- is read    */
/*      as CMYK here, this codec's choice, where libjpeg-turbo warns and       */
/*      assumes YCCK (src/jdapimin.c, default_decompression_parms); the note   */
/*      says only that a decoder could refuse a code it cannot interpret       */
/*      (section 18).                                                          */
/*                                                                             */
/*   4. THE FAST HUFFMAN TABLE'S ENTRIES ARE SIXTEEN BITS, where stb's are     */
/*      eight with 255 as its "not accelerated" flag.  A table may define all  */
/*      256 symbols, and in stb the 256th, given a code short enough for the   */
/*      fast table, is stored as that flag and decodes as another symbol.      */
/*      Here the flag is 256, past every symbol index                          */
/*      (JPEG_HUFFMAN_NOT_FAST), so every symbol is stored as itself.          */
/*                                                                             */
/* A TRANSCRIBED FILE KEEPS ITS SOURCE'S STRUCTURE so it can be diffed         */
/* against that source when it misbehaves, so a deliberate divergence from     */
/* the declared lineage is recorded here rather than absorbed quietly.  The    */
/* authority for the first two is libjpeg-turbo tag 3.1.4, commit e352b02f,    */
/* its src/jdsample.c; for the third, the note above and the same tag's        */
/* src/jdapimin.c and src/jdcolor.c (ycck_cmyk_convert, whose C = 255 - R and  */
/* K passed through are the note's) -- each read as a reference, never copied  */
/* from; for the fourth, stb's own stbi__build_huffman and its fast table.     */
/*-----------------------------------------------------------------------------*/
/* WHAT THIS FILE DOES: JPEG IN BOTH DIRECTIONS, WITHIN STATED LIMITS --       */
/* 8-bit precision and Huffman-coded DCT frames only, with the component       */
/* counts and whole-number sampling ratios below; an arithmetic-coded,         */
/* lossless or other-precision file is refused by name.                        */
/*                                                                             */
/* Decode reads baseline and progressive, grayscale and color, 4:4:4, 4:2:2,   */
/* 4:2:0 and 4:1:1, plus the four-component corners -- CMYK and YCCK behind    */
/* an Adobe APP14, and the raw-RGB case where the component ids are 'R', 'G'   */
/* and 'B'.  Encode writes baseline grayscale and color at 4:4:4, 4:2:2 and    */
/* 4:2:0.                                                                      */
/*                                                                             */
/* THE CONTAINER LAYER IS THE SPINE OF THE FILE: markers, segment framing,     */
/* the frame header (SOF), the quantisation tables (DQT), the Huffman tables   */
/* (DHT, built into decode tables), the restart interval (DRI), and skipping   */
/* the application and comment segments.  It reports what a file CLAIMS to be  */
/* and refuses files whose claims are impossible, before a single pixel is     */
/* produced.                                                                   */
/*-----------------------------------------------------------------------------*/
/* HOW A JPEG IS LAID OUT, because the rest of this file assumes it.           */
/*                                                                             */
/* A JPEG is a sequence of MARKERS.  A marker is 0xFF followed by a byte that  */
/* is neither 0x00 nor 0xFF; the value names what follows.  Most markers       */
/* introduce a SEGMENT, whose first two bytes are a big-endian length that     */
/* INCLUDES THOSE TWO BYTES and excludes the marker itself -- so a segment     */
/* carrying N bytes of payload declares N+2.  Getting that inclusive length    */
/* wrong by two is the classic JPEG parsing bug and it desynchronises          */
/* everything after it.                                                        */
/*                                                                             */
/* Eleven markers carry no length at all: SOI, EOI, TEM and the eight RSTn     */
/* restart markers.  They are two bytes and nothing more.                      */
/*                                                                             */
/* A run of 0xFF bytes before a marker is legal FILL and is skipped.  That is  */
/* why JPEG_TryReadMarker loops rather than reading exactly two bytes.         */
/*-----------------------------------------------------------------------------*/

/* What each header gives this file: JpegCodec.h its own records and           */
/* constants; ImageDecoderDispatch.h the dispatch's declarations this codec    */
/* uses; ImagingDefs.h TRUE / FALSE and IMG_REASON_BYTES; limits.h INT_MAX     */
/* and CHAR_BIT; stdarg.h the va_list Jpeg_SetReason formats from; stdio.h     */
/* vsnprintf; stdlib.h malloc and free; string.h memset, memcpy, memmove and   */
/* strlen.  No math library: every fixed table and coefficient is constant     */
/* data.                                                                       */
#include "JpegCodec.h"
#include "../Core/ImageDecoderDispatch.h"
#include "../ImagingDefs.h"
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The NEON path's switches, and its stages where the build has them. */
#include "JpegNeon.h"

/*----------------------------------------------------------------------------*/
/* THE REFILL THRESHOLD.  grow keeps pulling until more than 24 bits are      */
/* buffered -- at least 25 and at most 32 -- unless a marker ends refill      */
/* early and leaves fewer.  Why 24 and not 32: a byte is added at bit         */
/* position (24 - code_bits), so code_bits must stay at or below 24 for the   */
/* shift to be in range.  The loop condition is therefore the same number as  */
/* the shift, and changing one without the other silently corrupts the        */
/* window.                                                                    */
/*----------------------------------------------------------------------------*/

#define JPEGBR_REFILL_CEILING (24)  // highest pre-refill bit count; one added byte still fits
#define JPEGBR_WINDOW_BITS (32)     // width of the left-aligned unsigned entropy window
#define JPEGBR_MAX_CODE_BITS (16)   // longest Huffman code, what the peek tops up to, and the most bits one spend may take

/*----------------------------------------------------------------------------*/
/* Masks of n low bits, indexed by n: stb's own table, whose comment          */
/* says only that an entry is (1 << n) - 1.  Why a table rather than          */
/* the expression is not stated there, so it is not established here.         */
/*----------------------------------------------------------------------------*/

static const uint32_t JPEGBR_arrBitMask[] =
{
    0, 1, 3, 7, 15, 31, 63, 127, 255, 511, 1023, 2047, 4095, 8191,
    16383, 32767, 65535
};

/*----------------------------------------------------------------------------*/
/* THE SIGN BIAS, and it is the subtlest table in the JPEG decoder.           */
/*                                                                            */
/* A coefficient is stored as a LENGTH and then that many raw bits.           */
/* The specification's EXTEND procedure turns those raw bits into a           */
/* signed value by a rule that is not two's complement: if the TOP bit        */
/* of the raw value is SET the value is positive and is itself; if the        */
/* top bit is CLEAR the value is negative and is v - 2^n + 1.                 */
/*                                                                            */
/* So bias[n] is 1 - 2^n, added only when the top bit is clear.               */
/* At n = 1 the two possible values are -1 and 1; there is no zero,           */
/* because a zero coefficient is coded as a length of zero and never          */
/* reaches here.                                                              */
/*                                                                            */
/* NOTE FOR ANYONE DIFFING THIS AGAINST stb: ITS COMMENT ON THIS IS           */
/* BACKWARDS.  The line reads "0 if MSB clear (positive), 1 if MSB set        */
/* (negative)", and the code beneath it does the opposite -- and the          */
/* code is right.  A transcription that trusted the comment would             */
/* invert the sign of every negative coefficient in every image, which        */
/* is a solid-looking picture with its contrast inside out.                   */
/*----------------------------------------------------------------------------*/

static const int JPEGBR_arrSignBias[] =
{
    0, -1, -3, -7, -15, -31, -63, -127, -255, -511, -1023, -2047,
    -4095, -8191, -16383, -32767
};

/*----------------------------------------------------------------------------*/
/* JPEG codec operations:                                                     */
/* The marker layer, the header reader, and every pixel                       */
/* path above them: entropy decode, the IDCT, color and upsampling.           */
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* Structural sizes.                                                          */
/*----------------------------------------------------------------------------*/

#define JPEG_SEGMENT_LENGTH_BYTES (2)  // the big-endian length that opens a segment, and includes itself
#define JPEG_BLOCK_SAMPLES (64)        // an 8x8 DCT block
#define JPEG_HUFFMAN_LENGTHS (16)      // codes are 1 to 16 bits long, so DHT gives sixteen counts
#define JPEG_MAX_SYMBOLS (256)// a Huffman table defines at most this many symbols

#define JPEG_MAX_QUANT_TABLES (4)  // Tq is two bits wide
#define JPEG_MAX_HUFF_TABLES (4)   // Th is two bits wide
#define JPEG_MAX_COMPONENTS (4)    // the format allows more; this decoder accepts only 1, 3 or 4

#define JPEG_HUFFMAN_CLASS_DC (0)     // Tc = 0: the table codes DC magnitude widths
#define JPEG_HUFFMAN_CLASS_AC (1)     // Tc = 1: the table codes AC run/width pairs, and gets a fast-AC accelerator

#define JPEG_SOS_FIXED_BYTES (4)  // SOS payload beyond its per-component pairs: the count byte plus Ss, Se and AhAl
#define JPEG_MAX_SPECTRAL (63)    // last coefficient index in a block, so the largest legal Ss or Se
#define JPEG_MAX_APPROX (13)      // largest Ah or Al accepted, stb's own cap in stbi__process_scan_header

#define JPEG_MIN_SOF_LENGTH (11)          // 8 fixed bytes plus one three-byte component
#define JPEG_SOF_FIXED_BYTES (8)          // length, precision, height, width, component count
#define JPEG_SOF_BYTES_PER_COMPONENT (3)  // component id, packed H/V factors, quantisation selector

#define JPEG_SUPPORTED_PRECISION (8)  // 12-bit is legal and is not supported here; see Jpeg_TryParseSof

#define JPEG_SOF_MAX_SIDE (65535)     // SOF's height and width are 16-bit fields, so the encoder refuses a side past this

#define JPEG_MAX_SAMPLING_FACTOR (4)  // H and V are four bits but the specification caps them at 4

#define JPEG_RGB_COMPONENT_COUNT (3)  // raw-RGB detection applies only to a three-component frame
#define JPEG_CMYK_COMPONENT_COUNT (4) // CMYK and YCCK both carry four

#define JPEG_ADOBE_TRANSFORM_NONE (0) // APP14 transform 0: no transform -- RGB, or CMYK when four components
#define JPEG_ADOBE_TRANSFORM_YCCK (2) // APP14 transform 2: YCCK, which is YCbCr plus a K channel

/*----------------------------------------------------------------------------*/
/* The component ids that mark a frame as carrying RGB directly               */
/* rather than YCbCr, stb's test, in place of the conventional 1, 2,          */
/* 3.  Which writers use them is not established here.                        */
/*----------------------------------------------------------------------------*/

static const int JPEG_arrRgbComponentIds[] =
{
    0x52,                                        // 'R'
    0x47,                                        // 'G'
    0x42                                         // 'B'
};

/*----------------------------------------------------------------------------*/
/* THE ZIG-ZAG ORDER, and it runs the direction people expect least.          */
/*                                                                            */
/* A DCT block is stored as 64 coefficients in zig-zag sequence --            */
/* diagonally from the top-left corner -- because that puts the low           */
/* frequencies first and the long run of zeroes last, which is what           */
/* makes the entropy coding pay.  This table maps a ZIG-ZAG INDEX to          */
/* a ROW-MAJOR INDEX, so it is used to SCATTER incoming coefficients          */
/* into a natural-order block; the encoder also gathers through it.           */
/*                                                                            */
/* THE FIFTEEN TRAILING 63s ARE DELIBERATE and are stb's, not a               */
/* transcription slip.  A corrupt file can run the coefficient index          */
/* past 63 by up to fifteen; every one of those reads lands on the            */
/* last coefficient instead of outside the array, so damaged input            */
/* produces a wrong block rather than an exception.  This is the ONLY         */
/* line of defense: the block decoders test k between pairs and never         */
/* before the scatter, so shortening this table permits an invalid read.      */
/*----------------------------------------------------------------------------*/

static const uint8_t JPEG_arrDezigzag[] =
{
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63,
    63, 63, 63, 63, 63, 63, 63, 63,
    63, 63, 63, 63, 63, 63, 63
};

/* The inverse DCT's fixed-point scales and the level shift it undoes,     */
/* then its twelve multipliers as constant data; THE INVERSE DCT AND ITS   */
/* CONSTANTS, below, says how each value follows from stb's decimal.       */
#define JPEG_IDCT_SCALE_BITS (12)  // the constants are scaled by 1 << 12
#define JPEG_IDCT_PASS1_BITS (10)  // first pass keeps 2 extra bits of precision, so shifts 12 - 2
#define JPEG_IDCT_PASS2_BITS (17)  // second pass removes 12 + 2 from pass 1 + 3 from the two sqrt(8) scalings
#define JPEG_LEVEL_SHIFT (128)     // samples are coded centred on zero and stored centred on 128

/* The forward DCT's fixed-point arithmetic -- the integer "slow but        */
/* accurate" transform of the Independent JPEG Group's jfdctint.c --        */
/* documentation table.  Each multiplier is its cosine product times 1 <<   */
/* JPEG_FDCT_CONST_BITS, rounded; the transform's output is the true DCT    */
/* scaled up by 8, which the quantiser divides back out.                    */
#define JPEG_FDCT_CONST_BITS (13)      // the multipliers' fixed-point scale, 1 << 13
#define JPEG_FDCT_PASS1_BITS (2)       // extra bits of precision the row pass keeps for the column pass
#define JPEG_FDCT_SCALE_OUT (3)        // the output's scale, 1 << 3 = 8, folded into each quantiser divisor
#define JPEG_FDCT_0_298631336 (2446)   // FIX(0.298631336)
#define JPEG_FDCT_0_390180644 (3196)   // FIX(0.390180644)
#define JPEG_FDCT_0_541196100 (4433)   // FIX(0.541196100)
#define JPEG_FDCT_0_765366865 (6270)   // FIX(0.765366865)
#define JPEG_FDCT_0_899976223 (7373)   // FIX(0.899976223)
#define JPEG_FDCT_1_175875602 (9633)   // FIX(1.175875602)
#define JPEG_FDCT_1_501321110 (12299)  // FIX(1.501321110)
#define JPEG_FDCT_1_847759065 (15137)  // FIX(1.847759065)
#define JPEG_FDCT_1_961570560 (16069)  // FIX(1.961570560)
#define JPEG_FDCT_2_053119869 (16819)  // FIX(2.053119869)
#define JPEG_FDCT_2_562915447 (20995)  // FIX(2.562915447)
#define JPEG_FDCT_3_072711026 (25172)  // FIX(3.072711026)

/* The butterfly's twelve multipliers, each stb's decimal at 4096 times:   */
/* stbi__f2f's (int)(x * 4096 + 0.5), the truncation toward zero, so a     */
/* negative one is one above the nearest integer.                          */
#define JPEG_IDCT_C_0_541196 (2217)     // f2f(0.5411961); even part: shared by inputs 2 and 6
#define JPEG_IDCT_C_N1_847759 (-7567)   // f2f(-1.847759065); even part: input 6's own term
#define JPEG_IDCT_C_0_765367 (3135)     // f2f(0.765366865); even part: input 2's own term
#define JPEG_IDCT_C_1_175876 (4816)     // f2f(1.175875602); odd part: shared by the two summed pairs
#define JPEG_IDCT_C_0_298631 (1223)     // f2f(0.298631336); odd part: input 7
#define JPEG_IDCT_C_2_053120 (8410)     // f2f(2.053119869); odd part: input 5
#define JPEG_IDCT_C_3_072711 (12586)    // f2f(3.072711026); odd part: input 3
#define JPEG_IDCT_C_1_501321 (6149)     // f2f(1.501321110); odd part: input 1
#define JPEG_IDCT_C_N0_899976 (-3685)   // f2f(-0.899976223); odd part: inputs 7 + 1
#define JPEG_IDCT_C_N2_562915 (-10497)  // f2f(-2.562915447); odd part: inputs 5 + 3
#define JPEG_IDCT_C_N1_961571 (-8034)   // f2f(-1.961570560); odd part: inputs 7 + 3
#define JPEG_IDCT_C_N0_390181 (-1597)   // f2f(-0.390180644); odd part: inputs 5 + 1

/*----------------------------------------------------------------------------*/
/* Which resampler a component uses, chosen from its expansion                */
/* factors.  An IDENTIFIER AND A SWITCH rather than a function                */
/* pointer, which is what the source uses: this library prefers an            */
/* explicit dispatch to a runtime-resolved one, and a                         */
/* switch also keeps every call site's arguments visible at the point         */
/* they are passed.                                                           */
/*----------------------------------------------------------------------------*/

#define JPEG_RESAMPLE_ROW1 (0)     // hs 1, vs 1: nothing to do
#define JPEG_RESAMPLE_ROW_V2 (1)   // hs 1, vs 2: vertical only
#define JPEG_RESAMPLE_ROW_H2 (2)   // hs 2, vs 1: horizontal only, the 4:2:2 chroma case
#define JPEG_RESAMPLE_ROW_HV2 (3)  // hs 2, vs 2: both, the 4:2:0 chroma case
#define JPEG_RESAMPLE_GENERIC (4)  // any other ratio: nearest neighbour

#define JPEG_LINE_BUFFER_SLACK (3)    // a factor-four filter can write up to three samples past the visible width

/* The color transform's fixed-point scale and chroma centre, then its    */
/* four coefficients as constant data -- each stb's decimal scaled as     */
/* stbi__float2fixed does, (int)(x * 4096 + 0.5) shifted up eight bits,   */
/* 20 fractional bits; THE COLOR TRANSFORM, below, gives the equations.   */
#define JPEG_YCBCR_FRACTION_BITS (20)  // the working scale; results are shifted back down by this
#define JPEG_CHROMA_CENTRE (128)       // Cb and Cr are stored offset by half the range

#define JPEG_YCBCR_C_1_40200 (1470208)  // float2fixed(1.40200): red's share of Cr
#define JPEG_YCBCR_C_0_71414 (748800)   // float2fixed(0.71414): green's share of Cr, subtracted
#define JPEG_YCBCR_C_0_34414 (360960)   // float2fixed(0.34414): green's share of Cb, subtracted
#define JPEG_YCBCR_C_1_77200 (1858048)  // float2fixed(1.77200): blue's share of Cb

/* The limits Annex K's tables set; THE ENCODER, FROM HERE DOWN,   */
/* below, gives that half's lineage.                               */
#define JPEG_QUALITY_PIVOT (50)     // libjpeg quality where Annex K's base table is used unchanged
#define JPEG_QUANT_ENTRY_MAX (255)  // an 8-bit DQT entry cannot exceed this
#define JPEG_DC_CATEGORY_MAX (11)   // Annex K's DC table defines categories 0 to 11
#define JPEG_AC_SYMBOL_EOB (0x00)   // end of block: every remaining coefficient is zero
#define JPEG_AC_SYMBOL_ZRL (0xF0)   // sixteen zeroes, named as one symbol
#define JPEG_MAX_ZERO_RUN (16)      // the run a ZRL stands for

/* The specification's Annex K tables (K.1 to K.6), which the encoder below   */
/* reads, are defined in JpegCodec.h.                                         */

/*----------------------------------------------------------------------------*/
/* THE FORWARD COLOR TRANSFORM'S COEFFICIENTS.                                */
/*                                                                            */
/* WRITTEN AS THE TRANSFORM's OWN DECIMALS.  The IDCT's twelve constants      */
/* and the forward transform's cosine factors, above, are DERIVED -- a real   */
/* number scaled by a power of two and truncated -- so each is written as     */
/* its integer beside the decimal it came from.  These nine are not derived   */
/* from anything here: they are the transform's own numbers, as               */
/* stb_image_write.h's forward transform prints them (2c980bb5, lines 1545    */
/* to 1547).                                                                  */
/*                                                                            */
/* THE DECODER'S INVERSE IS NOT THEIR EXACT MATHEMATICAL INVERSE and          */
/* that is expected: it works in 20-bit fixed point and truncates the         */
/* green Cb term (Jpeg_YCbCrToRgbRowAt's header).  So a round trip            */
/* through both loses a little.                                               */
/*----------------------------------------------------------------------------*/

#define JPEG_RGB_TO_Y_RED (0.29900)      // red's share of Y
#define JPEG_RGB_TO_Y_GREEN (0.58700)    // green's share of Y
#define JPEG_RGB_TO_Y_BLUE (0.11400)     // blue's share of Y
#define JPEG_RGB_TO_CB_RED (-0.16874)    // red's share of Cb
#define JPEG_RGB_TO_CB_GREEN (-0.33126)  // green's share of Cb
#define JPEG_RGB_TO_CB_BLUE (0.50000)    // blue's share of Cb
#define JPEG_RGB_TO_CR_RED (0.50000)     // red's share of Cr
#define JPEG_RGB_TO_CR_GREEN (-0.41869)  // green's share of Cr
#define JPEG_RGB_TO_CR_BLUE (-0.08131)   // blue's share of Cr

/* The same nine shares in FIXED POINT, as the encoder's color conversion      */
/* uses them (the IJG's jccolor.c): each share times 1 << JPEG_RGB_FIX_BITS,   */
/* rounded; the double shares above are what they were made from, and          */
/* nothing else reads those now -- documentation table.                        */
#define JPEG_RGB_FIX_BITS (16)          // the fixed-point scale, 1 << 16
#define JPEG_RGB_FIX_HALF (32768)       // a half at that scale, for rounding
#define JPEG_RGB_FIX_Y_RED (19595)      // FIX(0.29900)
#define JPEG_RGB_FIX_Y_GREEN (38470)    // FIX(0.58700)
#define JPEG_RGB_FIX_Y_BLUE (7471)      // FIX(0.11400)
#define JPEG_RGB_FIX_CB_RED (11059)     // FIX(0.16874), subtracted
#define JPEG_RGB_FIX_CB_GREEN (21709)   // FIX(0.33126), subtracted
#define JPEG_RGB_FIX_HALF_SHARE (32768) // FIX(0.50000): blue's share of Cb, red's of Cr
#define JPEG_RGB_FIX_CR_GREEN (27439)   // FIX(0.41869), subtracted
#define JPEG_RGB_FIX_CR_BLUE (5329)     // FIX(0.08131), subtracted

/*----------------------------------------------------------------------------*/
/* Per-symbol code and length -- the tables above in the per-symbol form the  */
/* entropy coder looks up, written out as data below.  Index is the SYMBOL;   */
/* a length of zero means the table defines no code for it, which the         */
/* encoder treats as a fault rather than emitting nothing.  (No forward       */
/* cosine table: the forward DCT is integer, Jpeg_ForwardDct, with its        */
/* multipliers the JPEG_FDCT_* constants above.)                              */
/*----------------------------------------------------------------------------*/

/* The encoder's per-symbol codes and lengths -- documentation table.        */
/* THE ENCODE CODES AND LENGTHS ARE DATA, NEVER BUILT AT RUN TIME: each is   */
/* the Annex K table above expanded per symbol by the canonical assignment   */
/* of T.81 Annex C (codes counted up within a length, doubled between        */
/* lengths), generated once outside the program and written here.  An        */
/* initializer list shorter than the array leaves the rest zero, a length    */
/* of 0 marking a symbol the table does not code; nothing writes them.       */
static int JPEG_aiEncodeLumaDcCode[JPEG_MAX_SYMBOLS] =    // Luma DC codes, symbols 0-11
{
    0x0000, 0x0002, 0x0003, 0x0004, 0x0005, 0x0006, 0x000E, 0x001E, 0x003E, 0x007E, 0x00FE, 0x01FE
};
static int JPEG_aiEncodeLumaDcSize[JPEG_MAX_SYMBOLS] =    // Luma DC code lengths, symbols 0-11
{
    2, 3, 3, 3, 3, 3, 4, 5, 6, 7, 8, 9
};
static int JPEG_aiEncodeLumaAcCode[JPEG_MAX_SYMBOLS] =    // Luma AC codes, symbols 0x00-0xFA
{
    0x000A, 0x0000, 0x0001, 0x0004, 0x000B, 0x001A, 0x0078, 0x00F8, 0x03F6, 0xFF82, 0xFF83, 0x0000,
    0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x000C, 0x001B, 0x0079, 0x01F6, 0x07F6, 0xFF84, 0xFF85,
    0xFF86, 0xFF87, 0xFF88, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x001C, 0x00F9, 0x03F7,
    0x0FF4, 0xFF89, 0xFF8A, 0xFF8B, 0xFF8C, 0xFF8D, 0xFF8E, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
    0x0000, 0x003A, 0x01F7, 0x0FF5, 0xFF8F, 0xFF90, 0xFF91, 0xFF92, 0xFF93, 0xFF94, 0xFF95, 0x0000,
    0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x003B, 0x03F8, 0xFF96, 0xFF97, 0xFF98, 0xFF99, 0xFF9A,
    0xFF9B, 0xFF9C, 0xFF9D, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x007A, 0x07F7, 0xFF9E,
    0xFF9F, 0xFFA0, 0xFFA1, 0xFFA2, 0xFFA3, 0xFFA4, 0xFFA5, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
    0x0000, 0x007B, 0x0FF6, 0xFFA6, 0xFFA7, 0xFFA8, 0xFFA9, 0xFFAA, 0xFFAB, 0xFFAC, 0xFFAD, 0x0000,
    0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x00FA, 0x0FF7, 0xFFAE, 0xFFAF, 0xFFB0, 0xFFB1, 0xFFB2,
    0xFFB3, 0xFFB4, 0xFFB5, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x01F8, 0x7FC0, 0xFFB6,
    0xFFB7, 0xFFB8, 0xFFB9, 0xFFBA, 0xFFBB, 0xFFBC, 0xFFBD, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
    0x0000, 0x01F9, 0xFFBE, 0xFFBF, 0xFFC0, 0xFFC1, 0xFFC2, 0xFFC3, 0xFFC4, 0xFFC5, 0xFFC6, 0x0000,
    0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x01FA, 0xFFC7, 0xFFC8, 0xFFC9, 0xFFCA, 0xFFCB, 0xFFCC,
    0xFFCD, 0xFFCE, 0xFFCF, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x03F9, 0xFFD0, 0xFFD1,
    0xFFD2, 0xFFD3, 0xFFD4, 0xFFD5, 0xFFD6, 0xFFD7, 0xFFD8, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
    0x0000, 0x03FA, 0xFFD9, 0xFFDA, 0xFFDB, 0xFFDC, 0xFFDD, 0xFFDE, 0xFFDF, 0xFFE0, 0xFFE1, 0x0000,
    0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x07F8, 0xFFE2, 0xFFE3, 0xFFE4, 0xFFE5, 0xFFE6, 0xFFE7,
    0xFFE8, 0xFFE9, 0xFFEA, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0xFFEB, 0xFFEC, 0xFFED,
    0xFFEE, 0xFFEF, 0xFFF0, 0xFFF1, 0xFFF2, 0xFFF3, 0xFFF4, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
    0x07F9, 0xFFF5, 0xFFF6, 0xFFF7, 0xFFF8, 0xFFF9, 0xFFFA, 0xFFFB, 0xFFFC, 0xFFFD, 0xFFFE
};
static int JPEG_aiEncodeLumaAcSize[JPEG_MAX_SYMBOLS] =    // Luma AC code lengths, symbols 0x00-0xFA
{
    4, 2, 2, 3, 4, 5, 7, 8, 10, 16, 16, 0, 0, 0, 0, 0, 0, 4, 5, 7, 9, 11, 16, 16,
    16, 16, 16, 0, 0, 0, 0, 0, 0, 5, 8, 10, 12, 16, 16, 16, 16, 16, 16, 0, 0, 0, 0, 0,
    0, 6, 9, 12, 16, 16, 16, 16, 16, 16, 16, 0, 0, 0, 0, 0, 0, 6, 10, 16, 16, 16, 16, 16,
    16, 16, 16, 0, 0, 0, 0, 0, 0, 7, 11, 16, 16, 16, 16, 16, 16, 16, 16, 0, 0, 0, 0, 0,
    0, 7, 12, 16, 16, 16, 16, 16, 16, 16, 16, 0, 0, 0, 0, 0, 0, 8, 12, 16, 16, 16, 16, 16,
    16, 16, 16, 0, 0, 0, 0, 0, 0, 9, 15, 16, 16, 16, 16, 16, 16, 16, 16, 0, 0, 0, 0, 0,
    0, 9, 16, 16, 16, 16, 16, 16, 16, 16, 16, 0, 0, 0, 0, 0, 0, 9, 16, 16, 16, 16, 16, 16,
    16, 16, 16, 0, 0, 0, 0, 0, 0, 10, 16, 16, 16, 16, 16, 16, 16, 16, 16, 0, 0, 0, 0, 0,
    0, 10, 16, 16, 16, 16, 16, 16, 16, 16, 16, 0, 0, 0, 0, 0, 0, 11, 16, 16, 16, 16, 16, 16,
    16, 16, 16, 0, 0, 0, 0, 0, 0, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 0, 0, 0, 0, 0,
    11, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16
};
static int JPEG_aiEncodeChromaDcCode[JPEG_MAX_SYMBOLS] =  // Chroma DC codes, symbols 0-11
{
    0x0000, 0x0001, 0x0002, 0x0006, 0x000E, 0x001E, 0x003E, 0x007E, 0x00FE, 0x01FE, 0x03FE, 0x07FE
};
static int JPEG_aiEncodeChromaDcSize[JPEG_MAX_SYMBOLS] =  // Chroma DC code lengths, symbols 0-11
{
    2, 2, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11
};
static int JPEG_aiEncodeChromaAcCode[JPEG_MAX_SYMBOLS] =  // Chroma AC codes, symbols 0x00-0xFA
{
    0x0000, 0x0001, 0x0004, 0x000A, 0x0018, 0x0019, 0x0038, 0x0078, 0x01F4, 0x03F6, 0x0FF4, 0x0000,
    0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x000B, 0x0039, 0x00F6, 0x01F5, 0x07F6, 0x0FF5, 0xFF88,
    0xFF89, 0xFF8A, 0xFF8B, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x001A, 0x00F7, 0x03F7,
    0x0FF6, 0x7FC2, 0xFF8C, 0xFF8D, 0xFF8E, 0xFF8F, 0xFF90, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
    0x0000, 0x001B, 0x00F8, 0x03F8, 0x0FF7, 0xFF91, 0xFF92, 0xFF93, 0xFF94, 0xFF95, 0xFF96, 0x0000,
    0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x003A, 0x01F6, 0xFF97, 0xFF98, 0xFF99, 0xFF9A, 0xFF9B,
    0xFF9C, 0xFF9D, 0xFF9E, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x003B, 0x03F9, 0xFF9F,
    0xFFA0, 0xFFA1, 0xFFA2, 0xFFA3, 0xFFA4, 0xFFA5, 0xFFA6, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
    0x0000, 0x0079, 0x07F7, 0xFFA7, 0xFFA8, 0xFFA9, 0xFFAA, 0xFFAB, 0xFFAC, 0xFFAD, 0xFFAE, 0x0000,
    0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x007A, 0x07F8, 0xFFAF, 0xFFB0, 0xFFB1, 0xFFB2, 0xFFB3,
    0xFFB4, 0xFFB5, 0xFFB6, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x00F9, 0xFFB7, 0xFFB8,
    0xFFB9, 0xFFBA, 0xFFBB, 0xFFBC, 0xFFBD, 0xFFBE, 0xFFBF, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
    0x0000, 0x01F7, 0xFFC0, 0xFFC1, 0xFFC2, 0xFFC3, 0xFFC4, 0xFFC5, 0xFFC6, 0xFFC7, 0xFFC8, 0x0000,
    0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x01F8, 0xFFC9, 0xFFCA, 0xFFCB, 0xFFCC, 0xFFCD, 0xFFCE,
    0xFFCF, 0xFFD0, 0xFFD1, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x01F9, 0xFFD2, 0xFFD3,
    0xFFD4, 0xFFD5, 0xFFD6, 0xFFD7, 0xFFD8, 0xFFD9, 0xFFDA, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
    0x0000, 0x01FA, 0xFFDB, 0xFFDC, 0xFFDD, 0xFFDE, 0xFFDF, 0xFFE0, 0xFFE1, 0xFFE2, 0xFFE3, 0x0000,
    0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x07F9, 0xFFE4, 0xFFE5, 0xFFE6, 0xFFE7, 0xFFE8, 0xFFE9,
    0xFFEA, 0xFFEB, 0xFFEC, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x3FE0, 0xFFED, 0xFFEE,
    0xFFEF, 0xFFF0, 0xFFF1, 0xFFF2, 0xFFF3, 0xFFF4, 0xFFF5, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
    0x03FA, 0x7FC3, 0xFFF6, 0xFFF7, 0xFFF8, 0xFFF9, 0xFFFA, 0xFFFB, 0xFFFC, 0xFFFD, 0xFFFE
};
static int JPEG_aiEncodeChromaAcSize[JPEG_MAX_SYMBOLS] =  // Chroma AC code lengths, symbols 0x00-0xFA
{
    2, 2, 3, 4, 5, 5, 6, 7, 9, 10, 12, 0, 0, 0, 0, 0, 0, 4, 6, 8, 9, 11, 12, 16,
    16, 16, 16, 0, 0, 0, 0, 0, 0, 5, 8, 10, 12, 15, 16, 16, 16, 16, 16, 0, 0, 0, 0, 0,
    0, 5, 8, 10, 12, 16, 16, 16, 16, 16, 16, 0, 0, 0, 0, 0, 0, 6, 9, 16, 16, 16, 16, 16,
    16, 16, 16, 0, 0, 0, 0, 0, 0, 6, 10, 16, 16, 16, 16, 16, 16, 16, 16, 0, 0, 0, 0, 0,
    0, 7, 11, 16, 16, 16, 16, 16, 16, 16, 16, 0, 0, 0, 0, 0, 0, 7, 11, 16, 16, 16, 16, 16,
    16, 16, 16, 0, 0, 0, 0, 0, 0, 8, 16, 16, 16, 16, 16, 16, 16, 16, 16, 0, 0, 0, 0, 0,
    0, 9, 16, 16, 16, 16, 16, 16, 16, 16, 16, 0, 0, 0, 0, 0, 0, 9, 16, 16, 16, 16, 16, 16,
    16, 16, 16, 0, 0, 0, 0, 0, 0, 9, 16, 16, 16, 16, 16, 16, 16, 16, 16, 0, 0, 0, 0, 0,
    0, 9, 16, 16, 16, 16, 16, 16, 16, 16, 16, 0, 0, 0, 0, 0, 0, 11, 16, 16, 16, 16, 16, 16,
    16, 16, 16, 0, 0, 0, 0, 0, 0, 14, 16, 16, 16, 16, 16, 16, 16, 16, 16, 0, 0, 0, 0, 0,
    10, 15, 16, 16, 16, 16, 16, 16, 16, 16, 16
};

/* The two classes' code tables, records over the arrays above -- set once     */
/* here and never written, their own-flags FALSE (neither the arrays nor the   */
/* records are a release's to free).  Field order is the record type's:        */
/* the DC code and length arrays, the AC pair, the arrays' length, then        */
/* the two own-flags.                                                          */
static JPEGET_strctEncoderTables JPEG_tblEncodeLuma =    // the luminance DC and AC codes
{
    JPEG_aiEncodeLumaDcCode, JPEG_aiEncodeLumaDcSize,
    JPEG_aiEncodeLumaAcCode, JPEG_aiEncodeLumaAcSize,
    JPEG_MAX_SYMBOLS, FALSE, FALSE
};
static JPEGET_strctEncoderTables JPEG_tblEncodeChroma =  // the chrominance DC and AC codes
{
    JPEG_aiEncodeChromaDcCode, JPEG_aiEncodeChromaDcSize,
    JPEG_aiEncodeChromaAcCode, JPEG_aiEncodeChromaAcSize,
    JPEG_MAX_SYMBOLS, FALSE, FALSE
};

/* The file's private functions, declared ahead -- a documentation table; the   */
/* definitions below keep their own order.                                      */
static void Jpegbr_GrowBuffer(JPEGBR_strctBitReader *brd); // Pulls bytes from the source until more than 24 bits are buffered, handling byte stuffing and stopping at a marker.
static int Jpegbr_TryCheckRealBits(JPEGBR_strctBitReader *brd, int iBits, const char *sWanted,
                                   char sReason[]);                                                   // Decides whether a request reaches past the data the file actually contained.
static void Jpegbr_SpendRealBits(JPEGBR_strctBitReader *brd, int iBits);                              // Debits the real-bit tally when bits are consumed.
static int Jpegbr_TryReportStarved(JPEGBR_strctBitReader *brd, const char *sWanted, char sReason[]);  // Decides what a request the window cannot satisfy AT ALL means.
static int Jpegbw_Commit(JPEGBW_strctBitWriter *bwr);                                                 // Appends the bit writer's staged bytes to its sink in one call and empties the stage.
static int Jpeg_TryProcessSegment(BYTER_strctReader *brIo, int iMarker, JPEGH_strctHeader *hdrIo,
                                  int *arrQuantIo[], JPEGHT_strctHuffmanTable *arrHuffIo[], JPEGTS_strctTableStore *tsIo,
                                  char sReason[]); // Handles one non-frame marker: parses it when this library understands it (a DQT into the table store when one is given), skips it when it is harmless, refuses it when it names a coding that is not implemented.
static int Jpeg_TryReadSegmentLength(BYTER_strctReader *brIo, int iMarker, int *piLengthOut,
                                     char sReason[]); // Reads a segment's two-byte length and converts it to a PAYLOAD length.
static int Jpeg_TrySkipSegmentBody(BYTER_strctReader *brIo, int iLength, int iMarker,
                                   char sReason[]);                                              // Steps over a segment's payload without looking at it.
static int Jpeg_TryParseSof(BYTER_strctReader *brIo, JPEGH_strctHeader *hdrIo, char sReason[]);  // Parses a start-of-frame segment: precision, dimensions, and one descriptor per component.
static int Jpeg_TryParseDqt(BYTER_strctReader *brIo, int iLength, int *arrQuantIo[],
                            JPEGTS_strctTableStore *tsIo, char sReason[]); // Parses a DQT segment, which may define more than one table, each new slot pointed at its store row when a store is given.
static int Jpeg_TryParseDht(BYTER_strctReader *brIo, int iLength,
                            JPEGHT_strctHuffmanTable *arrHuffIo[], JPEGTS_strctTableStore *tsIo, char sReason[]); // Parses a DHT segment, which may define more than one table, and builds each one into decode-ready form.
static int Jpeg_TryBuildHuffmanTable(const int arrCounts[], JPEGHT_strctHuffmanTable *tblIo,
                                     char sReason[]);                                             // Turns the sixteen code-length counts a DHT segment carries into the tables the bit reader walks.
static int Jpeg_BuildFastAc(JPEGHT_strctHuffmanTable *tblIo);                                     // Fills an AC table's fast-AC accelerator from its already-built plain fast table.
static int Jpeg_AddIntsValid(int iA, int iB);                                                     // Reports whether two ints can be added without overflowing an int.
static int Jpeg_Mul2ShortsValid(int iA, int iB);                                                  // Reports whether a coefficient times a quantisation factor still fits in a short, which is the width the coefficient block uses.
static void Jpeg_ApplyRefinementBit(int16_t arrBlockIo[], int iZig, int bBitSet, int iBitValue);  // Applies one successive-approximation correction bit to a coefficient that is already non-zero.
static int Jpeg_TryParseSos(BYTER_strctReader *brIo, JPEGH_strctHeader *hdrIn,
                            JPEGTS_strctTableStore *tsIo, JPEGS_strctScanHeader **ppSchOut, char sReason[]); // Parses an SOS segment into a JPEGS_strctScanHeader, the table store's scan record when one is given.
static void Jpeg_ComponentBlockCounts(JPEGH_strctHeader *hdrIn, int iComponent, int *piBlocksXOut,
                                      int *piBlocksYOut); // Works out how many 8x8 blocks one component occupies, across and down, in a NON-INTERLEAVED scan.
static int Jpeg_TryHandleRestart(JPEGBR_strctBitReader *brdIo, int arrDcPredIo[],
                                 JPEGPG_strctProgressiveState *pgIo);                                                   // Consumes a restart marker if one is waiting, and resets the state a restart is defined to reset.
static int Jpeg_TryPrepareProgressive(JPEGH_strctHeader *hdrIn,
                                      JPEGCS_strctCoefficientStore arrStoresIo[]);  // Readies every component's store, MCU-aligned and zeroed, before a progressive frame's first scan.
static void Jpeg_DequantizeProgressive(JPEGPG_strctProgressiveState *pgIo,
                                       JPEGH_strctHeader *hdrIn, int *arrQuantIn[]);          // Multiplies every coefficient of every block by its quantisation table, once the last scan has been read.
static int Jpeg_TryScanForMarker(BYTER_strctReader *brIo, int *piMarkerOut, char sReason[]);  // Walks forward through the data until it finds the next real marker, skipping anything that is not one.
static int Jpeg_TryDecodeBlockAt(JPEGBR_strctBitReader *brdIo, JPEGHT_strctHuffmanTable *tblDc,
                                 JPEGHT_strctHuffmanTable *tblAc, const int arrDequant[], int arrDcPredIo[], int iComponent,
                                 int16_t arrBlockOut[], char sReason[]);  // One baseline block's entropy decode with no argument test; the stream's refusals only.
static int Jpeg_TryDecodeBlockProgDcAt(JPEGBR_strctBitReader *brdIo, JPEGHT_strctHuffmanTable *tblDc,
                                       int arrDcPredIo[], int iComponent, JPEGS_strctScanHeader *schIn, int16_t arrBlockIo[],
                                       char sReason[]);  // One progressive block's DC contribution with no argument test; the stream's refusals only.
static int Jpeg_TryDecodeBlockProgAcAt(JPEGBR_strctBitReader *brdIo, JPEGHT_strctHuffmanTable *tblAc,
                                       JPEGS_strctScanHeader *schIn, JPEGPG_strctProgressiveState *pgIo, int16_t arrBlockIo[],
                                       char sReason[]);  // One progressive block's AC band with no argument test; the stream's refusals only.
static void Jpeg_IdctBlockAt(const int16_t arrBlockIn[], uint8_t arrPlaneIo[], int iOffset,
                             int iStride);  // The inverse DCT of one block into a plane span the caller has already bounded; no test.
static uint8_t Jpeg_Clamp(int iValue);      // Saturates an int into a byte, which is what turns a mathematically correct but out-of-range IDCT result into a displayable sample.
static void Jpeg_Idct1D(int iIn0, int iIn1, int iIn2, int iIn3, int iIn4, int iIn5, int iIn6,
                        int iIn7, int *piEven0, int *piEven1, int *piEven2, int *piEven3, int *piOdd0, int *piOdd1,
                        int *piOdd2, int *piOdd3);   // One dimension of the inverse DCT over eight samples, leaving its results in the eight outputs the caller then combines.
static int Jpeg_ResamplerKindFor(int iHs, int iVs);  // Picks the resampler for one pair of expansion factors.
static const uint8_t * Jpeg_ResampleOneRow(JPEGRS_strctResamplerState *rsIo,
                                           uint8_t arrPlaneIn[], int *piOffsetOut);  // Runs one component's chosen resampler over the two source rows its state currently straddles, then advances that state by one output row.
static uint8_t Jpeg_Blinn8x8(int iX, int iY);                                        // Multiplies two 0..255 values as though they were fractions of one, rounding correctly, without a divide.
static int Jpeg_IsRawRgb(JPEGH_strctHeader *hdrIn);                                  // Says whether a three-component frame carries RGB samples directly rather than YCbCr.
static void Jpeg_YCbCrToRgbRowAt(const uint8_t arrY[], int iYBase, const uint8_t arrCb[],
                                 int iCbBase, const uint8_t arrCr[], int iCrBase, uint8_t arrOutIo[], int iOutBase, int iCount); // Converts one row of Y, Cb and Cr samples into RGB, writing three bytes per pixel into a caller's buffer.
static void Jpeg_CopyRgbRowAt(const uint8_t arrR[], int iRBase, const uint8_t arrG[], int iGBase,
                              const uint8_t arrB[], int iBBase, uint8_t arrOutIo[], int iOutBase, int iWidth); // Interleaves three already-RGB planes into the output row, applying no color transform at all.
static void Jpeg_CmykToRgbRowAt(const uint8_t arrC[], int iCBase, const uint8_t arrM[], int iMBase,
                                const uint8_t arrY[], int iYBase, const uint8_t arrK[], int iKBase, uint8_t arrOutIo[],
                                int iOutBase, int iWidth); // Converts a row of four-component CMYK samples to RGB.
static void Jpeg_YcckToRgbRowAt(const uint8_t arrY[], int iYBase, const uint8_t arrCb[],
                                int iCbBase, const uint8_t arrCr[], int iCrBase, const uint8_t arrK[], int iKBase,
                                uint8_t arrOutIo[], int iOutBase, int iWidth); // Converts a row of four-component YCCK samples to RGB.
static int Jpeg_BuildComponentPlane(const JPEGCS_strctCoefficientStore *storeIn,
                                    IMG_strctBytes mbufPlaneOut); // Runs the inverse transform over every decoded block of one component's store and assembles them into a block-aligned sample plane.
static int Jpeg_TryPrepareStore(JPEGH_strctHeader *hdrIn, int iComponent, int iBlocksX,
                                int iBlocksY, int bProgressive, JPEGCS_strctCoefficientStore *storeIo, char sReason[]); // Readies one component's store for the scan that supplies it: its room (made when absent), its grid, its decoded bytes.
static int Jpeg_TryParseDri(BYTER_strctReader *brIo, int iLength, JPEGH_strctHeader *hdrIo,
                            char sReason[]); // Parses a DRI segment: how many MCUs pass between restart markers.
static int Jpeg_TryParseApp(BYTER_strctReader *brIo, int iMarker, int iLength,
                            JPEGH_strctHeader *hdrIo, char sReason[]);                     // Handles one application segment: notes the two this library cares about and skips the rest whole.
static void Jpeg_ScaleQuantTable(const int arrBaseIn[], int iQuality, int arrTableOut[]);  // Derives a quantisation table for a given quality from Annex K's base (used unchanged at libjpeg quality 50) into the caller's 64 ints.
static void Jpeg_LoadBlockForEncode(const uint8_t arrPlane[], int iWidth, int iHeight, int iBlockX,
                                    int iBlockY, int arrBlockOut[]);  // Copies one 8x8 block out of a sample plane, level-shifted, with the edges replicated where the block hangs off the image.
#if !JPEGN_NEON_DCT || (defined(DEBUG) && DEBUG)
static void Jpeg_ForwardDct(int arrBlockIo[]);                        // The two-dimensional forward DCT of Annex A.3.3 in integer arithmetic (the IJG accurate integer transform), rows then columns, in place; output scaled by 8.  Built where the NEON DCT is not, or for the DEBUG self-check.
#endif
#if !JPEGN_NEON_QUANT || (defined(DEBUG) && DEBUG)
static void Jpeg_QuantizeToZigzag(const int arrBlockIn[], const int arrQuantIn[],
                                  int arrZigzagOut[]);        // Divides each coefficient (scaled by 8) by its quantisation entry (scaled the same), rounds half away from zero, and writes the result out in ZIG-ZAG order.  Built where the NEON quantiser is not, or for the DEBUG self-check.
#endif
static int Jpeg_MagnitudeCategory(int iValue);                // The number of bits a value's magnitude needs, which Annex F.1.2.1 calls its category: 0 for zero, 1 for plus or minus one, 2 for 2 to 3, 3 for 4 to 7, and so on.
static int Jpeg_MagnitudeBitsFor(int iValue, int iCategory);  // The bits that follow a category symbol, for a value of that category.
static int Jpeg_TryEncodeBlockEntropy(JPEGBW_strctBitWriter *bwIo, const int arrZigzagIn[],
                                      int arrDcPredIo[], int iComponent, JPEGET_strctEncoderTables *tblIn, char sReason[]); // Entropy-codes one zig-zag block: the DC as a difference from the previous block's, then the non-zero ACs as (run, category) pairs.
#if !JPEGN_NEON_COLOR || (defined(DEBUG) && DEBUG)
static void Jpeg_BuildYCbCrPlanes(const IMG_strctBuffer *imgIn, uint8_t arrYOut[],
                                  uint8_t arrCbOut[], uint8_t arrCrOut[]); // Converts an RGB image into three separate sample planes: luma, then the two chroma differences.  Built where the NEON conversion is not, or for the DEBUG self-check.
#endif
static int Jpeg_TryResolveSamplingFactors(int iSubsampling, int iComponents, int arrHOut[],
                                          int arrVOut[], char sReason[]); // Turns a requested subsampling mode into the per-component horizontal and vertical sampling factors the frame header carries, into the caller's arrays.
static void Jpeg_DownsamplePlane(const uint8_t arrFullIn[], int iFullW, int iFullH, int iHs,
                                 int iVs, uint8_t arrOut[], int iOutW, int iOutH);  // Reduces a full-resolution plane by averaging each iHs by iVs group of samples into one.
static int Jpeg_WriteMarkerSegments(BYTEW_strctWriter *bwOut, int iWidth, int iHeight,
                                    int iComponents, const int arrQuantLuma[], const int arrQuantChroma[], const int arrH[],
                                    const int arrV[]);                                                                            // Writes everything before the entropy data: SOI, a JFIF APP0, the quantisation tables, the frame header, the Huffman tables and the scan header.
static int Jpeg_TryPlanEncode(const IMG_strctBuffer *imgIn, const JPEGOPT_strctEncodeOptions *optIn,
                              int *piQualityOut, int arrHOut[], int arrVOut[], int *piMcuCountXOut, int *piMcuCountYOut,
                              int *piChromaWidthOut, int *piChromaHeightOut, char sReason[]);     // The checks and geometry an encode needs, shared by the sizing function and the buffer form; the factors into the caller's arrays.
static int Jpeg_WriteDqtSegment(BYTEW_strctWriter *bwOut, int iTableId, const int arrQuantIn[]);  // Writes one quantisation table, converting it from the natural order the encoder holds into the zig-zag order the format defines.
static int Jpeg_WriteDhtSegment(BYTEW_strctWriter *bwOut, int iTcTh, const uint8_t arrBits[],
                                const uint8_t arrVals[], int iValsLength);              // Writes one DHT segment from a BITS / VALS specification table.
static int Jpeg_Signed32(uint32_t uBits);                                               // Turns a 32-bit pattern from unsigned arithmetic back into its two's complement signed value.
static int16_t Jpeg_Signed16(uint32_t uBits);                                           // Narrows to a short by its low sixteen bits, for a progressive refinement.
static int Jpeg_ArithmeticShift32(int iValue, int iBits);                               // Shifts a signed value right with the sign copied in, which C leaves to the implementation.
static void Jpeg_SetReason(char sReason[], int iReasonSize, const char *sFormat, ...);  // Formats a reason into the caller's buffer, cut to fit and terminated.
static void Jpeg_PrefixReason(char sReason[], int iReasonSize, const char *sPrefix);    // Puts a prefix in front of the reason already in the buffer, in place.

/*----------------------------------------------------------------------------*/
/* JPEGBR_Init:                                                               */
/*                                                                            */
/* Starts a bit reader over the entropy data beginning at the source          */
/* reader's current position.                                                 */
/*                                                                            */
/* THE SOURCE IS SHARED, NOT COPIED.  The caller's BYTER_strctReader is       */
/* advanced as bits are consumed, so when the stream stalls on a              */
/* marker the caller can carry on parsing from where the entropy data         */
/* stopped.  That is how a multi-scan progressive file works,                 */
/* and it is why this takes the reader rather than a byte array.              */
/*                                                                            */
/* Arguments:                                                                 */
/*     brd      : The caller's bit-reader record, filled here.  A null        */
/*                pointer is refused, as for the next.                        */
/*     brSource : Reader positioned at the first entropy byte, which is       */
/*                immediately after the SOS segment.  The caller's, never     */
/*                freed here.                                                 */
/*                                                                            */
/* Returns:                                                                   */
/*     int      : TRUE when the reader is bound; FALSE when either pointer    */
/*                is null.                                                    */
/*----------------------------------------------------------------------------*/
int JPEGBR_Init(JPEGBR_strctBitReader *brd, BYTER_strctReader *brSource)
{
    if (brd == 0)
    {   /* No record to bind: refused. */
        return(FALSE);
    }

    if (brSource == 0)
    {   /* Missing argument, not bad data. */
        return(FALSE);
    }

    /* An empty window on the shared source, nothing stalled or cut. */
    brd->JPEGBR_brSource    = brSource;
    brd->JPEGBR_uCodeBuffer = 0u;
    brd->JPEGBR_iCodeBits   = 0;
    brd->JPEGBR_iRealBits   = 0;
    brd->JPEGBR_iMarker     = JPEG_MARKER_NONE;
    brd->JPEGBR_bStalled    = FALSE;
    brd->JPEGBR_bTruncated  = FALSE;

    /* The caller's source and an empty window, ready for entropy reads. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* JPEGBR_Reset:                                                              */
/*                                                                            */
/* Throws away the buffered bits and clears the stall, which is what          */
/* a restart marker requires.                                                 */
/*                                                                            */
/* RSTn MARKERS EXIST TO LET A DECODER RESYNCHRONISE, and the price           */
/* is that everything in flight is abandoned at one: partially                */
/* buffered bits are discarded rather than carried across, because            */
/* the encoder padded to a byte boundary before writing the marker            */
/* and those pad bits are not data. The DC predictors reset too, but          */
/* those belong to the block decoder and are not this                         */
/* type's business.                                                           */
/*                                                                            */
/* Arguments:                                                                 */
/*     brd  : The bit reader to reset; null is accepted and does nothing.     */
/*                                                                            */
/* Returns:                                                                   */
/*     void : The reader is ready to read from the next byte.                 */
/*----------------------------------------------------------------------------*/
void JPEGBR_Reset(JPEGBR_strctBitReader *brd)
{
    if (brd == 0)
    {   /* No record: nothing to reset. */
        return;
    }

    /* The window emptied and the stall cleared.  JPEGBR_bTruncated   */
    /* stays, as a file cut short stays cut short.                    */
    brd->JPEGBR_uCodeBuffer = 0u;
    brd->JPEGBR_iCodeBits   = 0;
    brd->JPEGBR_iRealBits   = 0;
    brd->JPEGBR_iMarker     = JPEG_MARKER_NONE;
    brd->JPEGBR_bStalled    = FALSE;
}

/*----------------------------------------------------------------------------*/
/* Jpegbr_GrowBuffer:                                                         */
/*                                                                            */
/* Pulls bytes from the source until more than 24 bits are buffered,          */
/* handling byte stuffing and stopping at a marker.                           */
/*                                                                            */
/* Transcoded from stbi__grow_buffer_unsafe, which does no bounds             */
/* checking of its own: stb's byte reader returns 0 past the end of the       */
/* data and the function takes what it gets.  Ours cannot, since              */
/* BYTER_strctReader refuses a read past its window, so the exhausted case    */
/* is detected and recorded here, which is the one deliberate difference.     */
/*                                                                            */
/* Arguments:                                                                 */
/*     brd  : The bit reader to refill; its callers have checked it.          */
/*                                                                            */
/* Returns:                                                                   */
/*     void : The window holds 25 to 32 buffered bits (possibly padding),     */
/*            or a marker has ended refill with a shorter window.             */
/*----------------------------------------------------------------------------*/
static void Jpegbr_GrowBuffer(JPEGBR_strctBitReader *brd)
{
    int iByte;
    int iNext;
    int bReal;

    do
    {   /* One byte per iteration until the window is full enough;   */
        /* it counts as real data unless a branch below says not.    */
        bReal = TRUE;

        if (brd->JPEGBR_bStalled)
        {   /* Past a marker or byte exhaustion: refill contributes zero bytes   */
            /* for as long as anyone keeps asking. Buffered real bits remain.    */
            iByte = 0;
            bReal = FALSE;
        }
        else if (!BYTER_TryReadU8(brd->JPEGBR_brSource, &iByte))
        {   /* The DATA ran out and no marker was ever seen, which      */
            /* means the file was cut short. Recorded rather than       */
            /* silently zero-filled, which is where this differs from   */
            /* the source.                                              */
            brd->JPEGBR_bTruncated = TRUE;
            brd->JPEGBR_bStalled   = TRUE;
            iByte                  = 0;
            bReal                  = FALSE;
        }
        else if (iByte == 0xFF)
        {   /* Either a stuffed literal or the end of the stream. */
            if (!BYTER_TryReadU8(brd->JPEGBR_brSource, &iNext))
            {   /* A trailing 0xFF with nothing after it. */
                brd->JPEGBR_bTruncated = TRUE;
                brd->JPEGBR_bStalled   = TRUE;
                iByte                  = 0;
                bReal                  = FALSE;
            }
            else
            {   /* A byte followed: fill, a stuffed zero, or a marker. */
                while (iNext == 0xFF)
                {   /* A run of 0xFF before a marker is legal fill. */
                    if (!BYTER_TryReadU8(brd->JPEGBR_brSource, &iNext))
                    {   /* Fill that never reaches a marker. */
                        brd->JPEGBR_bTruncated = TRUE;
                        iNext                  = 0;
                        break;
                    }
                }

                if (brd->JPEGBR_bTruncated)
                {   /* Fell out of the fill loop at the end of data. */
                    brd->JPEGBR_bStalled = TRUE;
                    iByte                = 0;
                    bReal                = FALSE;
                }
                else if (iNext != 0x00)
                {   /* A real marker. The entropy stream ends HERE:   */
                    /* the marker is remembered for the caller and    */
                    /* the 0xFF is NOT data, so nothing is added to   */
                    /* the window and the loop ends immediately --    */
                    /* leaving the window short on purpose.           */
                    brd->JPEGBR_iMarker  = iNext;
                    brd->JPEGBR_bStalled = TRUE;
                    return;
                }

                /* Otherwise 0xFF 0x00: the 0xFF IS data and the zero   */
                /* is dropped. iByte is already 0xFF.                   */
            }
        }

        /* Pack the byte into the top of the window, just below   */
        /* whatever is already there.                             */
        brd->JPEGBR_uCodeBuffer = brd->JPEGBR_uCodeBuffer |
                                  ((uint32_t)iByte << (JPEGBR_REFILL_CEILING - brd->JPEGBR_iCodeBits));
        brd->JPEGBR_iCodeBits   = brd->JPEGBR_iCodeBits + 8;

        if (bReal)
        {   /* Only bytes that genuinely came out of the file count   */
            /* toward the real-bit tally; padding does not.           */
            brd->JPEGBR_iRealBits = brd->JPEGBR_iRealBits + 8;
        }
    }
    while (brd->JPEGBR_iCodeBits <= JPEGBR_REFILL_CEILING);
}

/*----------------------------------------------------------------------------*/
/* JPEGBR_TryDecodeHuffman:                                                   */
/*                                                                            */
/* Reads one Huffman-coded symbol.                                            */
/*                                                                            */
/* Transcoded from stbi__jpeg_huff_decode. TWO PATHS, and the fast            */
/* one carries almost all the traffic:                                        */
/*                                                                            */
/*   THE FAST PATH takes the top nine bits of the window as an index          */
/*   into a table built at DHT time, which names the symbol outright          */
/*   for any code of nine bits or fewer. One indexed read, no loop.           */
/*                                                                            */
/*   THE SLOW PATH runs only for longer codes. It walks lengths from          */
/*   ten upward comparing the window's top sixteen bits against               */
/*   maxcode[k] -- the first code too large to be k bits, PRE-SHIFTED         */
/*   when the table was built so no shifting happens here. The first          */
/*   length whose maxcode exceeds the window is the code's length.            */
/*                                                                            */
/* A CODE THAT MATCHES NOTHING IS A CORRUPT FILE, not a stall, and is         */
/* refused. stb returns -1 and lets the caller decide; this library's         */
/* contract is a success flag and a reason, which removes the trap of a       */
/* caller forgetting that -1 is not a symbol.                                 */
/*                                                                            */
/* Arguments:                                                                 */
/*     brd         : The bit reader.  A null pointer is refused, as for       */
/*                   piSymbolOut.                                             */
/*     tblIn       : The table to decode against, from DHT; null is a table   */
/*                   the file never defined, refused with a reason.           */
/*     piSymbolOut : Receives the symbol value, 0 to 255.                     */
/*     sReason     : Receives "" or why the code was rejected.                */
/*                                                                            */
/* Returns:                                                                   */
/*     int         : TRUE when a symbol was read, or when the stream stalled  */
/*                   at a marker short of the code -- the symbol is then 0    */
/*                   (Jpegbr_TryReportStarved); FALSE when the reader, the    */
/*                   table or the code is refused, or the file is truncated.  */
/*----------------------------------------------------------------------------*/
int JPEGBR_TryDecodeHuffman(JPEGBR_strctBitReader *brd, JPEGHT_strctHuffmanTable *tblIn,
    int *piSymbolOut, char sReason[])
{
    uint32_t uTop;
    int iFastIndex;
    int iEntry;
    int iLength;
    int iSymbolIndex;

    if (brd == 0 || piSymbolOut == 0)
    {   /* No reader, or nowhere to put the symbol: refused. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: invalid entropy reader/output");
        return(FALSE);
    }

    /* No symbol and no reason, until something below says otherwise. */
    (*piSymbolOut) = 0;
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    if (tblIn == 0)
    {   /* A scan naming a Huffman table the file never defined.  That   */
        /* is a malformed file rather than a caller bug, so it is        */
        /* refused with a reason.                                        */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the scan uses a Huffman table that was never defined");
        return(FALSE);
    }

    if (brd->JPEGBR_iCodeBits < 16)
    {   /* Top up toward a full-length code.  At a marker the       */
        /* refill stops and the rest reads as zero bits, so the     */
        /* code may be cut short (the bit reader's box says why).   */
        Jpegbr_GrowBuffer(brd);
    }

    /* The fast table is indexed by the top JPEG_HUFFMAN_FAST_BITS   */
    /* bits of the window.                                           */
    iFastIndex = (int)((brd->JPEGBR_uCodeBuffer >> (JPEGBR_WINDOW_BITS -
                                                    JPEG_HUFFMAN_FAST_BITS)) &
                       (uint32_t)(JPEG_HUFFMAN_FAST_SIZE - 1));
    iEntry     = (int)tblIn->JPEGHT_pFast[iFastIndex];

    if (iEntry < JPEG_HUFFMAN_NOT_FAST)
    {   /* Resolved in one lookup. */
        iLength = (int)tblIn->JPEGHT_pSize[iEntry];

        if (!Jpegbr_TryCheckRealBits(brd, iLength, "a Huffman code", sReason))
        {   /* The code would be read out of a truncated file's   */
            /* padding.                                           */
            return(FALSE);
        }

        if (iLength > brd->JPEGBR_iCodeBits)
        {   /* The window does not actually hold this whole code,   */
            /* which can only happen at the very end of a stalled   */
            /* stream, whose remaining bits are usually the         */
            /* encoder's padding.                                   */
            return(Jpegbr_TryReportStarved(brd, "a Huffman code", sReason));
        }

        /* The code is spent from the window, then its symbol looked up. */
        brd->JPEGBR_uCodeBuffer = brd->JPEGBR_uCodeBuffer << iLength;
        brd->JPEGBR_iCodeBits   = brd->JPEGBR_iCodeBits - iLength;
        Jpegbr_SpendRealBits(brd, iLength);

        /* The symbol the fast entry indexes, from the values array. */
        (*piSymbolOut) = (int)tblIn->JPEGHT_pValues[iEntry];

        /* The common case, and the reason the table exists. */
        return(TRUE);
    }

    /*------------------------------------------------------------------------*/
    /* The slow path: a code longer than the fast lookup covers.              */
    /*------------------------------------------------------------------------*/

    /* The window's top sixteen bits, the width maxcode is shifted to. */
    uTop = brd->JPEGBR_uCodeBuffer >> 16;

    for (iLength = JPEG_HUFFMAN_FAST_BITS + 1; ; iLength++)
    {   /* The first length whose maxcode exceeds the window is the   */
        /* code's length.  Index 17 holds 0xFFFFFFFF, past any        */
        /* sixteen-bit window, so this always terminates -- at 17     */
        /* when the bits match no code.                               */
        if (uTop < tblIn->JPEGHT_puMaxCode[iLength])
        {   /* Found it. */
            break;
        }
    }

    if (iLength == 17)
    {   /* Past every real length: the bits match no code in the       */
        /* table at all.  stb takes sixteen off its bit count and      */
        /* returns -1, its comment saying only "error! code not        */
        /* found"; this refuses, so nothing can act on a non-symbol.   */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the entropy stream holds a bit pattern that matches no code in the Huffman table, at byte %d", BYTER_Position(brd->JPEGBR_brSource));
        return(FALSE);
    }

    if (!Jpegbr_TryCheckRealBits(brd, iLength, "a long Huffman code", sReason))
    {   /* The code would be read out of a truncated file's padding. */
        return(FALSE);
    }

    if (iLength > brd->JPEGBR_iCodeBits)
    {   /* As above: only at the very end of a stalled stream. */
        return(Jpegbr_TryReportStarved(brd, "a long Huffman code", sReason));
    }

    /* The code's numeric value plus the table's per-length offset is   */
    /* the symbol's index. An addition instead of a search, which is    */
    /* the whole purpose of the delta table.                            */
    iSymbolIndex = (int)((brd->JPEGBR_uCodeBuffer >> (JPEGBR_WINDOW_BITS - iLength)) &
                         JPEGBR_arrBitMask[iLength]) +
                   tblIn->JPEGHT_piDelta[iLength];

    if (iSymbolIndex < 0 || iSymbolIndex >= tblIn->JPEGHT_iSymbolCount)
    {   /* The arithmetic landed outside the symbols this table       */
        /* actually defines. stb bounds-checks against a fixed 256;   */
        /* checking against the REAL count is tighter and catches a   */
        /* corrupt stream that stb would resolve to an undefined      */
        /* entry.                                                     */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: a Huffman code resolved to symbol index %d, but the table defines only %d symbols", iSymbolIndex, tblIn->JPEGHT_iSymbolCount);
        return(FALSE);
    }

    /* The code is spent from the window, then its symbol looked up. */
    brd->JPEGBR_iCodeBits   = brd->JPEGBR_iCodeBits - iLength;
    brd->JPEGBR_uCodeBuffer = brd->JPEGBR_uCodeBuffer << iLength;
    Jpegbr_SpendRealBits(brd, iLength);

    /* The symbol at that index, from the values array. */
    (*piSymbolOut) = (int)tblIn->JPEGHT_pValues[iSymbolIndex];

    /* A long code, resolved by the slow walk. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* JPEGBR_TryReceiveExtend:                                                   */
/*                                                                            */
/* Reads n raw bits and turns them into a signed coefficient by the           */
/* specification's EXTEND rule.                                               */
/*                                                                            */
/* Transcoded from stbi__extend_receive, which fuses the                      */
/* specification's separate RECEIVE and EXTEND steps because baseline         */
/* JPEG always does both together.                                            */
/*                                                                            */
/* THE RULE IS NOT TWO'S COMPLEMENT and that is the thing to hold on          */
/* to. With n bits read as a plain unsigned value v: if the TOP bit           */
/* of v is set the coefficient is v; if it is clear the coefficient           */
/* is v - 2^n + 1, a negative number. So n = 3 covers -7..-4 and              */
/* 4..7, with nothing in between -- the small values live at smaller          */
/* n, and zero is never coded at all.                                         */
/*                                                                            */
/* See JPEGBR_arrSignBias for the note about stb's comment on this            */
/* being inverted relative to its own code.                                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     brd        : The bit reader.  A null pointer is refused, as for        */
/*                  piValueOut.                                               */
/*     iBits      : How many bits the coefficient occupies, 0 to 15: the      */
/*                  sign table has an entry for each, and no coefficient of   */
/*                  8-bit data needs more; another is refused.                */
/*     piValueOut : Receives the signed coefficient.                          */
/*     sReason    : Receives "" or why the read failed.                       */
/*                                                                            */
/* Returns:                                                                   */
/*     int        : TRUE when a value was produced.                           */
/*----------------------------------------------------------------------------*/
int JPEGBR_TryReceiveExtend(JPEGBR_strctBitReader *brd, int iBits, int *piValueOut, char sReason[])
{
    uint32_t uRotated;
    int iSignBit;
    int iRaw;

    if (brd == 0 || piValueOut == 0)
    {   /* No reader, or nowhere to put the value: refused. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: invalid entropy reader/output");
        return(FALSE);
    }

    /* No value and no reason, until something below says otherwise. */
    (*piValueOut) = 0;
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    if (iBits < 0 || iBits > 15)
    {   /* A length no coefficient can have, and one past the sign         */
        /* table's sixteen entries (0 to 15), which a width of 16          */
        /* would index beyond.  Reached only from a corrupt Huffman        */
        /* symbol, or from a direct caller outside the documented range.   */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: a coefficient claims to occupy %d bits, which is outside 0 to 15", iBits);
        return(FALSE);
    }

    if (iBits == 0)
    {   /* Zero bits is a zero coefficient and consumes nothing. The   */
        /* rotate below would be a no-op anyway, but saying so here    */
        /* keeps the shift arithmetic away from the zero case, where   */
        /* the complementary count would be 32, outside C's range.     */
        return(TRUE);
    }

    if (brd->JPEGBR_iCodeBits < iBits)
    {   /* Top up. */
        Jpegbr_GrowBuffer(brd);
    }

    if (!Jpegbr_TryCheckRealBits(brd, iBits, "a coefficient", sReason))
    {   /* Reading past the real data of a truncated file. */
        return(FALSE);
    }

    if (brd->JPEGBR_iCodeBits < iBits)
    {   /* Still short: the stream has ended under us. */
        return(Jpegbr_TryReportStarved(brd, "a coefficient", sReason));
    }

    /* The sign is decided by the FIRST of the n bits, which is bit   */
    /* 31 of the left-aligned window.                                 */
    iSignBit = (int)(brd->JPEGBR_uCodeBuffer >> 31);

    /* Rotating left by n brings those n bits down to the bottom and   */
    /* carries the rest of the window round behind them, so one        */
    /* operation both extracts and consumes.                           */
    uRotated = (brd->JPEGBR_uCodeBuffer << iBits) |
               (brd->JPEGBR_uCodeBuffer >> (JPEGBR_WINDOW_BITS - iBits));

    /* The low n bits are the value, and clearing them leaves the   */
    /* window left-aligned on what is still unread.                 */
    brd->JPEGBR_uCodeBuffer = uRotated & ~JPEGBR_arrBitMask[iBits];
    iRaw                    = (int)(uRotated & JPEGBR_arrBitMask[iBits]);
    brd->JPEGBR_iCodeBits   = brd->JPEGBR_iCodeBits - iBits;
    Jpegbr_SpendRealBits(brd, iBits);

    if (iSignBit != 0)
    {   /* Top bit set: the value is positive and stands as it is. */
        (*piValueOut) = iRaw;
    }
    else
    {   /* Top bit clear: the value is negative and the bias applies. */
        (*piValueOut) = iRaw + JPEGBR_arrSignBias[iBits];
    }

    /* A signed coefficient, ready for dequantisation. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* JPEGBR_TryGetBits:                                                         */
/*                                                                            */
/* Reads n raw bits as an unsigned value, with no sign rule applied.          */
/*                                                                            */
/* Used by progressive decoding, where successive                             */
/* approximation reads correction bits that mean exactly what they            */
/* say. Baseline never calls it.                                              */
/*                                                                            */
/* Arguments:                                                                 */
/*     brd        : The bit reader.  A null pointer is refused, as for        */
/*                  piValueOut.                                               */
/*     iBits      : How many bits to take, 0 to 16; another is refused.       */
/*     piValueOut : Receives the unsigned value.                              */
/*     sReason    : Receives "" or why the read failed.                       */
/*                                                                            */
/* Returns:                                                                   */
/*     int        : TRUE when a value was produced.                           */
/*----------------------------------------------------------------------------*/
int JPEGBR_TryGetBits(JPEGBR_strctBitReader *brd, int iBits, int *piValueOut, char sReason[])
{
    uint32_t uRotated;

    if (brd == 0 || piValueOut == 0)
    {   /* No reader, or nowhere to put the value: refused. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: invalid entropy reader/output");
        return(FALSE);
    }

    /* No value and no reason, until something below says otherwise. */
    (*piValueOut) = 0;
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    if (iBits < 0 || iBits > 16)
    {   /* Outside what any JPEG field asks for. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: a raw bit read of %d bits is outside 0 to 16", iBits);
        return(FALSE);
    }

    if (iBits == 0)
    {   /* Nothing to read, and the rotate is skipped for the reason   */
        /* given in JPEGBR_TryReceiveExtend.                           */
        return(TRUE);
    }

    if (brd->JPEGBR_iCodeBits < iBits)
    {   /* Top up. */
        Jpegbr_GrowBuffer(brd);
    }

    if (!Jpegbr_TryCheckRealBits(brd, iBits, "raw bits", sReason))
    {   /* Reading past the real data of a truncated file. */
        return(FALSE);
    }

    if (brd->JPEGBR_iCodeBits < iBits)
    {   /* Still short: the stream has ended under us. */
        return(Jpegbr_TryReportStarved(brd, "raw bits", sReason));
    }

    /* The same rotate as JPEGBR_TryReceiveExtend, with no sign rule. */
    uRotated = (brd->JPEGBR_uCodeBuffer << iBits) |
               (brd->JPEGBR_uCodeBuffer >> (JPEGBR_WINDOW_BITS - iBits));

    /* The low n bits are the value; clearing them re-aligns the rest. */
    brd->JPEGBR_uCodeBuffer = uRotated & ~JPEGBR_arrBitMask[iBits];
    (*piValueOut)           = (int)(uRotated & JPEGBR_arrBitMask[iBits]);
    brd->JPEGBR_iCodeBits   = brd->JPEGBR_iCodeBits - iBits;
    Jpegbr_SpendRealBits(brd, iBits);

    /* n bits, unsigned, exactly as they appear. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* JPEGBR_TryGetBit:                                                          */
/*                                                                            */
/* Reads one bit.                                                             */
/*                                                                            */
/* RETURNS AN INTEGER FLAG WHERE stb RETURNS A MASK, and the difference is    */
/* worth stating. Its version hands back the masked sign bit --               */
/* 0x80000000 or 0 -- which every caller then uses as a truth value.          */
/* This version hands back TRUE or FALSE through pbValueOut, keeping          */
/* a truth result separate from a high-bit pattern that could be              */
/* mistaken for an arithmetic value.                                          */
/*                                                                            */
/* Arguments:                                                                 */
/*     brd        : The bit reader.  A null pointer is refused, as for        */
/*                  pbValueOut.                                               */
/*     pbValueOut : Receives the bit as TRUE or FALSE.                        */
/*     sReason    : Receives "" or why the read failed.                       */
/*                                                                            */
/* Returns:                                                                   */
/*     int        : TRUE when a bit was read, or when the stream stalled at   */
/*                  a marker -- the bit is then FALSE                         */
/*                  (Jpegbr_TryReportStarved); FALSE when the reader is       */
/*                  refused or the file is truncated.                         */
/*----------------------------------------------------------------------------*/
int JPEGBR_TryGetBit(JPEGBR_strctBitReader *brd, int *pbValueOut, char sReason[])
{
    uint32_t uBefore;

    if (brd == 0 || pbValueOut == 0)
    {   /* No reader, or nowhere to put the bit: refused. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: invalid entropy reader/output");
        return(FALSE);
    }

    /* No bit and no reason, until something below says otherwise. */
    (*pbValueOut) = FALSE;
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    if (brd->JPEGBR_iCodeBits < 1)
    {   /* Top up. */
        Jpegbr_GrowBuffer(brd);
    }

    if (!Jpegbr_TryCheckRealBits(brd, 1, "a bit", sReason))
    {   /* Reading past the real data of a truncated file. */
        return(FALSE);
    }

    if (brd->JPEGBR_iCodeBits < 1)
    {   /* Still short: the stream has ended under us. */
        return(Jpegbr_TryReportStarved(brd, "a bit", sReason));
    }

    /* The window kept as it was, then one bit spent from it. */
    uBefore                 = brd->JPEGBR_uCodeBuffer;
    brd->JPEGBR_uCodeBuffer = brd->JPEGBR_uCodeBuffer << 1;
    brd->JPEGBR_iCodeBits   = brd->JPEGBR_iCodeBits - 1;
    Jpegbr_SpendRealBits(brd, 1);

    /* The next bit is always bit 31 of the left-aligned window. */
    (*pbValueOut) = ((uBefore & 0x80000000u) != 0u);

    /* One bit off the top of the window. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* JPEGBR_PeekFast:                                                           */
/*                                                                            */
/* Returns the next JPEG_HUFFMAN_FAST_BITS bits WITHOUT consuming             */
/* them, as an index into a fast or fast-AC table.                            */
/*                                                                            */
/* NOT a Try function, and the reason is the whole point of a peek:           */
/* it spends no entropy bits, so any shortage is recorded during              */
/* refill for a later consuming read.  A stalled or truncated reader yields   */
/* what it holds -- any real bits still in the window, then zero padding --   */
/* which indexes whatever entry those bits name, entry 0 only when none are   */
/* left.  That entry may be a packed pair or the slow-path zero, depending    */
/* on the table, and either way the caller goes on to a read that             */
/* DOES check: JPEGBR_TrySpendBits or JPEGBR_TryDecodeHuffman.                */
/* Checking nine bits here as well would refuse a file that stops             */
/* with no marker just after a code shorter than nine bits.                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     brd         : The bit reader.  A null pointer is accepted and does     */
/*                   nothing, as for piPrefixOut.                             */
/*     piPrefixOut : Receives the nine-bit lookahead, 0 to 511.               */
/*                                                                            */
/* Returns:                                                                   */
/*     void        : Entropy bits are not spent; refill may advance source    */
/*                   bytes.                                                   */
/*----------------------------------------------------------------------------*/
void JPEGBR_PeekFast(JPEGBR_strctBitReader *brd, int *piPrefixOut)
{
    if (brd == 0 || piPrefixOut == 0)
    {   /* No reader, or nowhere to put the prefix: nothing to do. */
        return;
    }

    if (brd->JPEGBR_iCodeBits < JPEGBR_MAX_CODE_BITS)
    {   /* Top up the lookahead; a marker may still end the refill early. */
        Jpegbr_GrowBuffer(brd);
    }

    /* The window's top nine bits, read and left in place. */
    (*piPrefixOut) = (int)((brd->JPEGBR_uCodeBuffer >>
                            (JPEGBR_WINDOW_BITS - JPEG_HUFFMAN_FAST_BITS)) &
                           (uint32_t)(JPEG_HUFFMAN_FAST_SIZE - 1));
}

/*----------------------------------------------------------------------------*/
/* JPEGBR_TopUp:                                                              */
/*                                                                            */
/* Fills the window if it has fallen below the refill ceiling, purely         */
/* so that a marker sitting just past the current position gets               */
/* LATCHED into JPEGBR_iMarker where a caller can see it.                     */
/*                                                                            */
/* THIS EXISTS FOR THE RESTART CHECK AND FOR NOTHING ELSE.  At the            */
/* end of a restart interval the decoder has to ask "is the next              */
/* thing an RSTn?", and it cannot ask until the reader has actually           */
/* walked far enough to meet it -- the marker is discovered by the            */
/* refill, not by looking ahead in the source.  Without this the              */
/* marker is still sitting unread and the check reports "no restart           */
/* here" on a perfectly good file.                                            */
/*                                                                            */
/* Not a Try function: it spends no entropy bit -- the window's bits stay     */
/* unread -- though the refill advances the byte reader beneath it and may    */
/* latch a marker or reach the end of the data, which JPEGBR_bTruncated and   */
/* the stall state record.                                                    */
/*                                                                            */
/* Arguments:                                                                 */
/*     brd  : The bit reader; null is accepted and does nothing.              */
/*                                                                            */
/* Returns:                                                                   */
/*     void : The window, the marker, the real-bit count and the stall may    */
/*            change; no entropy bit is spent.                                */
/*----------------------------------------------------------------------------*/
void JPEGBR_TopUp(JPEGBR_strctBitReader *brd)
{
    if (brd == 0)
    {   /* No reader: nothing to top up. */
        return;
    }

    if (brd->JPEGBR_iCodeBits < JPEGBR_REFILL_CEILING)
    {   /* Below the ceiling, so a pending marker may not have been   */
        /* met yet. Growing is what discovers it.                     */
        Jpegbr_GrowBuffer(brd);
    }
}

/*----------------------------------------------------------------------------*/
/* JPEGBR_TrySpendBits:                                                       */
/*                                                                            */
/* Advances the window by a count the caller already knows, throwing          */
/* the bits away.                                                             */
/*                                                                            */
/* This is the consuming half of the fast-AC path: the table lookup           */
/* has already produced the run and the coefficient, so the bits              */
/* themselves carry no further information and only the ADVANCE is            */
/* needed.  Reading them with JPEGBR_TryGetBits would work and would          */
/* waste the mask-and-rotate the fast path exists to avoid.                   */
/*                                                                            */
/* It still refuses a truncated stream, because unlike a peek this            */
/* does consume, and a fast-AC hit resolved out of pure padding would         */
/* be a coefficient invented from nothing.                                    */
/*                                                                            */
/* Arguments:                                                                 */
/*     brd     : The bit reader.  A null pointer is refused.                  */
/*     iBits   : How many bits to discard, 1 to 16; another is refused.       */
/*     sReason : Receives "" or why the advance was refused.                  */
/*                                                                            */
/* Returns:                                                                   */
/*     int     : TRUE when the window advanced by iBits, or when the stream   */
/*               stalled at a marker short of them -- the shortfall           */
/*               tolerated, the window left as it was                         */
/*               (Jpegbr_TryReportStarved); FALSE when the reader or the      */
/*               count is refused, or the file is truncated.                  */
/*----------------------------------------------------------------------------*/
int JPEGBR_TrySpendBits(JPEGBR_strctBitReader *brd, int iBits, char sReason[])
{
    if (brd == 0)
    {   /* No reader: refused. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: invalid entropy reader/output");
        return(FALSE);
    }

    /* Stays "" unless a refusal below replaces it. */
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    if (iBits < 1 || iBits > JPEGBR_MAX_CODE_BITS)
    {   /* From the fast-AC path a length outside this range means the   */
        /* table was built wrong -- a defect rather than bad data; a     */
        /* direct caller asking for one is refused the same way.         */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: cannot spend %d bits; the fast-AC length is out of range", iBits);
        return(FALSE);
    }

    if (!Jpegbr_TryCheckRealBits(brd, iBits, "fast AC bits", sReason))
    {   /* Reaching past the real data of a truncated file. */
        return(FALSE);
    }

    if (brd->JPEGBR_iCodeBits < iBits)
    {   /* Short of iBits: the peek that produced the length can have   */
        /* run into a marker that left the window short.  What that     */
        /* means is Jpegbr_TryReportStarved's to decide.                */
        return(Jpegbr_TryReportStarved(brd, "fast AC bits", sReason));
    }

    /* The bits spent, with nothing kept from them. */
    brd->JPEGBR_uCodeBuffer = brd->JPEGBR_uCodeBuffer << iBits;
    brd->JPEGBR_iCodeBits   = brd->JPEGBR_iCodeBits - iBits;
    Jpegbr_SpendRealBits(brd, iBits);

    /* The window now starts at the coefficient after this pair. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Jpegbr_TryCheckRealBits:                                                   */
/*                                                                            */
/* Decides whether a request reaches past the data the file actually          */
/* contained.                                                                 */
/*                                                                            */
/* THIS IS THE ONE PLACE THIS READER IS STRICTER THAN ITS SOURCE, and         */
/* it is a real distinction rather than a preference:                         */
/*                                                                            */
/*   A MARKER WAS REACHED -- the entropy stream ended at a marker,            */
/*   usually where it was supposed to. The last MCU of a valid file           */
/*   routinely reads into the encoder's padding, so this passes and           */
/*   the padding is used, exactly as stb does -- and so does a scan           */
/*   cut short at a marker, whose remaining reads take zero bits.             */
/*   Refusing here would reject good files.                                   */
/*                                                                            */
/*   THE BYTES RAN OUT -- no marker was ever seen, so the file is cut         */
/*   short. stb does not distinguish these in its refill: its byte            */
/*   reader returns zeroes past the end; ours refuses the read, so            */
/*   the difference is knowable and is reported.                              */
/*                                                                            */
/* IT MUST BE CALLED BEFORE THE SHORTFALL DISAPPEARS. On byte exhaustion      */
/* the refill pads the window up past 24 bits, so by the time a read          */
/* looks at JPEGBR_iCodeBits the padding has already made the window          */
/* look healthy. Only the real-bit tally still knows.                         */
/*                                                                            */
/* Arguments:                                                                 */
/*     brd     : The bit reader.                                              */
/*     iBits   : How many bits the caller is about to take.                   */
/*     sWanted : What was being read, for the reason text.                    */
/*     sReason : Receives "" when the read may proceed, or the truncation     */
/*               message.                                                     */
/*                                                                            */
/* Returns:                                                                   */
/*     int     : TRUE when the caller may proceed; FALSE when the request     */
/*               reaches past a truncated file's real data.                   */
/*----------------------------------------------------------------------------*/
static int Jpegbr_TryCheckRealBits(JPEGBR_strctBitReader *brd, int iBits, const char *sWanted,
    char sReason[])
{
    /* Stays "" unless the refusal below replaces it. */
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    if (brd->JPEGBR_bTruncated && iBits > brd->JPEGBR_iRealBits)
    {   /* The request reaches past the last byte the file actually    */
        /* held, in a stream that never met a marker. The refill has   */
        /* already padded the window with zeroes, so without this      */
        /* check the read would quietly succeed and hand back          */
        /* padding as data -- which is precisely how a truncated       */
        /* JPEG decodes to a half-image with no complaint anywhere.    */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the entropy data ended while reading %s, with no marker to end it; the file is truncated", sWanted);
        return(FALSE);
    }

    /* Either the bits are real, or a marker ended the stream legally   */
    /* and padding is the correct answer.                               */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Jpegbr_SpendRealBits:                                                      */
/*                                                                            */
/* Debits the real-bit tally when bits are consumed.                          */
/*                                                                            */
/* Floors at zero rather than going negative, because once the window is      */
/* into its padding every further read is spending nothing real, and the      */
/* tally is kept a count of real bits left.  A negative count would not       */
/* change the truncation test above -- a request of any bits already          */
/* exceeds zero, so it is refused either way -- but it would stop meaning     */
/* anything.                                                                  */
/*                                                                            */
/* Arguments:                                                                 */
/*     brd   : The bit reader.                                                */
/*     iBits : How many bits were just taken from the window.                 */
/*                                                                            */
/* Returns:                                                                   */
/*     void  : The tally is reduced.                                          */
/*----------------------------------------------------------------------------*/
static void Jpegbr_SpendRealBits(JPEGBR_strctBitReader *brd, int iBits)
{
    if (brd->JPEGBR_iRealBits > iBits)
    {   /* Still some real data left in the window. */
        brd->JPEGBR_iRealBits = brd->JPEGBR_iRealBits - iBits;
    }
    else
    {   /* Spent everything real that was buffered. */
        brd->JPEGBR_iRealBits = 0;
    }
}

/*----------------------------------------------------------------------------*/
/* Jpegbr_TryReportStarved:                                                   */
/*                                                                            */
/* Decides what a request the window cannot satisfy AT ALL means.             */
/*                                                                            */
/* Reached only when the refill could not bring the window up to the          */
/* requested width, which after a successful refill means the stream has      */
/* stalled on a marker and the caller is reading past it, which this reader   */
/* takes for the encoder's padding (the bit reader record's WHY THERE ARE     */
/* TWO BIT COUNTS box says this cannot be proved).  The truncated case is     */
/* caught earlier, by Jpegbr_TryCheckRealBits, because it has to be checked   */
/* BEFORE the padding makes the shortfall invisible.                          */
/*                                                                            */
/* A scan whose data stops at a marker early -- at once, even, with no        */
/* entropy bytes at all -- therefore reads on as zero bits, and such a file   */
/* decodes.  That is stb's behaviour, inherited: stbi__grow_buffer_unsafe     */
/* sets its no-more flag at a marker and shifts in zeroes from then on.       */
/*                                                                            */
/* Arguments:                                                                 */
/*     brd     : The bit reader.                                              */
/*     sWanted : What was being read, for the reason text.                    */
/*     sReason : Receives "" when the stall is tolerated, or the truncation   */
/*               message.                                                     */
/*                                                                            */
/* Returns:                                                                   */
/*     int     : TRUE when the caller should carry on with zeroes; FALSE      */
/*               when the file is truncated.                                  */
/*----------------------------------------------------------------------------*/
static int Jpegbr_TryReportStarved(JPEGBR_strctBitReader *brd, const char *sWanted, char sReason[])
{
    /* Stays "" unless the refusal below replaces it. */
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    if (brd->JPEGBR_bTruncated)
    {   /* The data ended without a marker: the file is incomplete. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the entropy data ended while reading %s, with no marker to end it; the file is truncated", sWanted);
        return(FALSE);
    }

    /* A marker ended the stream: the shortfall is tolerated as the        */
    /* encoder's padding, and the out values the callers already set are   */
    /* already zero.                                                       */
    return(TRUE);
}

/*-----------------------------------------------------------------------------*/
/* JPEGBW_Init:                                                                */
/*                                                                             */
/* Binds the writer to the byte sink the finished stream goes into.            */
/*                                                                             */
/* Arguments:                                                                  */
/*     bwr    : The bit writer to set up.  A null pointer is refused, as for   */
/*              bwSink.                                                        */
/*     bwSink : The writer that receives the stuffed bytes.                    */
/*                                                                             */
/* Returns:                                                                    */
/*     int    : TRUE when ready to accept bits; FALSE when either pointer is   */
/*              null.                                                          */
/*-----------------------------------------------------------------------------*/
int JPEGBW_Init(JPEGBW_strctBitWriter *bwr, BYTEW_strctWriter *bwSink)
{
    if (bwr == 0 || bwSink == 0)
    {   /* No writer, or no sink to bind: refused. */
        return(FALSE);
    }

    /* The sink, an empty accumulator, and an empty stage. */
    bwr->JPEGBW_bwSink       = bwSink;
    bwr->JPEGBW_uAccumulator = 0;
    bwr->JPEGBW_iBitCount    = 0;
    bwr->JPEGBW_iStageCount  = 0;

    /* Ready.  Nothing is allocated, the stage being part of the record,   */
    /* and the sink stays the caller's.                                    */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* JPEGBW_WriteBits:                                                          */
/*                                                                            */
/* Appends the low iCount bits of iValue, most significant first.  Whole      */
/* bytes go to the record's stage as they form, each 0xFF with its stuffed    */
/* zero, and the stage to the sink when it nears full.                        */
/*                                                                            */
/* Arguments:                                                                 */
/*     bwr    : The bit writer, its sink bound.  A null pointer, or a writer  */
/*              with no sink, is refused.                                     */
/*     iValue : The bits, in the low iCount positions; any above them are     */
/*              ignored.                                                      */
/*     iCount : How many to take, 0 to 32; zero does nothing, another is      */
/*              refused.                                                      */
/*                                                                            */
/* Returns:                                                                   */
/*     int    : TRUE when all the bits are taken; FALSE when the writer or    */
/*              the count is refused, or when the sink refused a stage (a     */
/*              fixed sink full, its BYTEW_bOverflow set).                    */
/*----------------------------------------------------------------------------*/
int JPEGBW_WriteBits(JPEGBW_strctBitWriter *bwr, int iValue, int iCount)
{
    uint32_t uChunk;
    int iTake;
    int iByte;

    if (bwr == 0 || bwr->JPEGBW_bwSink == 0 || iCount < 0 || iCount > 32)
    {   /* No writer, no sink, or a count outside 0 to 32: refused. */
        return(FALSE);
    }

    if (bwr->JPEGBW_iStageCount > JPEGBW_STAGE_BYTES - JPEGBW_STAGE_HEADROOM)
    {   /* The stage might not hold what this call completes: it goes to the   */
        /* sink first, so the stores below never need a check.                 */
        if (!Jpegbw_Commit(bwr))
        {   /* The sink refused the run; the partial output is abandoned. */
            return(FALSE);
        }
    }

    while (iCount > 0)
    {   /* One chunk of up to JPEGBW_CHUNK_BITS bits per iteration, the     */
        /* highest first -- once, for every code JPEG writes.  The chunk    */
        /* keeps pending bits plus new ones within 32, so the shift below   */
        /* cannot lose a bit off the top.                                   */
        iTake = iCount;

        if (iTake > JPEGBW_CHUNK_BITS)
        {   /* A value longer than one chunk: its top part first. */
            iTake = JPEGBW_CHUNK_BITS;
        }

        /* The chunk's bits, taken from just below those still to come and   */
        /* masked to their width, then shifted in under the pending ones.    */
        iCount = iCount - iTake;
        uChunk = ((uint32_t)iValue >> iCount) & ((UINT32_C(1) << iTake) - UINT32_C(1));
        bwr->JPEGBW_uAccumulator = (bwr->JPEGBW_uAccumulator << iTake) | uChunk;
        bwr->JPEGBW_iBitCount    = bwr->JPEGBW_iBitCount + iTake;

        while (bwr->JPEGBW_iBitCount >= 8)
        {   /* One whole byte per iteration, the oldest bits first: the   */
            /* eight just below the newer pending ones.                   */
            bwr->JPEGBW_iBitCount = bwr->JPEGBW_iBitCount - 8;
            iByte = (int)((bwr->JPEGBW_uAccumulator >> bwr->JPEGBW_iBitCount) & UINT32_C(0xFF));
            bwr->JPEGBW_arrStage[bwr->JPEGBW_iStageCount] = (uint8_t)iByte;
            bwr->JPEGBW_iStageCount = bwr->JPEGBW_iStageCount + 1;

            if (iByte == 0xFF)
            {   /* A literal 0xFF must be followed by a zero, or the   */
                /* decoder reads it as the start of a marker.          */
                bwr->JPEGBW_arrStage[bwr->JPEGBW_iStageCount] = 0x00;
                bwr->JPEGBW_iStageCount = bwr->JPEGBW_iStageCount + 1;
            }
        }

        /* Only the pending bits stay: the whole bytes above them are in   */
        /* the stage, and clearing them keeps the next shift from          */
        /* carrying them off the top.                                      */
        bwr->JPEGBW_uAccumulator = bwr->JPEGBW_uAccumulator & ((UINT32_C(1) << bwr->JPEGBW_iBitCount) - UINT32_C(1));
    }

    /* All requested bits reached the accumulator or the stage. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Jpegbw_Commit:                                                             */
/*                                                                            */
/* Appends the stage's bytes to the sink in one call and empties it.  The     */
/* sink checks its room once for the whole run -- the point of the stage --   */
/* and a fixed sink too full to take it refuses the run before any byte of    */
/* it is placed and sets its BYTEW_bOverflow, which the encoder answers as    */
/* an output buffer too small.                                                */
/*                                                                            */
/* Arguments:                                                                 */
/*     bwr : the bit writer, its sink bound.                                  */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE with the stage empty and its bytes in the sink; FALSE when  */
/*         the sink refused them (the stage is then left as it was).          */
/*----------------------------------------------------------------------------*/
static int Jpegbw_Commit(JPEGBW_strctBitWriter *bwr)
{
    if (!BYTEW_WriteBytes(bwr->JPEGBW_bwSink, IMG_Bytes(bwr->JPEGBW_arrStage, JPEGBW_STAGE_BYTES), 0,
                          bwr->JPEGBW_iStageCount))
    {   /* The sink refused the run (an empty run is always taken). */
        return(FALSE);
    }

    /* The run is in the sink: the stage starts again from its beginning. */
    bwr->JPEGBW_iStageCount = 0;
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* JPEGBW_Flush:                                                              */
/*                                                                            */
/* Pads the final partial byte with one-bits, then appends everything still   */
/* staged to the sink.                                                        */
/*                                                                            */
/* CALLING THIS IS NOT OPTIONAL.  Up to seven coded bits can be               */
/* sitting in the accumulator when the last block finishes, and they          */
/* are real data -- losing them truncates the last MCU of every image         */
/* whose bit count is not a multiple of eight, which is nearly all of         */
/* them.  And the stage can hold hundreds of finished bytes the sink has not  */
/* yet seen: until the flush, the sink is not the stream.                     */
/*                                                                            */
/* Arguments:                                                                 */
/*     bwr : The bit writer, its sink bound.  A null pointer, or a writer     */
/*           with no sink, is refused.                                        */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the sink holds every coded bit; FALSE when the writer  */
/*           is refused or the sink refused a run (a fixed sink full).        */
/*----------------------------------------------------------------------------*/
int JPEGBW_Flush(JPEGBW_strctBitWriter *bwr)
{
    if (bwr == 0 || bwr->JPEGBW_bwSink == 0)
    {   /* No writer, or no sink: refused. */
        return(FALSE);
    }

    if (bwr->JPEGBW_iBitCount > 0)
    {   /* A part-formed byte: padded with ones, as the type's comment   */
        /* says, up to the byte's end; WriteBits then stages it and      */
        /* stuffs it if it became 0xFF.                                  */
        if (!JPEGBW_WriteBits(bwr, (1 << (8 - bwr->JPEGBW_iBitCount)) - 1, 8 - bwr->JPEGBW_iBitCount))
        {   /* The padding could not be taken: the sink refused a run. */
            return(FALSE);
        }
    }

    /* Every staged byte to the sink: TRUE when it holds every coded bit. */
    return(Jpegbw_Commit(bwr));
}

/*----------------------------------------------------------------------------*/
/* JPEG_TryReadHeader:                                                        */
/*                                                                            */
/* Reads a JPEG's markers up to and including its frame header and            */
/* stops, without touching a single pixel.                                    */
/*                                                                            */
/* The sibling of PNG_TryReadHeader: a caller can choose an image by          */
/* its dimensions before deciding to decode it, for the work of               */
/* reading the front of the file instead of a full entropy decode.            */
/*                                                                            */
/* HOW FAR IT ACTUALLY READS.  The frame header may sit behind any            */
/* number of table and application segments, so this walks them all,          */
/* parsing what it understands and skipping what it does not, and             */
/* returns the moment a start-of-frame marker has been parsed.  On a          */
/* typical file that is a few hundred bytes; on a file with a large           */
/* embedded color profile it may be more, and there is no shortcut            */
/* because the format allows the segments in any order.                       */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData : The buffer holding the file; a null one is refused.         */
/*     iOffset  : Index of the first byte of the JPEG.                        */
/*     iLength  : How many bytes of mbufData belong to it.                    */
/*     ppHdrOut : Receives the header; 0 on failure.  A null pointer is       */
/*                refused, as is a null buffer.                               */
/*     sReason  : Receives "" on success, or why it was refused.              */
/*                                                                            */
/* Returns:                                                                   */
/*     int      : TRUE when *ppHdrOut describes a JPEG this library could go  */
/*                on to decode.                                               */
/*----------------------------------------------------------------------------*/
int JPEG_TryReadHeader(IMG_strctBytes mbufData, int iOffset, int iLength,
    JPEGH_strctHeader **ppHdrOut, char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    BYTER_strctReader brIn;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    if (ppHdrOut == 0)
    {   /* Nowhere to put the header: refused. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: missing header output");
        return(FALSE);
    }

    /* Fail closed: no header unless the walk below finds one. */
    (*ppHdrOut) = 0;
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    if (pData == 0)
    {   /* Missing argument, not bad data. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: null source data");
        return(FALSE);
    }

    if (!IMGDEC_TryValidateWindow(IMG_Bytes(pData, iDataLength), iOffset, iLength,
                                  sReason))
    {   /* A window that does not lie inside the buffer. */
        return(FALSE);
    }

    /* A reader over the window, offsets counting from the file's start. */
    BYTER_Init(&brIn, IMG_Bytes(pData, iDataLength), iOffset, iLength);

    /* The walk stops at the frame header rather than running to the    */
    /* end of the file, which is the whole point of this entry point.   */
    return(JPEG_TryWalkToFrameHeader(&brIn, 0, 0, 0, ppHdrOut, sReason));
}

/*----------------------------------------------------------------------------*/
/* JPEG_TryWalkToFrameHeader:                                                 */
/*                                                                            */
/* The marker walk: reads segments from the current position until a          */
/* start-of-frame has been parsed, gathering the tables on the way.           */
/*                                                                            */
/* THE TABLE ARRAYS ARE OPTIONAL, and that is what lets one walker            */
/* serve both callers.  JPEG_TryReadHeader wants geometry and passes          */
/* null for both, so the DQT and DHT segments are parsed for VALIDITY -- a    */
/* malformed table still refuses the file -- and their contents are then      */
/* discarded.  The full decoder passes real arrays and keeps them.  Parsing   */
/* but discarding is deliberate: a header reader that skipped the table       */
/* checks could report a size for an image the full decoder would refuse.     */
/* The checks are the parsers' own, not a complete test of a table's          */
/* legality.                                                                  */
/*                                                                            */
/* WHY IT STOPS AT SOF RATHER THAN AT SOS.  The frame header is the last      */
/* thing this read needs about the IMAGE -- its size and its components;      */
/* the tables and markers after it serve the scans that encode it, though     */
/* an APP14 there can still change how its colors are read at decode.         */
/* Stopping here is what makes the header read cheap, and it is where stb's   */
/* own stbi__decode_jpeg_header stops for the same reason.                    */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo       : Reader positioned at the start of the file.  A null       */
/*                  pointer is refused, as for ppHdrOut.                      */
/*     arrQuantIo : Receives the dequantisation tables, four rows of 64 in    */
/*                  NATURAL order; null to discard them.                      */
/*     arrHuffIo  : Receives the Huffman tables, DC 0 to 3 then AC 0 to 3;    */
/*                  null to discard them.                                     */
/*     tsIo       : The table store a kept table is built over (a DQT row, a  */
/*                  DHT record and its arrays) and, with its frame room set,  */
/*                  the header's own record; or null for tables and a header  */
/*                  the parsers allocate.                                     */
/*     ppHdrOut   : Receives the header; 0 on failure.                        */
/*     sReason    : Receives "" or why the file was refused.                  */
/*                                                                            */
/* Returns:                                                                   */
/*     int        : TRUE when a frame header was reached and parsed.          */
/*----------------------------------------------------------------------------*/
int JPEG_TryWalkToFrameHeader(BYTER_strctReader *brIo, int *arrQuantIo[],
    JPEGHT_strctHuffmanTable *arrHuffIo[], JPEGTS_strctTableStore *tsIo,
    JPEGH_strctHeader **ppHdrOut, char sReason[])
{
    char sMarkerText[sizeof("SOF14 (differential arithmetic progressive)")];

    JPEGH_strctHeader *hdrNew;
    int             iMarker;
    int             iByte;
    int             i;

    /* No header yet; one made below is this walk's until it is handed over. */
    hdrNew = 0;

    if (brIo == 0 || ppHdrOut == 0)
    {   /* No reader, or nowhere to put the header: refused. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: invalid header reader/output");
        goto JPEG_TryWalkToFrameHeader_error_cleanup;
    }

    /* Fail closed, and the header fills in as the segments pass. */
    (*ppHdrOut) = 0;
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    if (tsIo != 0 && tsIo->JPEGTS_pFrame != 0)
    {   /* With a store's frame room: the header is the store's record,     */
        /* its component records the store's, reached through the store's   */
        /* pointer array, one pointer per record, so ParseSof fills them    */
        /* rather than allocating; nothing of it is freed by a release.     */
        hdrNew = tsIo->JPEGTS_pFrame;
        JPEGH_Init(hdrNew);

        for (i = 0; i < JPEG_DECODE_COMPONENTS; i++)
        {   /* One of the store's component records per pointer. */
            tsIo->JPEGTS_ppComponents[i] = &tsIo->JPEGTS_pComponents[i];
        }

        hdrNew->JPEGH_ppComponents     = tsIo->JPEGTS_ppComponents;
        hdrNew->JPEGH_iComponentsLength = JPEG_DECODE_COMPONENTS;
    }
    else
    {   /* No store: the header is allocated. */
        hdrNew = malloc(sizeof(*hdrNew));

        if (hdrNew == 0)
        {   /* Out of memory before anything was made: refused. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not allocate the frame header");
            goto JPEG_TryWalkToFrameHeader_error_cleanup;
        }

        /* The record is this walk's; Jpeg_TryParseSof makes its components. */
        JPEGH_Init(hdrNew);
        hdrNew->JPEGH_bOwnRecord = TRUE;
    }

    /* Defaults for the fields the optional segments fill in. A file   */
    /* with no DRI has no restart interval, and -1 is the "no Adobe    */
    /* segment was seen" value stb uses, chosen because 0, 1 and 2     */
    /* are all real transforms.                                        */
    hdrNew->JPEGH_iRestartInterval = 0;
    hdrNew->JPEGH_bHasJfif         = FALSE;
    hdrNew->JPEGH_iAdobeTransform  = -1;

    if (!JPEG_TryReadMarker(brIo, &iMarker, sReason))
    {   /* No marker at all where the file starts. The marker reader's own   */
        /* message is accurate but low-level -- it reports the byte it       */
        /* found -- and the useful thing to tell a caller here is that       */
        /* THIS IS NOT A JPEG, which is overwhelmingly the reason a          */
        /* file fails at its very first byte. The precise finding is         */
        /* kept after the colon rather than replaced.                        */
        Jpeg_PrefixReason(sReason, IMG_REASON_BYTES, "JPEG: the data does not begin with an SOI marker, so it is not a JPEG: ");
        goto JPEG_TryWalkToFrameHeader_error_cleanup;
    }

    if (iMarker != JPEG_MARKER_SOI)
    {   /* A marker, but the wrong one. Distinguished from the case   */
        /* above because a file that starts with a real marker is     */
        /* damaged or truncated rather than a different format        */
        /* altogether, and those want different investigations.       */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: expected SOI, found %s", JPEG_MarkerToText(iMarker, sMarkerText, (int)sizeof(sMarkerText)));
        goto JPEG_TryWalkToFrameHeader_error_cleanup;
    }

    for (;;)
    {   /* One marker per iteration, until the frame header or an   */
        /* error ends it.                                           */

        /* PADDING BETWEEN SEGMENTS IS SCANNED PAST, as stb's header     */
        /* walk scans past it ("some files have extra padding after      */
        /* their blocks"): a byte that is not 0xFF opens no marker, so   */
        /* it is skipped, one at a time, up to the next 0xFF or the      */
        /* end of the data.  Only this walk does so -- after the frame   */
        /* header, stb refuses such a byte, and so does this library.    */
        while (BYTER_TryPeekU8(brIo, &iByte) && iByte != 0xFF)
        {   /* One padding byte per iteration, passed over. */
            BYTER_TrySkip(brIo, 1);
        }

        if (!JPEG_TryReadMarker(brIo, &iMarker, sReason))
        {   /* No marker where one was due, with the padding passed. */
            if (BYTER_Remaining(brIo) == 0)
            {   /* The data ended -- at once, or after a lone 0xFF or a    */
                /* stuffed pair at its very end -- with no frame header.   */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: no frame header before the end of the data");
            }
            else
            {   /* Data remains, so the reader met a stuffed 0xFF00, which   */
                /* names no marker (stb refuses it too); its own reason,     */
                /* with the offset, is kept behind this walk's.              */
                Jpeg_PrefixReason(sReason, IMG_REASON_BYTES, "JPEG: no frame header: ");
            }

            goto JPEG_TryWalkToFrameHeader_error_cleanup;
        }

        if (JPEG_IsStartOfFrame(iMarker))
        {   /* The thing we came for. Everything else in the loop is   */
            /* preamble to it.                                         */
            hdrNew->JPEGH_bProgressive = (iMarker == JPEG_MARKER_SOF2);

            if (!Jpeg_TryParseSof(brIo, hdrNew, sReason))
            {   /* A frame header that contradicts itself. */
                goto JPEG_TryWalkToFrameHeader_error_cleanup;
            }

            /* Handed to the caller only now that the frame header has parsed. */
            (*ppHdrOut) = hdrNew;

            /* The frame header parsed, every segment before it accepted. */
            return(TRUE);
        }

        if (!Jpeg_TryProcessSegment(brIo, iMarker, hdrNew, arrQuantIo, arrHuffIo, tsIo,
                                    sReason))
        {   /* A segment that is malformed, a coding this library does   */
            /* not implement, or no memory for a table it builds.        */
            goto JPEG_TryWalkToFrameHeader_error_cleanup;
        }
    }

JPEG_TryWalkToFrameHeader_error_cleanup:
    /* Tables already kept stay the caller's; only the header made here is   */
    /* released, and a store's record is not freed.                          */
    JPEGH_Release(&hdrNew);

    /* A refusal: no header handed to the caller. */
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* JPEG_TryReadMarker:                                                        */
/*                                                                            */
/* Reads the next marker, skipping any fill bytes before it.                  */
/*                                                                            */
/* A MARKER IS 0xFF FOLLOWED BY SOMETHING THAT IS NEITHER 0x00 NOR            */
/* 0xFF.  Repeated 0xFF bytes are legal padding, so the second byte           */
/* is read in a loop; 0xFF 0x00 is a stuffed literal that only                */
/* appears inside entropy-coded data and is not a marker at all.              */
/*                                                                            */
/* Transcoded from stb's stbi__get_marker, with one deviation stated          */
/* here: STB RETURNS A SENTINEL WHERE THIS RETURNS FALSE.  Its                */
/* function hands back 0xFF for "no marker" and leaves the caller to          */
/* notice; this library's contract is a success flag and a reason.            */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo        : Reader positioned where a marker is expected.  A null    */
/*                   pointer is refused, as for piMarkerOut.                  */
/*     piMarkerOut : Receives the marker's second byte; JPEG_MARKER_NONE on   */
/*                   failure.                                                 */
/*     sReason     : Receives "" or why no marker was found.                  */
/*                                                                            */
/* Returns:                                                                   */
/*     int         : TRUE when a marker was read.                             */
/*----------------------------------------------------------------------------*/
int JPEG_TryReadMarker(BYTER_strctReader *brIo, int *piMarkerOut, char sReason[])
{
    int iByte;

    if (brIo == 0 || piMarkerOut == 0)
    {   /* No reader, or nowhere to put the marker: refused. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: invalid marker reader/output");
        return(FALSE);
    }

    /* Fail closed: no marker until the end says so. */
    (*piMarkerOut) = JPEG_MARKER_NONE;
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    if (!BYTER_TryReadU8(brIo, &iByte))
    {   /* No bytes left at all. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: expected a marker at offset %d but the data ended", BYTER_Position(brIo));
        return(FALSE);
    }

    if (iByte != 0xFF)
    {   /* Whatever this is, it is not the start of a marker. Naming   */
        /* the byte and the offset is what makes a desynchronised      */
        /* parse diagnosable rather than merely failed.                */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: expected 0xFF to open a marker at offset %d but found 0x%02X", (BYTER_Position(brIo) - 1), (unsigned int)(iByte));
        return(FALSE);
    }

    for (;;)
    {   /* Consume the run of fill bytes, if there is one. */
        if (!BYTER_TryReadU8(brIo, &iByte))
        {   /* A 0xFF at the very end of the data names nothing. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the data ends with an unterminated marker at offset %d", BYTER_Position(brIo));
            return(FALSE);
        }

        if (iByte != JPEG_MARKER_FILL)
        {   /* The first byte after the fill run is the marker. */
            break;
        }
    }

    if (iByte == JPEG_MARKER_STUFF)
    {   /* 0xFF 0x00 is a stuffed literal inside entropy data, never   */
        /* a marker. Reaching one here can mean the parse has walked   */
        /* into a scan, or the file has malformed marker bytes.        */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: found a stuffed 0xFF00 where a marker was expected, at offset %d", (BYTER_Position(brIo) - 2));
        return(FALSE);
    }

    /* Past the fill and not a stuffed zero, so this is the marker. */
    (*piMarkerOut) = iByte;

    /* A real marker, with any fill before it consumed. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_TryProcessSegment:                                                    */
/*                                                                            */
/* Handles one non-frame marker: parses it when this library                  */
/* understands it, skips it when it is harmless, refuses it when it           */
/* names a coding that is not implemented.                                    */
/*                                                                            */
/* THE THREE OUTCOMES ARE DELIBERATELY DIFFERENT and the difference           */
/* is the same one PNG draws between critical and ancillary chunks.           */
/* A table segment is parsed because the pixels depend on it.  An             */
/* application segment is read only for the two that decide how its colors    */
/* are taken -- APP0's JFIF identity and APP14's Adobe transform -- and       */
/* skipped otherwise, like a comment, because nothing else in the image       */
/* depends on it and refusing a file over a comment we do not recognize       */
/* would reject files every other decoder displays.  An arithmetic-coded or   */
/* lossless frame is refused because decoding it wrongly would produce        */
/* confident wrong output, which is the failure this whole layer exists to    */
/* prevent.                                                                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo        : Reader positioned just past the marker.                  */
/*     iMarker     : The marker's second byte.                                */
/*     hdrIo       : Header being filled in; DRI and APP14 land here.         */
/*     arrQuantIo  : Dequantisation tables, or null to discard.               */
/*     arrHuffIo   : Huffman tables, or null to discard.                      */
/*     tsIo        : The table store whose rows and records the DQT and DHT   */
/*                   parsers build into, or null to have each table           */
/*                   allocated.                                               */
/*     sReason     : Receives "" or why the segment was refused.              */
/*                                                                            */
/* Returns:                                                                   */
/*     int         : TRUE when the segment was handled and the reader sits    */
/*                   at the next marker.                                      */
/*----------------------------------------------------------------------------*/
static int Jpeg_TryProcessSegment(BYTER_strctReader *brIo, int iMarker, JPEGH_strctHeader *hdrIo,
    int *arrQuantIo[], JPEGHT_strctHuffmanTable *arrHuffIo[], JPEGTS_strctTableStore *tsIo,
    char sReason[])
{
    char sMarkerText[sizeof("SOF14 (differential arithmetic progressive)")];

    int iLength;

    /* Stays "" unless a refusal below replaces it. */
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    if (iMarker == JPEG_MARKER_SOI)
    {   /* A second SOI, before the frame header or between scans --   */
        /* this is called from both, so the message names no place.    */
        /* The format has no nesting, so this is a damaged or          */
        /* concatenated file.                                          */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: a second SOI appeared inside the file");
        return(FALSE);
    }

    if (iMarker == JPEG_MARKER_EOI)
    {   /* The file ended without ever describing an image. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: EOI reached before any frame header");
        return(FALSE);
    }

    if (iMarker == JPEG_MARKER_SOS)
    {   /* A scan cannot precede the frame it belongs to; without the   */
        /* frame header there is nothing to say how to read it.         */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: SOS appeared before the frame header");
        return(FALSE);
    }

    if (JPEG_IsRestart(iMarker) || iMarker == JPEG_MARKER_TEM)
    {   /* Standalone markers carrying no segment.  They have no business    */
        /* here -- restarts belong inside a scan -- and, with no length,     */
        /* they must not reach the segment reading below; they are           */
        /* refused, as stb's stbi__process_marker refuses a marker it does   */
        /* not know.  Reached before the frame header and between scans      */
        /* alike, so the message names no place.                             */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: unexpected standalone marker %s outside a scan", JPEG_MarkerToText(iMarker, sMarkerText, (int)sizeof(sMarkerText)));
        return(FALSE);
    }

    if (JPEG_IsUnsupportedFrame(iMarker))
    {   /* A frame this library will not decode. Named exactly,         */
        /* because "unsupported" alone sends the reader looking for a   */
        /* corrupt file when what they have is a legal one of a kind    */
        /* nothing here reads.                                          */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: %s frames are not supported; only baseline, extended sequential and progressive Huffman frames are", JPEG_MarkerToText(iMarker, sMarkerText, (int)sizeof(sMarkerText)));
        return(FALSE);
    }

    if (iMarker == JPEG_MARKER_DAC)
    {   /* Arithmetic coding, which stb's own header lists as not   */
        /* supported, as here.                                      */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: arithmetic coding is not supported");
        return(FALSE);
    }

    /*------------------------------------------------------------------------*/
    /* Everything from here carries a segment, so read its length.            */
    /*------------------------------------------------------------------------*/

    if (!Jpeg_TryReadSegmentLength(brIo, iMarker, &iLength, sReason))
    {   /* A length that is absent, too small to include itself, or   */
        /* longer than the data that follows it.                      */
        return(FALSE);
    }

    if (iMarker == JPEG_MARKER_DQT)
    {   /* Quantisation tables. */
        return(Jpeg_TryParseDqt(brIo, iLength, arrQuantIo, tsIo, sReason));
    }

    if (iMarker == JPEG_MARKER_DHT)
    {   /* Huffman tables. */
        return(Jpeg_TryParseDht(brIo, iLength, arrHuffIo, tsIo, sReason));
    }

    if (iMarker == JPEG_MARKER_DRI)
    {   /* Restart interval. */
        return(Jpeg_TryParseDri(brIo, iLength, hdrIo, sReason));
    }

    if (iMarker >= JPEG_MARKER_APP0 && iMarker <= JPEG_MARKER_APP15)
    {   /* An application segment. Two of the sixteen say something   */
        /* this library cares about; the rest are skipped whole.      */
        return(Jpeg_TryParseApp(brIo, iMarker, iLength, hdrIo, sReason));
    }

    if (iMarker == JPEG_MARKER_COM)
    {   /* A comment. Nothing in the image depends on it. */
        return(Jpeg_TrySkipSegmentBody(brIo, iLength, iMarker, sReason));
    }

    if (iMarker == JPEG_MARKER_DNL)
    {   /* Define number of lines: the deferred-height form, where    */
        /* SOF declares height 0 and this segment supplies it after   */
        /* the first scan. Legal, and refused: a header reader that   */
        /* reported height 0 would be worse than one that says it     */
        /* cannot tell.                                               */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: deferred height (DNL) is not supported");
        return(FALSE);
    }

    /*------------------------------------------------------------------------*/
    /* Anything else with a length is skipped, on the reading that a          */
    /* marker this file does not know says nothing about the pixels:          */
    /* the call PNG makes for an ancillary chunk.  This is a departure        */
    /* from the source, whose stbi__process_marker refuses one as an          */
    /* "unknown marker".                                                      */
    /*------------------------------------------------------------------------*/

    return(Jpeg_TrySkipSegmentBody(brIo, iLength, iMarker, sReason));
}

/*----------------------------------------------------------------------------*/
/* Jpeg_TryReadSegmentLength:                                                 */
/*                                                                            */
/* Reads a segment's two-byte length and converts it to a PAYLOAD             */
/* length.                                                                    */
/*                                                                            */
/* THE DECLARED LENGTH INCLUDES ITS OWN TWO BYTES.  A segment with            */
/* four bytes of payload declares six.  This function subtracts the           */
/* two so that every caller works in payload bytes and none of them           */
/* has to remember -- which is the entire reason it exists as a               */
/* function rather than two lines repeated at each call site.                 */
/*                                                                            */
/* A DECLARED LENGTH BELOW TWO IS REFUSED because it would make the           */
/* payload negative, and a length longer than the remaining data is           */
/* refused here rather than discovered halfway through parsing the            */
/* segment's contents.                                                        */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo        : Reader positioned at the length field.                   */
/*     iMarker     : The owning marker, for the reason text.                  */
/*     piLengthOut : Receives the PAYLOAD length in bytes; 0 on failure.      */
/*     sReason     : Receives "" or why the length is impossible.             */
/*                                                                            */
/* Returns:                                                                   */
/*     int         : TRUE when a usable payload length was read.              */
/*----------------------------------------------------------------------------*/
static int Jpeg_TryReadSegmentLength(BYTER_strctReader *brIo, int iMarker, int *piLengthOut,
    char sReason[])
{
    char sMarkerText[sizeof("SOF14 (differential arithmetic progressive)")];

    int iDeclared;

    /* No length and no reason, until something below says otherwise. */
    (*piLengthOut) = 0;
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    if (!BYTER_TryReadU16BE(brIo, &iDeclared))
    {   /* The segment claims to exist but its length is off the end. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: %s has no length field; the data ends at offset %d", JPEG_MarkerToText(iMarker, sMarkerText, (int)sizeof(sMarkerText)), BYTER_Position(brIo));
        return(FALSE);
    }

    if (iDeclared < JPEG_SEGMENT_LENGTH_BYTES)
    {   /* The length counts itself, so it can never be below two. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: %s declares a length of %d, which is less than the two bytes the length field itself occupies", JPEG_MarkerToText(iMarker, sMarkerText, (int)sizeof(sMarkerText)), iDeclared);
        return(FALSE);
    }

    /* The payload: everything after the length field itself. */
    (*piLengthOut) = iDeclared - JPEG_SEGMENT_LENGTH_BYTES;

    if ((*piLengthOut) > BYTER_Remaining(brIo))
    {   /* Declared longer than the file has left. Caught here so the   */
        /* reason names the segment rather than whichever field         */
        /* happened to run off the end while parsing it.                */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: %s declares %d bytes of payload but only %d remain", JPEG_MarkerToText(iMarker, sMarkerText, (int)sizeof(sMarkerText)), (*piLengthOut), BYTER_Remaining(brIo));
        (*piLengthOut) = 0;
        return(FALSE);
    }

    /* A payload length that fits inside the data. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_TrySkipSegmentBody:                                                   */
/*                                                                            */
/* Steps over a segment's payload without looking at it.                      */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo      : Reader positioned at the payload.                          */
/*     iLength   : Payload length in bytes.                                   */
/*     iMarker   : The owning marker, for the reason text.                    */
/*     sReason   : Receives "" or why the skip failed.                        */
/*                                                                            */
/* Returns:                                                                   */
/*     int       : TRUE when the reader now sits at the next marker.          */
/*----------------------------------------------------------------------------*/
static int Jpeg_TrySkipSegmentBody(BYTER_strctReader *brIo, int iLength, int iMarker,
    char sReason[])
{
    char sMarkerText[sizeof("SOF14 (differential arithmetic progressive)")];

    /* Stays "" unless the refusal below replaces it. */
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    if (!BYTER_TrySkip(brIo, iLength))
    {   /* The length was checked against the remaining data before   */
        /* this call, so reaching here means the reader and the       */
        /* length disagree -- stated rather than assumed away.        */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not skip the %d byte payload of %s", iLength, JPEG_MarkerToText(iMarker, sMarkerText, (int)sizeof(sMarkerText)));
        return(FALSE);
    }

    /* Positioned at whatever follows. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_TryParseSof:                                                          */
/*                                                                            */
/* Parses a start-of-frame segment: precision, dimensions, and one            */
/* descriptor per component.                                                  */
/*                                                                            */
/* Transcoded from stb's stbi__process_frame_header, taking its               */
/* validation and its derived MCU arithmetic and leaving its buffer           */
/* allocation to the decode path, which is where they are used.               */
/*                                                                            */
/* THE HEIGHT COMES BEFORE THE WIDTH.  Every other format in this             */
/* library writes width first and so does ordinary intuition; JPEG            */
/* does not.  A transposed read produces a perfectly plausible                */
/* header for a rotated image and is invisible on a square image.             */
/*                                                                            */
/* WHY ONLY 8-BIT PRECISION.  12-bit JPEG is legal and is refused             */
/* here, as stb refuses it ("only 8-bit"): every coefficient path             */
/* here assumes 8-bit samples, and a wrong guess would decode to              */
/* noise rather than to an obvious failure.                                   */
/*                                                                            */
/* THE SUBSAMPLING RATIOS MUST DIVIDE EVENLY, which is stb's rule and         */
/* is kept.  A component whose factor does not divide the maximum             */
/* would need a fractional resampler, which this library does not             */
/* have.                                                                      */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo     : Reader positioned at the segment length.                    */
/*     hdrIo    : Header to fill in.  When it already holds a pointer array   */
/*                it does not own, at least the component count long (a       */
/*                table store's frame room), the descriptors fill the         */
/*                records those pointers name; otherwise they are allocated   */
/*                here and the header takes them.                             */
/*     sReason  : Receives "" or which field was impossible.                  */
/*                                                                            */
/* Returns:                                                                   */
/*     int      : TRUE when the frame header is self-consistent.              */
/*----------------------------------------------------------------------------*/
static int Jpeg_TryParseSof(BYTER_strctReader *brIo, JPEGH_strctHeader *hdrIo, char sReason[])
{
    JPEGC_strctComponent **ppComponents;
    JPEGC_strctComponent *cmpNew;
    int                  bLent;
    int                  iLength;
    int                  iPrecision;
    int                  iWidth;
    int                  iHeight;
    int                  iCount;
    int                  iSampling;
    int                  iMaxH;
    int                  iMaxV;
    int                  iRgbIds;
    int                  i;

    /* No descriptors yet; those made below stay this parser's until the   */
    /* whole SOF is valid.                                                 */
    ppComponents = 0;
    cmpNew = 0;
    bLent = FALSE;
    iCount = 0;

    /* Stays "" unless a refusal below replaces it.  SOF0 names the    */
    /* marker only for a length error's text, whichever SOF this is.   */
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    if (!Jpeg_TryReadSegmentLength(brIo, JPEG_MARKER_SOF0, &iLength, sReason))
    {   /* No length, or one that does not fit. */
        goto Jpeg_TryParseSof_error_cleanup;
    }

    if (iLength < (JPEG_MIN_SOF_LENGTH - JPEG_SEGMENT_LENGTH_BYTES))
    {   /* Too short to hold even one component descriptor. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the frame header payload is %d bytes, too short to describe even one component", iLength);
        goto Jpeg_TryParseSof_error_cleanup;
    }

    if (!BYTER_TryReadU8(brIo, &iPrecision) ||
        !BYTER_TryReadU16BE(brIo, &iHeight) ||
        !BYTER_TryReadU16BE(brIo, &iWidth) ||
        !BYTER_TryReadU8(brIo, &iCount))
    {   /* The length said these bytes were there and they are not. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the frame header ended inside its fixed fields");
        goto Jpeg_TryParseSof_error_cleanup;
    }

    if (iPrecision != JPEG_SUPPORTED_PRECISION)
    {   /* Any precision but eight, refused as stb refuses it; a      */
        /* 12-bit frame is one libjpeg-turbo reads, so not corrupt.   */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: a sample precision of %d bits is not supported; only 8-bit samples are", iPrecision);
        goto Jpeg_TryParseSof_error_cleanup;
    }

    if (iHeight < 1)
    {   /* Height 0 is the deferred-height form, which DNL would      */
        /* supply later and which this library refuses; see the DNL   */
        /* branch in Jpeg_TryProcessSegment.                          */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the frame header declares height 0, which means the height is deferred to a DNL segment; that form is not supported");
        goto Jpeg_TryParseSof_error_cleanup;
    }

    if (iWidth < 1)
    {   /* Width 0 is not legal at all, deferred or otherwise. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the frame header declares a width of 0");
        goto Jpeg_TryParseSof_error_cleanup;
    }

    if (iWidth > IMG_MAX_DIMENSION || iHeight > IMG_MAX_DIMENSION)
    {   /* The same cap every other codec here applies, kept so a       */
        /* corrupt dimension would fail the same way whatever format    */
        /* carried it.  SOF's sides are 16-bit, at most 65535, so for   */
        /* JPEG this is a guard that cannot fire.                       */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: %dx%d exceeds the %d pixel limit on a side", iWidth, iHeight, IMG_MAX_DIMENSION);
        goto Jpeg_TryParseSof_error_cleanup;
    }

    if (iCount != 1 && iCount != 3 && iCount != JPEG_MAX_COMPONENTS)
    {   /* One grayscale, three color, four CMYK or YCCK.  Any other   */
        /* count has no color meaning this decoder can apply.          */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: a component count of %d is not 1, 3 or 4", iCount);
        goto Jpeg_TryParseSof_error_cleanup;
    }

    if (iLength != (JPEG_SOF_FIXED_BYTES - JPEG_SEGMENT_LENGTH_BYTES) +
                   (JPEG_SOF_BYTES_PER_COMPONENT * iCount))
    {   /* The declared length and the component count contradict      */
        /* each other. Checked AFTER the count is known, because the   */
        /* count is what makes the expected length computable.         */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the frame header payload is %d bytes but %d components need %d", iLength, iCount, ((JPEG_SOF_FIXED_BYTES - JPEG_SEGMENT_LENGTH_BYTES) +
                   (JPEG_SOF_BYTES_PER_COMPONENT * iCount)));
        goto Jpeg_TryParseSof_error_cleanup;
    }

    /* The descriptors: the store's records, when the header holds a      */
    /* pointer array of its store's at least this long, else a grid and   */
    /* records allocated here.                                            */
    bLent = (hdrIo->JPEGH_ppComponents != 0 && !hdrIo->JPEGH_bOwnComponents &&
             hdrIo->JPEGH_iComponentsLength >= iCount);

    if (bLent)
    {   /* The store's pointer array, each entry naming its record. */
        ppComponents = hdrIo->JPEGH_ppComponents;
    }
    else
    {   /* No store: a zeroed pointer grid of this parser's own. */
        ppComponents = calloc((size_t)iCount, sizeof(*ppComponents));

        if (ppComponents == 0)
        {   /* Out of memory for the pointer grid: refused. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not allocate component slots");
            goto Jpeg_TryParseSof_error_cleanup;
        }
    }

    /* Factor maxima begin at the smallest legal sampling factor. */
    iMaxH   = 1;
    iMaxV   = 1;
    iRgbIds = 0;

    for (i = 0; i < iCount; i++)
    {   /* One three-byte descriptor per iteration. */
        if (bLent)
        {   /* The store's record, cleared to what calloc leaves. */
            cmpNew = ppComponents[i];
            memset(cmpNew, 0, sizeof(*cmpNew));
        }
        else
        {   /* No store: the record allocated here. */
            cmpNew = calloc(1, sizeof(*cmpNew));

            if (cmpNew == 0)
            {   /* Out of memory for this record: refused; the records   */
                /* made so far are in the grid, freed by the cleanup.    */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not allocate component %d", i);
                goto Jpeg_TryParseSof_error_cleanup;
            }

            /* Into the grid at once, so the cleanup frees it on any later   */
            /* refusal.                                                      */
            ppComponents[i] = cmpNew;
        }

        if (!BYTER_TryReadU8(brIo, &cmpNew->JPEGC_iId) ||
            !BYTER_TryReadU8(brIo, &iSampling) ||
            !BYTER_TryReadU8(brIo, &cmpNew->JPEGC_iQuantTable))
        {   /* The length check above should make this unreachable;   */
            /* reported rather than assumed away.                     */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the frame header ended inside component %d", i);
            goto Jpeg_TryParseSof_error_cleanup;
        }

        /* RAW-RGB DETECTION, counted here because this is the only    */
        /* place the ids are read.  A three-component frame whose      */
        /* components are literally named 'R', 'G' and 'B' in that     */
        /* order carries RGB samples directly and must NOT have the    */
        /* YCbCr transform applied to it -- doing so produces a        */
        /* sharp, correctly sized picture in badly wrong colors.       */
        /* Counting rather than flagging keeps the test honest: two    */
        /* of three matching is not RGB, and a coincidental 'R' in a   */
        /* YCbCr file's first component means nothing on its own.      */
        if (iCount == JPEG_RGB_COMPONENT_COUNT &&
            cmpNew->JPEGC_iId == JPEG_arrRgbComponentIds[i])
        {   /* This component is named for its color, in position. */
            iRgbIds = iRgbIds + 1;
        }

        /* One byte carries both factors, horizontal in the high   */
        /* nibble. Splitting them is the only place the packing    */
        /* matters, so it is done once and stored apart.           */
        cmpNew->JPEGC_iHorizontalFactor = (iSampling >> 4) & 0x0F;
        cmpNew->JPEGC_iVerticalFactor   = iSampling & 0x0F;

        if (cmpNew->JPEGC_iHorizontalFactor < 1 ||
            cmpNew->JPEGC_iHorizontalFactor > JPEG_MAX_SAMPLING_FACTOR)
        {   /* Zero would mean a component with no samples; above   */
            /* four stb refuses too, and libjpeg-turbo's            */
            /* MAX_SAMP_FACTOR calls four the JPEG limit.           */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: component %d has a horizontal sampling factor of %d, not 1 to 4", i, cmpNew->JPEGC_iHorizontalFactor);
            goto Jpeg_TryParseSof_error_cleanup;
        }

        if (cmpNew->JPEGC_iVerticalFactor < 1 ||
            cmpNew->JPEGC_iVerticalFactor > JPEG_MAX_SAMPLING_FACTOR)
        {   /* Likewise on the other axis. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: component %d has a vertical sampling factor of %d, not 1 to 4", i, cmpNew->JPEGC_iVerticalFactor);
            goto Jpeg_TryParseSof_error_cleanup;
        }

        if (cmpNew->JPEGC_iQuantTable >= JPEG_MAX_QUANT_TABLES)
        {   /* Tq is two bits of meaning in a whole byte. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: component %d names quantisation table %d, but only 0 to 3 exist", i, cmpNew->JPEGC_iQuantTable);
            goto Jpeg_TryParseSof_error_cleanup;
        }

        if (cmpNew->JPEGC_iHorizontalFactor > iMaxH)
        {   /* A new widest component. */
            iMaxH = cmpNew->JPEGC_iHorizontalFactor;
        }

        if (cmpNew->JPEGC_iVerticalFactor > iMaxV)
        {   /* A new tallest component. */
            iMaxV = cmpNew->JPEGC_iVerticalFactor;
        }

        /* This component passed every test. */
        ppComponents[i] = cmpNew;
    }

    for (i = 0; i < iCount; i++)
    {   /* One component per iteration: its factors must divide the   */
        /* maxima evenly.                                             */
        if ((iMaxH % ppComponents[i]->JPEGC_iHorizontalFactor) != 0 ||
            (iMaxV % ppComponents[i]->JPEGC_iVerticalFactor) != 0)
        {   /* A fractional ratio, which needs a resampler this   */
            /* library does not have.                             */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: component %d samples at %dx%d, which does not divide the frame's %dx%d evenly", i, ppComponents[i]->JPEGC_iHorizontalFactor, ppComponents[i]->JPEGC_iVerticalFactor, iMaxH, iMaxV);
            goto Jpeg_TryParseSof_error_cleanup;
        }
    }

    /* The header takes everything only now that all of it has passed. */
    hdrIo->JPEGH_iPrecision           = iPrecision;
    hdrIo->JPEGH_iWidth               = iWidth;
    hdrIo->JPEGH_iHeight              = iHeight;
    hdrIo->JPEGH_iComponentCount      = iCount;
    hdrIo->JPEGH_iMaxHorizontalFactor = iMaxH;
    hdrIo->JPEGH_iMaxVerticalFactor   = iMaxV;
    hdrIo->JPEGH_iRgbComponentIds     = iRgbIds;

    if (!bLent)
    {   /* Allocated here: the header takes the grid and its records.  A    */
        /* store's array is already the header's, its extent the store's.   */
        hdrIo->JPEGH_ppComponents      = ppComponents;
        hdrIo->JPEGH_iComponentsLength = iCount;
        hdrIo->JPEGH_bOwnComponents    = TRUE;
    }

    /* An interleaved MCU holds h by v blocks of each component -- one   */
    /* block of a component sampled 1x1, four of one sampled 2x2 --      */
    /* so it covers max-h by max-v blocks of eight pixels each. The      */
    /* counts round UP: a partial MCU at the right or bottom edge is     */
    /* still stored whole and its surplus pixels are discarded on        */
    /* output.                                                           */
    hdrIo->JPEGH_iMcuWidth  = iMaxH * 8;
    hdrIo->JPEGH_iMcuHeight = iMaxV * 8;
    hdrIo->JPEGH_iMcuCountX = (iWidth + hdrIo->JPEGH_iMcuWidth - 1) / hdrIo->JPEGH_iMcuWidth;
    hdrIo->JPEGH_iMcuCountY = (iHeight + hdrIo->JPEGH_iMcuHeight - 1) /
                             hdrIo->JPEGH_iMcuHeight;

    /* A frame header whose every field agrees with every other. */
    return(TRUE);

Jpeg_TryParseSof_error_cleanup:
    /* On a refusal only a grid made here holds records to free; a   */
    /* store's records stay where they are.                          */
    if (ppComponents != 0 && !bLent)
    {   /* A grid made here: its records are freed, then the grid. */
        for (i = 0; i < iCount; i++)
        {   /* One record; calloc left every pointer not yet filled null,   */
            /* and free(0) does nothing.                                    */
            free(ppComponents[i]);
        }

        /* Then the grid itself. */
        free(ppComponents);
    }

    /* A refusal: the header keeps nothing of this parse. */
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_TryParseDqt:                                                          */
/*                                                                            */
/* Parses a DQT segment, which may define more than one table.                */
/*                                                                            */
/* Transcoded from the 0xDB case of stb's stbi__process_marker.               */
/*                                                                            */
/* THE TABLE IS STORED IN ZIG-ZAG ORDER AND UNPACKED ON THE WAY IN,           */
/* using JPEG_arrDezigzag as a SCATTER.  Every later stage wants the          */
/* dequantisation factor for a natural-order coefficient, so undoing          */
/* the ordering once here beats undoing it per block for the life of          */
/* the decode.                                                                */
/*                                                                            */
/* THE PRECISION BIT IS PER TABLE, NOT PER FILE.  The high nibble of          */
/* each table's first byte says whether its 64 values are one byte or         */
/* two, so one segment may hold an 8-bit table and a 16-bit one.              */
/* This parser accepts either table width; frame validation separately        */
/* requires 8-bit samples. It does not enforce the table/frame precision      */
/* pairing required by T.81 B.2.4.1.                                          */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo        : Reader positioned at the payload.                        */
/*     iLength     : Payload length in bytes.                                 */
/*     arrQuantIo  : Four rows of 64 to fill in, or null to discard.          */
/*     tsIo        : The table store whose rows a new slot points at, or      */
/*                   null to allocate each new slot's row.                    */
/*     sReason     : Receives "" or what was malformed.                       */
/*                                                                            */
/* Returns:                                                                   */
/*     int         : TRUE when every table in the segment parsed.             */
/*----------------------------------------------------------------------------*/
static int Jpeg_TryParseDqt(BYTER_strctReader *brIo, int iLength, int *arrQuantIo[],
    JPEGTS_strctTableStore *tsIo, char sReason[])
{
    int  iLeft;
    int  iSpec;
    int  iPrecision;
    int  iTable;
    int  iValue;
    int  bSixteen;
    int  i;

    /* The whole payload is still to read. */
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");
    iLeft = iLength;

    while (iLeft > 0)
    {   /* One table per iteration; a segment may carry several. */
        if (!BYTER_TryReadU8(brIo, &iSpec))
        {   /* The payload ended where a table specifier belongs. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: DQT ended where a table specifier was expected");
            return(FALSE);
        }

        /* The specifier packs precision high, the table's number low. */
        iPrecision = (iSpec >> 4) & 0x0F;
        iTable     = iSpec & 0x0F;
        bSixteen   = (iPrecision != 0);

        if (iPrecision != 0 && iPrecision != 1)
        {   /* Only two precisions are defined. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: DQT declares precision %d, which is neither 0 (8-bit) nor 1 (16-bit)", iPrecision);
            return(FALSE);
        }

        if (iTable >= JPEG_MAX_QUANT_TABLES)
        {   /* Tq is two bits of meaning. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: DQT defines table %d, but only 0 to 3 exist", iTable);
            return(FALSE);
        }

        /* One byte of specifier plus 64 values at one or two bytes:   */
        /* the specifier first, then the values at their width.        */
        iLeft = iLeft - 1;

        if (bSixteen)
        {   /* Pq 1: each value is two bytes. */
            iLeft = iLeft - JPEG_BLOCK_SAMPLES * 2;
        }
        else
        {   /* Pq 0: each value is one byte. */
            iLeft = iLeft - JPEG_BLOCK_SAMPLES;
        }

        if (iLeft < 0)
        {   /* The segment is shorter than the tables it declares. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: DQT table %d runs past the end of its segment", iTable);
            return(FALSE);
        }

        if (arrQuantIo != 0 && arrQuantIo[iTable] == 0 && tsIo != 0 &&
            tsIo->JPEGTS_piQuant != 0)
        {   /* This slot's first table, with a table store: the slot    */
            /* pointed at its row of the store, which is the store's,   */
            /* never freed by the caller's release of the slots.        */
            arrQuantIo[iTable] = &tsIo->JPEGTS_piQuant[iTable * JPEG_BLOCK_SAMPLES];
        }
        else if (arrQuantIo != 0 && arrQuantIo[iTable] == 0)
        {   /* This slot's first table: its storage made now, so a     */
            /* slot no DQT ever fills stays null and a scan that       */
            /* needs it is refused by name rather than decoded flat.   */
            arrQuantIo[iTable] = calloc(JPEG_BLOCK_SAMPLES, sizeof(*arrQuantIo[iTable]));

            if (arrQuantIo[iTable] == 0)
            {   /* Out of memory for this slot's row: refused; rows   */
                /* already made stay in the caller's slots.           */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not allocate DQT table %d", iTable);
                return(FALSE);
            }
        }

        /* A ZERO ENTRY IS STORED AS IT IS, and a 16-bit table is taken   */
        /* in a frame of 8-bit samples, though T.81 (B.2.4.1) forbids     */
        /* both: stb tests only the precision code and the table          */
        /* number, as above, and stores the entries the same way.  A      */
        /* zero entry dequantises its coefficient to nothing.             */
        for (i = 0; i < JPEG_BLOCK_SAMPLES; i++)
        {   /* One coefficient per iteration, scattered out of   */
            /* zig-zag order as it arrives.                      */
            if (bSixteen)
            {   /* Two bytes, big-endian like everything else here. */
                if (!BYTER_TryReadU16BE(brIo, &iValue))
                {   /* The length arithmetic above should prevent   */
                    /* this; reported rather than assumed away.     */
                    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: DQT table %d ended at value %d", iTable, i);
                    return(FALSE);
                }
            }
            else if (!BYTER_TryReadU8(brIo, &iValue))
            {   /* Likewise for the one-byte form. */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: DQT table %d ended at value %d", iTable, i);
                return(FALSE);
            }

            if (arrQuantIo != 0)
            {   /* The decoder wants these; the header reader does    */
                /* not and passed null, the table read only for the   */
                /* checks above.                                      */
                arrQuantIo[iTable][JPEG_arrDezigzag[i]] = iValue;
            }
        }
    }

    if (iLeft != 0)
    {   /* A guard only: the loop ends at zero or below, and below   */
        /* zero has already refused, so this cannot fire.            */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: DQT has %d bytes left over after its tables", (-iLeft));
        return(FALSE);
    }

    /* Every table in the segment read cleanly. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_TryParseDht:                                                          */
/*                                                                            */
/* Parses a DHT segment, which may define more than one table, and            */
/* builds each one into decode-ready form.                                    */
/*                                                                            */
/* Transcoded from the 0xC4 case of stb's stbi__process_marker.               */
/*                                                                            */
/* THE CLASS BIT SELECTS DC OR AC, and the two are separate table             */
/* sets sharing one numbering.  DC table 0 and AC table 0 are                 */
/* different tables; a component names one of each.  stb keeps them           */
/* in two arrays; this file keeps one with the AC set offset by four,         */
/* so the component's two table indices are two additions rather than         */
/* two branches.                                                              */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo       : Reader positioned at the payload.                         */
/*     iLength    : Payload length in bytes.                                  */
/*     arrHuffIo  : Eight slots -- DC 0 to 3 then AC 0 to 3 -- to             */
/*                  fill in, or null to discard.                              */
/*     tsIo       : The table store whose record and arrays a kept table is   */
/*                  built over (rebuilt in place on a redefinition), or null  */
/*                  to make a fresh record and arrays for each table.         */
/*     sReason    : Receives "" or what was malformed.                        */
/*                                                                            */
/* Returns:                                                                   */
/*     int        : TRUE when every table in the segment built.               */
/*----------------------------------------------------------------------------*/
static int Jpeg_TryParseDht(BYTER_strctReader *brIo, int iLength,
    JPEGHT_strctHuffmanTable *arrHuffIo[], JPEGTS_strctTableStore *tsIo, char sReason[])
{
    char sPrefix[sizeof("JPEG: DHT table : ") + (sizeof(int) * CHAR_BIT)];

    JPEGHT_strctHuffmanTable *tblNew;
    int                    aiCounts[JPEG_HUFFMAN_LENGTHS];
    int                    iLeft;
    int                    iSpec;
    int                    iClass;
    int                    iTable;
    int                    iTotal;
    int                    iSlot;
    int                    i;

    /* The whole payload is still to read, and the histogram's array   */
    /* is reused for every table in the segment.                       */
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");
    iLeft  = iLength;
    tblNew = 0;

    while (iLeft > 0)
    {   /* One table per iteration; a segment may carry several. */
        if (!BYTER_TryReadU8(brIo, &iSpec))
        {   /* The payload ended where a table specifier belongs. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: DHT ended where a table specifier was expected");
            goto Jpeg_TryParseDht_error_cleanup;
        }

        /* The specifier packs the class high, the table's number low. */
        iClass = (iSpec >> 4) & 0x0F;
        iTable = iSpec & 0x0F;

        if (iClass > 1)
        {   /* Class is 0 for DC and 1 for AC; there is no third. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: DHT declares table class %d, which is neither 0 (DC) nor 1 (AC)", iClass);
            goto Jpeg_TryParseDht_error_cleanup;
        }

        if (iTable >= JPEG_MAX_HUFF_TABLES)
        {   /* Th is two bits of meaning. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: DHT defines table %d, but only 0 to 3 exist", iTable);
            goto Jpeg_TryParseDht_error_cleanup;
        }

        /* The histogram's total is how many symbols follow it. */
        iTotal = 0;

        for (i = 0; i < JPEG_HUFFMAN_LENGTHS; i++)
        {   /* One count per iteration: how many codes are i+1 bits long. */
            if (!BYTER_TryReadU8(brIo, &aiCounts[i]))
            {   /* The segment ended inside the histogram. */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: DHT ended inside the code-length counts of table %d", iTable);
                goto Jpeg_TryParseDht_error_cleanup;
            }

            iTotal = iTotal + aiCounts[i];
        }

        if (iTotal > JPEG_MAX_SYMBOLS)
        {   /* More symbols than a byte can name. stb notes this     */
            /* explicitly as a write-past-the-end guard, and it is   */
            /* the check that stops a damaged DHT overrunning the    */
            /* value array below.                                    */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: DHT table %d declares %d symbols, more than the %d a byte can name", iTable, iTotal, JPEG_MAX_SYMBOLS);
            goto Jpeg_TryParseDht_error_cleanup;
        }

        /* One specifier byte plus sixteen counts plus the symbols. */
        iLeft = iLeft - 1 - JPEG_HUFFMAN_LENGTHS - iTotal;

        if (iLeft < 0)
        {   /* The segment is shorter than the tables it declares. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: DHT table %d runs past the end of its segment", iTable);
            goto Jpeg_TryParseDht_error_cleanup;
        }

        /* The table's slot: DC tables occupy the first four, AC the next   */
        /* four, so a component's two indices are one addition each         */
        /* rather than a branch.  The store's record and the caller's       */
        /* slot below are both found by it.                                 */
        iSlot = (iClass * JPEG_MAX_HUFF_TABLES) + iTable;

        if (arrHuffIo != 0 && tsIo != 0 && tsIo->JPEGTS_pHuffman != 0)
        {   /* With a table store: the slot's own record there, its arrays    */
            /* the store's at this table's offsets -- rebuilt in place on a   */
            /* redefinition, never freed by a release.                        */
            tblNew = &tsIo->JPEGTS_pHuffman[iSlot];
            JPEGHT_Init(tblNew);
            tblNew->JPEGHT_pFast           = &tsIo->JPEGTS_pFast[iSlot * JPEG_HUFFMAN_FAST_SIZE];
            tblNew->JPEGHT_iFastLength     = JPEG_HUFFMAN_FAST_SIZE;
            tblNew->JPEGHT_piCode          = &tsIo->JPEGTS_piCode[iSlot * JPEG_MAX_SYMBOLS];
            tblNew->JPEGHT_iCodeLength     = JPEG_MAX_SYMBOLS;
            tblNew->JPEGHT_pValues         = &tsIo->JPEGTS_pValues[iSlot * JPEG_MAX_SYMBOLS];
            tblNew->JPEGHT_iValuesLength   = JPEG_MAX_SYMBOLS;
            tblNew->JPEGHT_pSize           = &tsIo->JPEGTS_pSize[iSlot * (JPEG_MAX_SYMBOLS + 1)];
            tblNew->JPEGHT_iSizeLength     = JPEG_MAX_SYMBOLS + 1;
            tblNew->JPEGHT_puMaxCode       = &tsIo->JPEGTS_puMaxCode[iSlot * (JPEG_HUFFMAN_LENGTHS + 2)];
            tblNew->JPEGHT_iMaxCodeLength  = JPEG_HUFFMAN_LENGTHS + 2;
            tblNew->JPEGHT_piDelta         = &tsIo->JPEGTS_piDelta[iSlot * (JPEG_HUFFMAN_LENGTHS + 1)];
            tblNew->JPEGHT_iDeltaLength    = JPEG_HUFFMAN_LENGTHS + 1;

            if (iClass == JPEG_HUFFMAN_CLASS_AC)
            {   /* An AC table's fast-AC array, the store's the same way. */
                tblNew->JPEGHT_pFastAc       = &tsIo->JPEGTS_pFastAc[iSlot * JPEG_HUFFMAN_FAST_SIZE];
                tblNew->JPEGHT_iFastAcLength = JPEG_HUFFMAN_FAST_SIZE;
            }
        }
        else
        {   /* No store: a new table each time, built whether or not it is   */
            /* kept, so the header reader's null arrays still validate the   */
            /* counts.                                                       */
            tblNew = malloc(sizeof(*tblNew));

            if (tblNew == 0)
            {   /* Out of memory for the table's record: refused; tables   */
                /* already kept stay in the caller's slots.                */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not allocate DHT table %d", iTable);
                goto Jpeg_TryParseDht_error_cleanup;
            }

            /* The record is this parser's until it is kept, so a refusal   */
            /* frees it.                                                    */
            JPEGHT_Init(tblNew);
            tblNew->JPEGHT_bOwnRecord = TRUE;
        }

        if (!Jpeg_TryBuildHuffmanTable(aiCounts, tblNew, sReason))
        {   /* Counts that describe no valid Huffman code, or no memory   */
            /* for the table's arrays.                                    */
            Jpeg_SetReason(sPrefix, (int)sizeof(sPrefix), "JPEG: DHT table %d: ", iTable);
            Jpeg_PrefixReason(sReason, IMG_REASON_BYTES, sPrefix);
            goto Jpeg_TryParseDht_error_cleanup;
        }

        for (i = 0; i < iTotal; i++)
        {   /* One symbol value per iteration, in code order. */
            if (!BYTER_TryReadU8(brIo, &iSpec))
            {   /* A guard: the segment's length was tested against the   */
                /* data, and iLeft above covers these bytes.              */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: DHT table %d ended at symbol %d", iTable, i);
                goto Jpeg_TryParseDht_error_cleanup;
            }

            tblNew->JPEGHT_pValues[i] = (uint8_t)iSpec;
        }

        if (iClass == JPEG_HUFFMAN_CLASS_AC)
        {   /* An AC table also gets the fast-AC accelerator, built    */
            /* here rather than at first use because it depends only   */
            /* on the table and the table is now complete.  This is    */
            /* where the source builds it too.  A DC table leaves      */
            /* JPEGHT_pFastAc null, which is what makes a              */
            /* class mix-up fail loudly instead of decoding noise.     */
            if (!Jpeg_BuildFastAc(tblNew))
            {   /* No memory for the fast-AC array: refused. */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not allocate DHT AC accelerator");
                goto Jpeg_TryParseDht_error_cleanup;
            }
        }

        if (arrHuffIo != 0)
        {   /* The decoder keeps the table: it goes into its slot. */

            /* A redefinition replaces the slot's previous table, which is   */
            /* released -- unless it IS this record (a table store's slot    */
            /* rebuilt in place), whose release would wipe the new table.    */
            if (arrHuffIo[iSlot] != tblNew)
            {   /* A different record held the slot. */
                JPEGHT_Release(&arrHuffIo[iSlot]);
            }

            arrHuffIo[iSlot] = tblNew;
            tblNew = 0;
        }
        else
        {   /* The header reader keeps no table: its checks done, it is freed. */
            JPEGHT_Release(&tblNew);
        }
    }

    if (iLeft != 0)
    {   /* A guard only: the loop ends at zero or below, and below   */
        /* zero has already refused, so this cannot fire.            */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: DHT has %d bytes left over after its tables", (-iLeft));
        goto Jpeg_TryParseDht_error_cleanup;
    }

    /* Every table in the segment built cleanly. */
    return(TRUE);

Jpeg_TryParseDht_error_cleanup:
    /* Tables already kept stay in the caller's slots; only a table this   */
    /* parser still holds is released.                                     */
    JPEGHT_Release(&tblNew);

    /* A refusal: the slots keep only the tables kept before it. */
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_TryBuildHuffmanTable:                                                 */
/*                                                                            */
/* Turns the sixteen code-length counts a DHT segment carries into            */
/* the tables the bit reader walks.                                           */
/*                                                                            */
/* Transcoded from stb's stbi__build_huffman, whose comments call its         */
/* size list and its symbols "from JPEG spec" and its acceleration            */
/* table "non-spec".  The canonical assignment is T.81 Annex C's Figures      */
/* C.1 and C.2, as libjpeg-turbo's jdhuff.c cites them; T.81 itself is not    */
/* opened here.                                                               */
/*                                                                            */
/* THE CODES ARE NOT IN THE FILE.  This is the part worth                     */
/* understanding before reading the loops.  DHT gives only a                  */
/* histogram of code LENGTHS and the symbol values in order; the              */
/* codes themselves are reconstructed by a rule both ends agree on --         */
/* start at zero, hand out consecutive codes to every symbol of the           */
/* current length, then shift left by one and move to the next                */
/* length.  That canonical assignment is why a JPEG's Huffman tables          */
/* cost seventeen bytes plus the symbols instead of a code per                */
/* symbol.                                                                    */
/*                                                                            */
/* THE THREE OUTPUTS SERVE ONE LOOKUP EACH:                                   */
/*                                                                            */
/*   arrMaxCode[n]  the first code too large to be n bits, shifted up         */
/*                  to bit 16 so the reader can compare it against            */
/*                  its bit buffer without shifting the buffer;               */
/*   arrDelta[n]    what to add to an n-bit code to get the index of          */
/*                  its symbol, which turns a search into an add;             */
/*   arrFast[]      a direct-mapped table over the next nine bits,            */
/*                  resolving the short codes -- almost all of them           */
/*                  in practice -- in a single indexed read.                  */
/*                                                                            */
/* THE OVERLONG-CODE CHECK IS NOT COSMETIC.  If the counts describe           */
/* more codes of some length than that length can express, the                */
/* canonical assignment overflows and every code after it is wrong.           */
/* stb catches it with the code-1 test kept here; without it a                */
/* damaged table decodes to plausible garbage.                                */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrCounts  : Sixteen counts, one per code length 1 to 16.              */
/*     tblIo      : Table to fill in; its arrays are allocated here, unless   */
/*                  they are a table store's, when they are cleared.          */
/*     sReason    : Receives "" or why the counts are not a code.             */
/*                                                                            */
/* Returns:                                                                   */
/*     int        : TRUE when the counts describe a valid code.               */
/*----------------------------------------------------------------------------*/
static int Jpeg_TryBuildHuffmanTable(const int arrCounts[], JPEGHT_strctHuffmanTable *tblIo,
    char sReason[])
{
    uint32_t uCode;
    int      iSymbol;
    int      iFirst;
    int      iSpan;
    int      iLength;
    int      i;
    int      j;

    /* The table's arrays: the size list has room for its terminator,   */
    /* and the two per-length arrays index from 1, maxcode to 17.       */
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    if (tblIo->JPEGHT_pFast != 0 && !tblIo->JPEGHT_bOwnArrays)
    {   /* A table store's arrays, set at their lengths by the DHT parser:   */
        /* cleared to what calloc leaves, since the build below relies on    */
        /* zeroed arrays and a store row may hold an earlier table.          */
        memset(tblIo->JPEGHT_pFast, 0, (size_t)tblIo->JPEGHT_iFastLength * sizeof(*tblIo->JPEGHT_pFast));
        memset(tblIo->JPEGHT_piCode, 0, (size_t)tblIo->JPEGHT_iCodeLength * sizeof(*tblIo->JPEGHT_piCode));
        memset(tblIo->JPEGHT_pValues, 0, (size_t)tblIo->JPEGHT_iValuesLength * sizeof(*tblIo->JPEGHT_pValues));
        memset(tblIo->JPEGHT_pSize, 0, (size_t)tblIo->JPEGHT_iSizeLength * sizeof(*tblIo->JPEGHT_pSize));
        memset(tblIo->JPEGHT_puMaxCode, 0, (size_t)tblIo->JPEGHT_iMaxCodeLength * sizeof(*tblIo->JPEGHT_puMaxCode));
        memset(tblIo->JPEGHT_piDelta, 0, (size_t)tblIo->JPEGHT_iDeltaLength * sizeof(*tblIo->JPEGHT_piDelta));
    }
    else
    {   /* No store: the table makes its arrays below, and frees them. */
        tblIo->JPEGHT_bOwnArrays = TRUE;
    }

    /* The arrays made here are the table's at once, so a release frees   */
    /* any that were made even when a later one fails.                    */
    if (tblIo->JPEGHT_bOwnArrays)
    {   /* Made here, zero-filled. */
        tblIo->JPEGHT_pFast = calloc(JPEG_HUFFMAN_FAST_SIZE, sizeof(*tblIo->JPEGHT_pFast));
        tblIo->JPEGHT_iFastLength = JPEG_HUFFMAN_FAST_SIZE;
        tblIo->JPEGHT_piCode = calloc(JPEG_MAX_SYMBOLS, sizeof(*tblIo->JPEGHT_piCode));
        tblIo->JPEGHT_iCodeLength = JPEG_MAX_SYMBOLS;
        tblIo->JPEGHT_pValues = calloc(JPEG_MAX_SYMBOLS, sizeof(*tblIo->JPEGHT_pValues));
        tblIo->JPEGHT_iValuesLength = JPEG_MAX_SYMBOLS;
        tblIo->JPEGHT_pSize = calloc(JPEG_MAX_SYMBOLS + 1, sizeof(*tblIo->JPEGHT_pSize));
        tblIo->JPEGHT_iSizeLength = JPEG_MAX_SYMBOLS + 1;
        tblIo->JPEGHT_puMaxCode = calloc(JPEG_HUFFMAN_LENGTHS + 2, sizeof(*tblIo->JPEGHT_puMaxCode));
        tblIo->JPEGHT_iMaxCodeLength = JPEG_HUFFMAN_LENGTHS + 2;
        tblIo->JPEGHT_piDelta = calloc(JPEG_HUFFMAN_LENGTHS + 1, sizeof(*tblIo->JPEGHT_piDelta));
        tblIo->JPEGHT_iDeltaLength = JPEG_HUFFMAN_LENGTHS + 1;
    }

    if (tblIo->JPEGHT_pFast == 0 || tblIo->JPEGHT_piCode == 0 ||
        tblIo->JPEGHT_pValues == 0 || tblIo->JPEGHT_pSize == 0 ||
        tblIo->JPEGHT_puMaxCode == 0 || tblIo->JPEGHT_piDelta == 0)
    {   /* Out of memory for an array: refused; the caller's release of   */
        /* the record frees any that were made.                           */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "could not allocate Huffman table arrays");
        return(FALSE);
    }

    /*------------------------------------------------------------------------*/
    /* Expand the histogram into a per-symbol length list. Symbol k           */
    /* is arrSize[k] bits long, and the list is terminated by a zero          */
    /* so the assignment loop below can test for the end without              */
    /* carrying the count.                                                    */
    /*------------------------------------------------------------------------*/

    iSymbol = 0;

    for (i = 0; i < JPEG_HUFFMAN_LENGTHS; i++)
    {   /* One code length per iteration. */
        for (j = 0; j < arrCounts[i]; j++)
        {   /* One symbol of that length per iteration. */
            if (iSymbol >= JPEG_MAX_SYMBOLS)
            {   /* The caller checked the total, so this is a second   */
                /* line rather than the only one -- and it is here     */
                /* because the array write below is what it guards.    */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "the code-length counts describe more than %d symbols", JPEG_MAX_SYMBOLS);
                return(FALSE);
            }

            /* This symbol's length, and on to the next symbol. */
            tblIo->JPEGHT_pSize[iSymbol] = (uint8_t)(i + 1);
            iSymbol = iSymbol + 1;
        }
    }

    /* The terminator the assignment loop stops on, and the count. */
    tblIo->JPEGHT_pSize[iSymbol] = 0;
    tblIo->JPEGHT_iSymbolCount = iSymbol;

    /*------------------------------------------------------------------------*/
    /* Assign the canonical codes, shortest length first.                     */
    /*------------------------------------------------------------------------*/

    uCode   = 0u;
    iSymbol = 0;

    for (iLength = 1; iLength <= JPEG_HUFFMAN_LENGTHS; iLength++)
    {   /* One code length per iteration.                               */
        /* What to add to a code of this length to reach its symbol's   */
        /* index. Computed before the codes are handed out, because     */
        /* it is the difference between where this length's codes       */
        /* START and where its symbols start.                           */
        tblIo->JPEGHT_piDelta[iLength] = iSymbol - (int)uCode;

        if (tblIo->JPEGHT_pSize[iSymbol] == iLength)
        {   /* This length has at least one symbol. */
            while (tblIo->JPEGHT_pSize[iSymbol] == iLength)
            {   /* Consecutive codes to consecutive symbols. */
                tblIo->JPEGHT_piCode[iSymbol] = (int)uCode;
                uCode   = uCode + 1u;
                iSymbol = iSymbol + 1;
            }

            /* The test is stb's, and so is what it lets through: it      */
            /* refuses only a last code that does not fit its length,     */
            /* so a length whose last code is all one bits -- two         */
            /* one-bit codes, 0 and 1, for one -- is built.               */
            /* libjpeg-turbo 3.1.4 tests one code further and refuses     */
            /* such a table ("no code is allowed to be all ones", its     */
            /* comment says); this decoder keeps stb's acceptance, and    */
            /* decodes the symbols the scan's bits name under the table   */
            /* the file declared.                                         */
            if ((uCode - 1u) >= (1u << iLength))
            {   /* More codes of this length than the length can       */
                /* express. Everything after this point would be       */
                /* wrong, so the table is refused rather than built.   */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "the code-length counts overflow at length %d, which cannot express that many codes", iLength);
                return(FALSE);
            }
        }

        /* The first code too large to be this length, pre-shifted so   */
        /* the bit reader compares it against a left-aligned window     */
        /* without shifting anything at run time.                       */
        tblIo->JPEGHT_puMaxCode[iLength] = uCode << (16 - iLength);

        /* The canonical rule's step between lengths: the next length's   */
        /* first code is this one's next code, one bit longer.            */
        uCode = uCode << 1;
    }

    /* One past the longest length: no sixteen-bit window reaches this,   */
    /* so the reader's search stops here when the bits match no code of   */
    /* any length -- the case it then refuses.                            */
    tblIo->JPEGHT_puMaxCode[JPEG_HUFFMAN_LENGTHS + 1] = 0xFFFFFFFFu;

    /*------------------------------------------------------------------------*/
    /* The acceleration table. Every entry starts as "not accelerated"        */
    /* and the short codes then claim their spans.                            */
    /*------------------------------------------------------------------------*/

    for (i = 0; i < JPEG_HUFFMAN_FAST_SIZE; i++)
    {   /* Not accelerated until a short code claims it. */
        tblIo->JPEGHT_pFast[i] = JPEG_HUFFMAN_NOT_FAST;
    }

    for (i = 0; i < iSymbol; i++)
    {   /* One symbol per iteration. */
        iLength = (int)tblIo->JPEGHT_pSize[i];

        if (iLength <= JPEG_HUFFMAN_FAST_BITS)
        {   /* A code short enough to resolve in one lookup. It       */
            /* occupies every fast-table slot whose leading bits      */
            /* match it, which is 2^(FAST_BITS - length) of them.     */
            /* Every index, 255 included, is stored as itself: the    */
            /* flag lies past the last one (JPEG_HUFFMAN_NOT_FAST's   */
            /* comment).                                              */
            iFirst = tblIo->JPEGHT_piCode[i] << (JPEG_HUFFMAN_FAST_BITS - iLength);
            iSpan  = 1 << (JPEG_HUFFMAN_FAST_BITS - iLength);

            for (j = 0; j < iSpan; j++)
            {   /* Every slot the code covers names this symbol. */
                tblIo->JPEGHT_pFast[iFirst + j] = (uint16_t)i;
            }
        }
    }

    /* A table the bit reader can walk. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_BuildFastAc:                                                          */
/*                                                                            */
/* Fills an AC table's fast-AC accelerator from its already-built             */
/* plain fast table.  See the note on JPEGHT_strctHuffmanTable for what the   */
/* packed entries mean and why the accelerator exists.                        */
/*                                                                            */
/* Every input it reads has already been accepted by                          */
/* Jpeg_TryBuildHuffmanTable, and an entry that will not fit the packing is   */
/* simply left at zero, the defined "use the slow path" value rather than an  */
/* error: the fallback is correct, only slower.  Its one failure is out of    */
/* memory for the accelerator, when no table store's array is attached.       */
/*                                                                            */
/* WHY THE WHOLE THING IS PRECOMPUTED rather than derived per symbol          */
/* at decode time: the table has 512 entries and is built once per AC         */
/* table, while the lookup it replaces runs once per non-zero                 */
/* coefficient.                                                               */
/*                                                                            */
/* Arguments:                                                                 */
/*     tblIo  : The AC table to fill.  Its JPEGHT_pFast,                      */
/*              JPEGHT_pValues and JPEGHT_pSize must already be               */
/*              built; JPEGHT_pFastAc is allocated here unless it is a table  */
/*              store's, and overwritten in full, so the caller need not      */
/*              clear it.                                                     */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when filled in place; FALSE when allocation fails.          */
/*----------------------------------------------------------------------------*/
static int Jpeg_BuildFastAc(JPEGHT_strctHuffmanTable *tblIo)
{
    int16_t *pFastAc;
    int     iFastSlot;
    int     iSymbol;
    int     iRun;
    int     iMagBits;
    int     iLength;
    int     iValue;
    int     iHalf;
    int     i;

    /* One entry per nine-bit prefix, each starting as "slow path": a table   */
    /* store's array when the DHT parser attached one (the loop below         */
    /* clears every entry), else one made here.                               */
    if (tblIo->JPEGHT_pFastAc != 0 && !tblIo->JPEGHT_bOwnArrays)
    {   /* A table store's array, JPEG_HUFFMAN_FAST_SIZE entries long. */
        pFastAc = tblIo->JPEGHT_pFastAc;
    }
    else
    {   /* No store: made here. */
        pFastAc = calloc(JPEG_HUFFMAN_FAST_SIZE, sizeof(*pFastAc));

        if (pFastAc == 0)
        {   /* Out of memory: nothing was made, so nothing to free. */
            return(FALSE);
        }
    }

    for (i = 0; i < JPEG_HUFFMAN_FAST_SIZE; i++)
    {   /* One candidate nine-bit prefix per iteration. */
        pFastAc[i] = 0;
        iFastSlot  = (int)tblIo->JPEGHT_pFast[i];

        if (iFastSlot == JPEG_HUFFMAN_NOT_FAST)
        {   /* No code short enough starts with these nine bits, so     */
            /* the slow walk has to run and there is nothing to pack.   */
            continue;
        }

        /* The symbol byte splits into a zero-run and a magnitude     */
        /* width, which is the AC coding the specification defines:   */
        /* high nibble is how many zero coefficients to skip, low     */
        /* nibble is how many bits the coefficient itself occupies.   */
        iSymbol  = (int)tblIo->JPEGHT_pValues[iFastSlot];
        iRun     = (iSymbol >> 4) & 0x0F;
        iMagBits = iSymbol & 0x0F;
        iLength  = (int)tblIo->JPEGHT_pSize[iFastSlot];

        if (iMagBits == 0 || (iLength + iMagBits) > JPEG_HUFFMAN_FAST_BITS)
        {   /* Either the symbol carries no coefficient at all (EOB     */
            /* and ZRL live here) or the code plus its magnitude bits   */
            /* run past the nine we peeked at, so the combined form     */
            /* cannot be resolved from this lookup.  Leave it zero.     */
            continue;
        }

        /* Pull the magnitude bits out of the prefix.  Shifting left    */
        /* by the code length discards the code itself and leaves the   */
        /* magnitude at the top of the nine-bit field; shifting right   */
        /* then brings it down to its own width.                        */
        iValue = ((i << iLength) & (JPEG_HUFFMAN_FAST_SIZE - 1)) >>
                 (JPEG_HUFFMAN_FAST_BITS - iMagBits);

        /* The EXTEND rule, and it is not two's complement.  A raw      */
        /* value in the top half of the range is already positive; a    */
        /* value in the bottom half is negative and is biased down by   */
        /* one less than twice the half.  This is the same rule         */
        /* JPEGBR_TryReceiveExtend applies, written out here because    */
        /* the fast path never calls it -- and BOTH must agree.         */
        iHalf = 1 << (iMagBits - 1);

        if (iValue < iHalf)
        {   /* Bottom half: negative, so bias it down. */
            iValue = iValue + Jpeg_Signed32(~UINT32_C(0) << iMagBits) + 1;
        }

        if (iValue >= -128 && iValue <= 127)
        {   /* Fits the signed byte the packing reserves for it, so   */
            /* this prefix can be resolved in one lookup.  A          */
            /* coefficient outside that range is rare and falls to    */
            /* the slow path, which handles any width.                */
            pFastAc[i] = (int16_t)((iValue * 256) + (iRun * 16) +
                                   (iLength + iMagBits));
        }
    }

    /* Only an AC table reaches here; a DC table's stays null. */
    tblIo->JPEGHT_pFastAc = pFastAc;
    tblIo->JPEGHT_iFastAcLength = JPEG_HUFFMAN_FAST_SIZE;

    /* Filled; a made array is freed with the table's other arrays. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_AddIntsValid:                                                         */
/*                                                                            */
/* Reports whether two ints can be added without overflowing an int.          */
/* Used on the DC predictor chain, where a corrupt file can otherwise         */
/* drive the running total past the type's range.                             */
/*                                                                            */
/* WHY THIS EXISTS AT ALL: in C a signed overflow is undefined, so the test   */
/* has to come before the addition, never after it; and a wrapped DC          */
/* predictor would not be a crash but a SILENTLY WRONG IMAGE -- the block     */
/* where it wraps and every block after it decode to the wrong brightness,    */
/* because the predictor is a running sum that never resets except at a       */
/* restart.  Refusing is the honest answer and matches this library's         */
/* contract that malformed input is reported, not guessed at.                 */
/*                                                                            */
/* Arguments:                                                                 */
/*     iA     : First addend, the running DC predictor.                       */
/*     iB     : Second addend, this block's decoded DC difference.            */
/*                                                                            */
/* Returns:                                                                   */
/*     int    : TRUE when iA + iB is representable, FALSE when the sum        */
/*              would overflow in either direction.                           */
/*----------------------------------------------------------------------------*/
static int Jpeg_AddIntsValid(int iA, int iB)
{
    if ((iA >= 0) != (iB >= 0))
    {   /* Opposite signs, so the sum lies between them and cannot   */
        /* leave the range whichever way it goes.                    */
        return(TRUE);
    }

    if (iA < 0 && iB < 0)
    {   /* Both negative: the sum is safe while it stays at or above   */
        /* the minimum.  Written as a subtraction from the minimum     */
        /* rather than as an addition, because the addition is the     */
        /* very thing being tested; iB is negative here, so the        */
        /* subtraction itself cannot overflow.                         */
        return(iA >= (INT_MIN - iB));
    }

    /* Both non-negative: mirror image of the case above. */
    return(iA <= (INT_MAX - iB));
}

/*----------------------------------------------------------------------------*/
/* Jpeg_Mul2ShortsValid:                                                      */
/*                                                                            */
/* Reports whether a coefficient times a quantisation factor still            */
/* fits in a short, which is the width the coefficient block uses.            */
/*                                                                            */
/* Transcoded from stbi__mul2shorts_valid.  A product that does not           */
/* fit is taken to mean damaged data; that T.81's ranges guarantee            */
/* the fit for every legal encoder's file is not established here.            */
/* The alternative is a truncated coefficient that produces                   */
/* a plausible block with the wrong contents.  iB is never negative           */
/* here: a DQT entry is read unsigned, and the other caller passes a          */
/* power of two.                                                              */
/*                                                                            */
/* Arguments:                                                                 */
/*     iA     : The coefficient as decoded, before dequantisation.            */
/*     iB     : The quantisation table entry it is multiplied by.             */
/*                                                                            */
/* Returns:                                                                   */
/*     int    : TRUE when the product fits a short, FALSE otherwise.          */
/*----------------------------------------------------------------------------*/
static int Jpeg_Mul2ShortsValid(int iA, int iB)
{
    if (iB == 0 || iB == -1)
    {   /* Zero always fits.  Minus one is stb's own exclusion, whose   */
        /* comment fears SHRT_MIN / b overflowing; in int               */
        /* arithmetic it cannot, and no such iB reaches here.           */
        return(TRUE);
    }

    if ((iA >= 0) == (iB >= 0))
    {   /* Same signs, so the product is nonnegative and only the upper   */
        /* bound can be crossed.  With both negative this test would      */
        /* answer wrongly, as stb's does, and no caller gets there.       */
        return(iA <= (INT16_MAX / iB));
    }

    if (iB < 0)
    {   /* Mixed signs with a negative multiplier: a guard only. */
        return(iA <= (INT16_MIN / iB));
    }

    /* Mixed signs with a positive multiplier. */
    return(iA >= (INT16_MIN / iB));
}

/*----------------------------------------------------------------------------*/
/* JPEG_TryDecodeBlock:                                                       */
/*                                                                            */
/* Decodes one 8x8 block of an entropy-coded baseline scan into               */
/* DEQUANTISED coefficients in NATURAL order.  This is the heart of           */
/* JPEG decoding and everything above it is framing.                          */
/*                                                                            */
/* THE BLOCK IS NOT STORED AS SIXTY-FOUR NUMBERS.  It is stored as a          */
/* DC term coded as a DIFFERENCE from the previous block's DC, then a         */
/* series of (run, value) pairs naming only the non-zero AC                   */
/* coefficients, in zig-zag order, ending at an end-of-block symbol           */
/* the moment nothing but zeroes remains.  Three consequences follow          */
/* and each is a place this function can go wrong invisibly:                  */
/*                                                                            */
/*   1. THE DC IS A RUNNING TOTAL across the whole scan, per                  */
/*      component, reset only at a restart marker.  Lose one block's          */
/*      difference and every later block in that component is wrong,          */
/*      not just the one -- which is why a bad block is refused here          */
/*      rather than skipped.                                                  */
/*   2. THE ZIG-ZAG IS A SCATTER, not a reordering afterwards.  The           */
/*      k-th coefficient in the stream belongs at                             */
/*      JPEG_arrDezigzag[k] in the block, and writing it at k instead         */
/*      produces a picture that is recognisable but wrong everywhere,         */
/*      which is exactly the kind of error a tolerance absorbs.               */
/*   3. DEQUANTISATION HAPPENS HERE, not later, because the                   */
/*      quantisation table is already in natural order and the                */
/*      scatter has the index in hand.  One multiply, no second pass.         */
/*                                                                            */
/* Transcoded from stbi__jpeg_decode_block, including its two                 */
/* overflow guards, on the predictor and the DC product, and its              */
/* fast-AC path.  The AC range tests, on the slow path and the fast,          */
/* are this file's own: stb stores both products unchecked.                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     brdIo        : The entropy bit reader, advanced past this              */
/*                    block's bits.  Its stall and truncation state           */
/*                    is what distinguishes a finished scan from a            */
/*                    broken file.                                            */
/*     tblDc        : Huffman table for this component's DC symbols.          */
/*     tblAc        : Huffman table for its AC symbols.  Must be an           */
/*                    AC table -- its JPEGHT_pFastAc is consulted.            */
/*     mbufDequant  : The 64-entry quantisation table, ALREADY in             */
/*                    natural order (Jpeg_TryParseDqt de-zigzags it           */
/*                    on load, so no second de-zigzag happens here).          */
/*     mbufDcPredIo : Per-component running DC predictors.  Read and          */
/*                    updated at iComponent.                                  */
/*     iComponent   : Which predictor this block belongs to.                  */
/*     mbufBlockOut : Caller-owned 64-entry destination, overwritten          */
/*                    in full including the zeroes, so the caller may         */
/*                    and should reuse one buffer for the whole scan.         */
/*     sReason      : Set to the cause when the return is FALSE.              */
/*                                                                            */
/*     A null reader, AC table, quantisation table or block, a table or       */
/*     block shorter than 64, or a predictor index off its array is refused;  */
/*     a null DC table is refused by the Huffman decode, with its reason.     */
/*                                                                            */
/* Returns:                                                                   */
/*     int          : TRUE when the block was decoded (a stall at the scan's  */
/*                    end read as zero bits); FALSE on a refused argument, a  */
/*                    corrupt code, an out-of-range DC symbol, an overflow,   */
/*                    or a bit reader that refused.                           */
/*----------------------------------------------------------------------------*/
int JPEG_TryDecodeBlock(JPEGBR_strctBitReader *brdIo, JPEGHT_strctHuffmanTable *tblDc,
    JPEGHT_strctHuffmanTable *tblAc, IMG_strctInts mbufDequant, IMG_strctInts mbufDcPredIo, int iComponent, IMG_strctShorts mbufBlockOut,
    char sReason[])
{
    int *pDequant;
    int iDequantLength;
    int *pDcPredIo;
    int iDcPredIoLength;
    int16_t *pBlockOut;
    int iBlockOutLength;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pDequant = mbufDequant.IMGIN_pData;
    iDequantLength = mbufDequant.IMGIN_iCount;
    pDcPredIo = mbufDcPredIo.IMGIN_pData;
    iDcPredIoLength = mbufDcPredIo.IMGIN_iCount;
    pBlockOut = mbufBlockOut.IMGSH_pData;
    iBlockOutLength = mbufBlockOut.IMGSH_iCount;

    /* THE ENTRY CHECK FOR AN OUTSIDE CALLER's ARGUMENTS.  The scan walks    */
    /* call Jpeg_TryDecodeBlockAt directly, their tables, predictors and     */
    /* block storage set up once per scan, so this runs only from outside.   */
    if (brdIo == 0 || tblAc == 0 || pDequant == 0 ||
        iDequantLength < JPEG_BLOCK_SAMPLES || pDcPredIo == 0 ||
        iComponent < 0 || iComponent >= iDcPredIoLength ||
        pBlockOut == 0 || iBlockOutLength < JPEG_BLOCK_SAMPLES)
    {   /* A null argument, a table or block shorter than 64, or a   */
        /* predictor index off its array: refused.                   */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: invalid block decoder arguments");
        return(FALSE);
    }

    /* Checked: the block's decode, its refusals the stream's. */
    return(Jpeg_TryDecodeBlockAt(brdIo, tblDc, tblAc, pDequant, pDcPredIo, iComponent,
                                 pBlockOut, sReason));
}

/*----------------------------------------------------------------------------*/
/* Jpeg_TryDecodeBlockAt:                                                     */
/*                                                                            */
/* One baseline block's entropy decode, with NO argument test: what           */
/* JPEG_TryDecodeBlock runs once its entry check has passed, and what the     */
/* scan walks run directly per block, their tables, predictors and block      */
/* storage set up and checked once per scan.  Its refusals are the            */
/* stream's -- a bad Huffman code, a coefficient run past the block, a        */
/* bit reader that refused -- in JPEG_TryDecodeBlock's words (its header      */
/* describes the decode).                                                     */
/*                                                                            */
/* Arguments:                                                                 */
/*     brdIo       : the entropy bit reader.                                  */
/*     tblDc       : the component's DC table.                                */
/*     tblAc       : the component's AC table.                                */
/*     arrDequant  : its 64 dequantisation factors.                           */
/*     arrDcPredIo : the scan's DC predictors, iComponent's updated.          */
/*     iComponent  : the component's index into arrDcPredIo.                  */
/*     arrBlockOut : receives the 64 dequantised coefficients, natural order. */
/*     sReason     : receives the cause when the return is FALSE.             */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE with the block decoded; FALSE with the stream's refusal.    */
/*----------------------------------------------------------------------------*/
static int Jpeg_TryDecodeBlockAt(JPEGBR_strctBitReader *brdIo, JPEGHT_strctHuffmanTable *tblDc,
    JPEGHT_strctHuffmanTable *tblAc, const int arrDequant[], int arrDcPredIo[], int iComponent,
    int16_t arrBlockOut[], char sReason[])
{
    int iSymbol;
    int iDiff;
    int iDc;
    int iPacked;
    int iPrefix;
    int iRun;
    int iMagBits;
    int iZig;
    int iValue;
    int k;
    int i;

    /* Stays "" unless a refusal below replaces it. */
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    if (!JPEGBR_TryDecodeHuffman(brdIo, tblDc, &iSymbol, sReason))
    {   /* The DC code itself is unreadable, so nothing about this   */
        /* block can be trusted.                                     */
        return(FALSE);
    }

    /* The DC symbol is a magnitude width, refused above 15 as stb's     */
    /* baseline decoder and this file's progressive path refuse it:      */
    /* the sign table JPEGBR_TryReceiveExtend reads has entries 0 to     */
    /* 15.  A width of 12 to 15 is more than 8-bit data can need --      */
    /* its DC values run from -1024 to 1016, so two differ by at most    */
    /* 2040, eleven bits -- and is decoded as given, as stb and          */
    /* libjpeg-turbo 3.1.4 decode it, the latter bounding a DC table's   */
    /* symbols at 15 too.                                                */
    if (iSymbol < 0 || iSymbol > 15)
    {   /* A DC symbol is a MAGNITUDE WIDTH, so a value above fifteen   */
        /* means the table and the stream disagree.                     */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: DC magnitude width %d is out of range for component %d", iSymbol, iComponent);
        return(FALSE);
    }

    /* Clear the whole block before anything is scattered into it.      */
    /* The stream names only non-zero coefficients, so every position   */
    /* it does NOT name has to be zero already -- and the block is a    */
    /* reused buffer, so last block's values are sitting in it.         */
    for (i = 0; i < JPEG_BLOCK_SAMPLES; i++)
    {   /* One coefficient slot per iteration. */
        arrBlockOut[i] = 0;
    }

    if (iSymbol == 0)
    {   /* Width zero is the DC unchanged from the previous block.   */
        /* It consumes no further bits, which is a real case worth   */
        /* getting right -- a flat region codes every DC this way.   */
        iDiff = 0;
    }
    else
    {   /* A width of n means n bits follow, EXTEND-decoded. */
        if (!JPEGBR_TryReceiveExtend(brdIo, iSymbol, &iDiff, sReason))
        {   /* The magnitude bits ran out or the reader refused. */
            return(FALSE);
        }
    }

    if (!Jpeg_AddIntsValid(arrDcPredIo[iComponent], iDiff))
    {   /* The running predictor would overflow, so the file is     */
        /* damaged; see Jpeg_AddIntsValid for why this is refused   */
        /* rather than wrapped.                                     */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: DC predictor overflow on component %d", iComponent);
        return(FALSE);
    }

    /* The running total moves on, for this block and the next. */
    iDc                     = arrDcPredIo[iComponent] + iDiff;
    arrDcPredIo[iComponent] = iDc;

    if (!Jpeg_Mul2ShortsValid(iDc, arrDequant[0]))
    {   /* The dequantised DC would not fit the block's element type. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: dequantised DC out of range on component %d", iComponent);
        return(FALSE);
    }

    /* The DC always lands at index 0, which is where the zig-zag   */
    /* starts, so it needs no scatter.                              */
    arrBlockOut[0] = (int16_t)(iDc * arrDequant[0]);

    /* AC coefficients, from position 1 up to at most 63.  A do-while   */
    /* rather than a for, matching the source: the end-of-block         */
    /* symbol breaks out from the middle, and position 63 is a legal    */
    /* place to land as well as a legal place to stop.                  */
    k = 1;

    do
    {   /* One (run, value) pair per iteration, or one fast-AC hit.    */
        /* A peek, not a read: it tops the window up and consumes      */
        /* nothing, so it cannot fail.  A stalled reader hands back    */
        /* padding, and whichever path that selects does its own       */
        /* check before spending anything.  The prefix is set to the   */
        /* fast table's first entry first: the peek leaves it as it    */
        /* was only for a null reader, which no caller passes, but     */
        /* the compiler cannot see that past the unchecked entry.      */
        iPrefix = 0;
        JPEGBR_PeekFast(brdIo, &iPrefix);

        /* Zero in the table means the pair did not fit its packing. */
        iPacked = (int)tblAc->JPEGHT_pFastAc[iPrefix];

        if (iPacked != 0)
        {   /* FAST PATH: this prefix resolves a whole (run, value)   */
            /* pair, so the run, the coefficient and the exact bit    */
            /* cost all come out of one table read.                   */
            k = k + (int)(((uint32_t)iPacked >> 4) & UINT32_C(15));

            if (!JPEGBR_TrySpendBits(brdIo,
                                    (int)((uint32_t)iPacked & UINT32_C(15)),
                                    sReason))
            {   /* The reader refused: the file is truncated inside this       */
                /* code, a shortfall the window's padding hid from the peek.   */
                return(FALSE);
            }

            /* The scatter.  k is post-incremented so the next pair    */
            /* starts after this coefficient's slot.  The arithmetic   */
            /* shift keeps the packed value's sign.                    */
            iZig = (int)JPEG_arrDezigzag[k];
            k    = k + 1;

            if (!Jpeg_Mul2ShortsValid(Jpeg_ArithmeticShift32(iPacked, 8), arrDequant[iZig]))
            {   /* Dequantising would not fit a short: refused, as the   */
                /* slow path refuses the same product, so whether a      */
                /* damaged value fails does not depend on which table    */
                /* form its code took.  k has moved past it, so its      */
                /* own zig-zag position is k - 1.                        */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: dequantised AC coefficient at zig-zag %d is out of range", (k - 1));
                return(FALSE);
            }

            /* Dequantised on the way into the block. */
            arrBlockOut[iZig] = (int16_t)((Jpeg_ArithmeticShift32(iPacked, 8)) * arrDequant[iZig]);
        }
        else
        {   /* SLOW PATH: the code is longer than the fast table covers,   */
            /* or its coefficient is too wide for the packed entry.        */
            /* The symbol and magnitude are read separately.               */
            if (!JPEGBR_TryDecodeHuffman(brdIo, tblAc, &iSymbol, sReason))
            {   /* An AC code the table does not contain. */
                return(FALSE);
            }

            /* The symbol packs the zero run high, the width low.  A   */
            /* width up to 15 is decoded as given, as stb and          */
            /* libjpeg-turbo 3.1.4 decode it.                          */
            iMagBits = iSymbol & 0x0F;
            iRun     = iSymbol >> 4;

            if (iMagBits == 0)
            {   /* No magnitude bits: the symbol is taken as             */
                /* structural -- ZRL or an end of block -- rather        */
                /* than as a coefficient.                                */
                /* Every zero-width symbol but ZRL ends the block, its   */
                /* run nibble untested: 0x00, end-of-block, and the      */
                /* fourteen with a run of 1 to 14 alike, as stb and      */
                /* libjpeg-turbo 3.1.4 end them (the latter accepting    */
                /* any byte as an AC table's symbol).                    */
                if (iRun != 15)
                {   /* END OF BLOCK.  Everything from here to 63 is   */
                    /* zero and is already zero, so stop.             */
                    break;
                }

                /* ZRL: sixteen zeroes in a row, named as one symbol   */
                /* because a run nibble only reaches fifteen.  It      */
                /* writes nothing -- it only advances the position.    */
                k = k + 16;
            }
            else
            {   /* A real coefficient, preceded by iRun zeroes. */
                k = k + iRun;

                /* The scatter; the table's padding takes a run past 63. */
                iZig = (int)JPEG_arrDezigzag[k];
                k    = k + 1;

                if (!JPEGBR_TryReceiveExtend(brdIo, iMagBits, &iValue, sReason))
                {   /* The magnitude bits ran out mid-coefficient. */
                    return(FALSE);
                }

                if (!Jpeg_Mul2ShortsValid(iValue, arrDequant[iZig]))
                {   /* Dequantising would not fit a short.  k has already   */
                    /* moved past this coefficient, so its own zig-zag      */
                    /* position is k - 1.                                   */
                    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: dequantised AC coefficient at zig-zag %d is out of range", (k - 1));
                    return(FALSE);
                }

                /* Dequantised on the way into the block. */
                arrBlockOut[iZig] = (int16_t)(iValue * arrDequant[iZig]);
            }
        }
    }
    while (k < JPEG_BLOCK_SAMPLES);

    /* A complete block: DC plus every AC the stream named, all   */
    /* dequantised and all in natural order.                      */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* JPEG_TryDecodeBlockProgDc:                                                 */
/*                                                                            */
/* Decodes one block's DC contribution from a PROGRESSIVE scan, which         */
/* is either the first approximation of the value or one more bit of          */
/* an approximation an earlier scan started.                                  */
/*                                                                            */
/* Transcoded from stbi__jpeg_decode_block_prog_dc.                           */
/*                                                                            */
/* THE TWO CASES ARE DISTINGUISHED BY Ah, AND THEY ARE NOT VARIATIONS         */
/* OF ONE ANOTHER.  With Ah zero this is the first scan to touch the          */
/* DC, so it clears the whole block and runs the ordinary difference          */
/* chain, shifted up by Al to leave room for the bits later scans             */
/* will add underneath.  With Ah non-zero the value already exists            */
/* and the scan carries exactly ONE raw bit per block, whose value is         */
/* added at position Al -- no Huffman code, no predictor, no clearing.        */
/* Clearing the block in the refinement case would erase every AC             */
/* coefficient decoded so far, which is the single most destructive           */
/* mistake available in this function and produces an image that is           */
/* recognisable but flat.                                                     */
/*                                                                            */
/* Se MUST BE ZERO HERE.  A scan carrying the DC may carry nothing            */
/* else, and one that claims to do both is malformed rather than              */
/* merely unusual -- the two use different code tables and different          */
/* refinement rules, so there is no sensible way to serve both.               */
/*                                                                            */
/* Arguments:                                                                 */
/*     brdIo        : The entropy reader, positioned at this block.           */
/*     tblDc        : The DC Huffman table this scan selected.  Unused in     */
/*                    the refinement case, which reads raw bits.              */
/*     mbufDcPredIo : Per-component DC predictors, updated here.              */
/*     iComponent   : Index of the component this block belongs to, used to   */
/*                    pick the predictor and to name faults.                  */
/*     schIn        : The scan header, for Se, Ah and Al.                     */
/*     mbufBlockIo  : The block's 64 raw coefficients, natural order,         */
/*                    carried over from earlier scans and refined in place.   */
/*     sReason      : Receives the cause when the return is FALSE.            */
/*                                                                            */
/*     A null reader, scan header, predictor array or block, a block shorter  */
/*     than 64, or a component index off the predictors is refused.           */
/*                                                                            */
/* Returns:                                                                   */
/*     int          : TRUE when the block's DC contribution was read; FALSE   */
/*                    when an argument is refused or the stream is malformed. */
/*----------------------------------------------------------------------------*/
int JPEG_TryDecodeBlockProgDc(JPEGBR_strctBitReader *brdIo, JPEGHT_strctHuffmanTable *tblDc,
    IMG_strctInts mbufDcPredIo, int iComponent, JPEGS_strctScanHeader *schIn,
    IMG_strctShorts mbufBlockIo, char sReason[])
{
    int *pDcPredIo;
    int iDcPredIoLength;
    int16_t *pBlockIo;
    int iBlockIoLength;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pDcPredIo = mbufDcPredIo.IMGIN_pData;
    iDcPredIoLength = mbufDcPredIo.IMGIN_iCount;
    pBlockIo = mbufBlockIo.IMGSH_pData;
    iBlockIoLength = mbufBlockIo.IMGSH_iCount;

    if (brdIo == 0 || schIn == 0 || pDcPredIo == 0 || iComponent < 0 ||
        iComponent >= iDcPredIoLength || pBlockIo == 0 ||
        iBlockIoLength < JPEG_BLOCK_SAMPLES)
    {   /* A null argument, a block shorter than 64, or a component   */
        /* index off the predictors: refused.                         */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: invalid block decoder arguments");
        return(FALSE);
    }

    /* The arguments are sound: the decode itself, with its stream refusals. */
    return(Jpeg_TryDecodeBlockProgDcAt(brdIo, tblDc, pDcPredIo, iComponent, schIn,
                                       pBlockIo, sReason));
}

/*----------------------------------------------------------------------------*/
/* Jpeg_TryDecodeBlockProgDcAt:                                               */
/*                                                                            */
/* JPEG_TryDecodeBlockProgDc's decode without its argument test, for the      */
/* library's own progressive scan walk, which calls it for every block of     */
/* every DC scan: there the reader and scan header are the walk's own, the    */
/* predictors an array of JPEG_MAX_COMPONENTS indexed by a component the SOS  */
/* parse has checked, and every block allocated up front with its 64          */
/* coefficients -- so the public function's seven tests only repeated what    */
/* the walk already holds true.  The stream's own refusals all stay.          */
/*                                                                            */
/* Arguments:                                                                 */
/*     brdIo       : The entropy reader, positioned at this block.            */
/*     tblDc       : The DC Huffman table this scan selected.  Unused         */
/*                   in the refinement case, which reads raw bits.            */
/*     arrDcPredIo : Per-component DC predictors, updated here.               */
/*     iComponent  : Index of the component this block belongs to.            */
/*     schIn       : The scan header, for Se, Ah and Al.                      */
/*     arrBlockIo  : The block's 64 raw coefficients, refined in place.       */
/*     sReason     : Receives the cause when the return is FALSE.             */
/*                                                                            */
/* Returns:                                                                   */
/*     int         : TRUE when the block's DC contribution was read; FALSE    */
/*                   when the stream is malformed.                            */
/*----------------------------------------------------------------------------*/
static int Jpeg_TryDecodeBlockProgDcAt(JPEGBR_strctBitReader *brdIo, JPEGHT_strctHuffmanTable *tblDc,
    int arrDcPredIo[], int iComponent, JPEGS_strctScanHeader *schIn, int16_t arrBlockIo[],
    char sReason[])
{
    int  bBit;
    int  iSymbol;
    int  iDiff;
    int  iDc;
    int  iScale;
    int  i;

    /* Stays "" unless a refusal below replaces it. */
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    if (schIn->JPEGS_iSpectralEnd != 0)
    {   /* A DC scan that also claims a spectral band. See the header   */
        /* for why this cannot be served rather than merely being       */
        /* unusual.                                                     */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: a progressive DC scan may not also carry AC coefficients (Se is %d, must be 0)", schIn->JPEGS_iSpectralEnd);
        return(FALSE);
    }

    if (schIn->JPEGS_iApproxHigh == 0)
    {   /* FIRST DC SCAN for these blocks: the ordinary difference    */
        /* chain, then a shift to leave room for later refinements.   */
        for (i = 0; i < JPEG_BLOCK_SAMPLES; i++)
        {   /* Every AC slot starts empty; later scans fill them in. */
            arrBlockIo[i] = 0;
        }

        if (!JPEGBR_TryDecodeHuffman(brdIo, tblDc, &iSymbol, sReason))
        {   /* The DC code is unreadable. */
            return(FALSE);
        }

        if (iSymbol < 0 || iSymbol > 15)
        {   /* A DC symbol is a magnitude WIDTH, and stb caps it at 15   */
            /* on this path as on the baseline one, which                */
            /* JPEG_TryDecodeBlock's test does too.                      */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: progressive DC magnitude width %d is out of range for component %d", iSymbol, iComponent);
            return(FALSE);
        }

        if (iSymbol == 0)
        {   /* Width zero: the DC is unchanged from the last block. */
            iDiff = 0;
        }
        else
        {   /* A width of n means n bits follow, EXTEND-decoded. */
            if (!JPEGBR_TryReceiveExtend(brdIo, iSymbol, &iDiff, sReason))
            {   /* The magnitude bits ran out. */
                return(FALSE);
            }
        }

        if (!Jpeg_AddIntsValid(arrDcPredIo[iComponent], iDiff))
        {   /* The running predictor would overflow. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: progressive DC predictor overflow on component %d", iComponent);
            return(FALSE);
        }

        /* The running total moves on, for this block and the next. */
        iDc                     = arrDcPredIo[iComponent] + iDiff;
        arrDcPredIo[iComponent] = iDc;

        /* The shift is written as a multiply by a power of two,        */
        /* matching the source, because that is the form the overflow   */
        /* guard below takes and the two must agree about the value     */
        /* being checked.                                               */
        iScale = 1 << schIn->JPEGS_iApproxLow;

        if (!Jpeg_Mul2ShortsValid(iDc, iScale))
        {   /* The shifted DC would not fit the block's element type. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: progressive DC out of range on component %d", iComponent);
            return(FALSE);
        }

        /* Stored raw: dequantisation waits for the frame's end. */
        arrBlockIo[0] = (int16_t)(iDc * iScale);
    }
    else
    {   /* REFINEMENT: exactly one raw bit, added in at position Al,      */
        /* as stb's += does.  In a well-formed progression the earlier    */
        /* scans left that position clear; one whose Al does not step     */
        /* down a bit at a time has the bit added into what is there,     */
        /* as stb adds it.  No table, no predictor, and emphatically no   */
        /* clearing.                                                      */
        if (!JPEGBR_TryGetBit(brdIo, &bBit, sReason))
        {   /* The file is truncated at the refinement bit. */
            return(FALSE);
        }

        if (bBit)
        {   /* The bit is set, so this power of two joins the value. */
            arrBlockIo[0] = Jpeg_Signed16((uint32_t)(arrBlockIo[0] +
                                    (1 << schIn->JPEGS_iApproxLow)));
        }
    }

    /* This scan's contribution to the block's DC is in place. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* JPEG_TryDecodeBlockProgAc:                                                 */
/*                                                                            */
/* Decodes one block's contribution to a band of AC coefficients from         */
/* a PROGRESSIVE scan -- either the band's first approximation or one         */
/* more bit of every value already in it.                                     */
/*                                                                            */
/* Transcoded from stbi__jpeg_decode_block_prog_ac.  This is the              */
/* hardest function in the JPEG decoder and the two halves below have         */
/* almost nothing in common beyond their vocabulary.                          */
/*                                                                            */
/* THE FIRST-PASS HALF (Ah zero) reads like the baseline AC loop with         */
/* two differences: values are shifted up by Al, and the end-of-block         */
/* symbol is replaced by an END-OF-BAND RUN.  A baseline EOB says             */
/* "the rest of this block is zero"; a progressive EOB run says "this         */
/* band is empty in this block AND in the next N blocks", so it is            */
/* state that outlives the call and lives on JPEGPG_strctProgressiveState.    */
/* The run length is 1 << r plus r further raw bits, minus the block          */
/* being finished now.                                                        */
/*                                                                            */
/* THE REFINEMENT HALF (Ah non-zero) is a different algorithm                 */
/* wearing similar clothes, and the thing to understand is that it            */
/* reads bits for coefficients it is NOT introducing.  Every value            */
/* already non-zero in the band consumes one correction bit, in               */
/* order, whether or not this scan has anything else to say -- so the         */
/* run length r counts only ZERO positions, and the walk past                 */
/* non-zero ones is not optional bookkeeping but literally where              */
/* those bits are spent.  A refinement that skipped them would                */
/* desynchronise the stream within one block.                                 */
/*                                                                            */
/* THE CORRECTION IS A MAGNITUDE STEP, NOT AN OR.  A set bit adds one         */
/* unit of 1 << Al AWAY FROM ZERO -- upward for a positive value and          */
/* downward for a negative one -- and only when that bit is not               */
/* already present. Treating it as a plain OR is correct for positive         */
/* coefficients and wrong for negative ones, which is the kind of             */
/* fault that leaves an image very slightly and unevenly wrong.               */
/*                                                                            */
/* IN REFINEMENT, THE r == 15, s == 0 CASE COVERS SIXTEEN ZEROES AND          */
/* IS DELIBERATELY NOT SPECIAL-CASED, matching the source.                    */
/* The advance-by-r walk below skips fifteen zero positions and then          */
/* "writes" s, which is zero, into the sixteenth -- so the ordinary           */
/* path already does what ZRL means and a branch for it would only            */
/* be a chance to differ.                                                     */
/*                                                                            */
/* Arguments:                                                                 */
/*     brdIo       : The entropy reader, positioned at this block.            */
/*     tblAc       : The AC Huffman table this scan selected.                 */
/*     schIn       : The scan header, for Ss, Se, Ah and Al.                  */
/*     pgIo        : Frame-wide progressive state; its end-of-band run is     */
/*                   read and written here.                                   */
/*     mbufBlockIo : The block's 64 raw coefficients, natural order, refined  */
/*                   in place.                                                */
/*     sReason     : Receives the cause when the return is FALSE.             */
/*                                                                            */
/*     A null reader, table, scan header, state or block, or a block shorter  */
/*     than 64, is refused.                                                   */
/*                                                                            */
/* Returns:                                                                   */
/*     int         : TRUE when this scan's contribution was read; FALSE when  */
/*                   an argument is refused or the stream is malformed.       */
/*----------------------------------------------------------------------------*/
int JPEG_TryDecodeBlockProgAc(JPEGBR_strctBitReader *brdIo, JPEGHT_strctHuffmanTable *tblAc,
    JPEGS_strctScanHeader *schIn, JPEGPG_strctProgressiveState *pgIo, IMG_strctShorts mbufBlockIo, char sReason[])
{
    int16_t *pBlockIo;
    int iBlockIoLength;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pBlockIo = mbufBlockIo.IMGSH_pData;
    iBlockIoLength = mbufBlockIo.IMGSH_iCount;

    if (brdIo == 0 || tblAc == 0 || schIn == 0 || pgIo == 0 ||
        pBlockIo == 0 || iBlockIoLength < JPEG_BLOCK_SAMPLES)
    {   /* A null argument, or a block shorter than 64: refused. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: invalid block decoder arguments");
        return(FALSE);
    }

    /* The arguments are sound: the decode itself, with its stream refusals. */
    return(Jpeg_TryDecodeBlockProgAcAt(brdIo, tblAc, schIn, pgIo, pBlockIo,
                                       sReason));
}

/*----------------------------------------------------------------------------*/
/* Jpeg_TryDecodeBlockProgAcAt:                                               */
/*                                                                            */
/* JPEG_TryDecodeBlockProgAc's decode without its argument test, for the      */
/* library's own progressive scan walk, which calls it for every block of     */
/* every AC scan: there the reader, scan header and progressive state are the */
/* walk's own, the table one the walk refused to run without, and every block */
/* allocated up front with its 64 coefficients -- so the public function's    */
/* six tests only repeated what the walk already holds true.  The stream's    */
/* own refusals all stay.                                                     */
/*                                                                            */
/* Arguments:                                                                 */
/*     brdIo       : The entropy reader, positioned at this block.            */
/*     tblAc       : The AC Huffman table this scan selected.                 */
/*     schIn       : The scan header, for Ss, Se, Ah and Al.                  */
/*     pgIo        : Frame-wide progressive state; its end-of-band run is     */
/*                   read and written here.                                   */
/*     arrBlockIo  : The block's 64 raw coefficients, refined in place.       */
/*     sReason     : Receives the cause when the return is FALSE.             */
/*                                                                            */
/* Returns:                                                                   */
/*     int         : TRUE when this scan's contribution was read; FALSE when  */
/*                   the stream is malformed.                                 */
/*----------------------------------------------------------------------------*/
static int Jpeg_TryDecodeBlockProgAcAt(JPEGBR_strctBitReader *brdIo, JPEGHT_strctHuffmanTable *tblAc,
    JPEGS_strctScanHeader *schIn, JPEGPG_strctProgressiveState *pgIo, int16_t arrBlockIo[],
    char sReason[])
{
    int  bBit;
    int  iShift;
    int  iBitValue;
    int  iPrefix;
    int  iPacked;
    int  iSymbol;
    int  iRun;
    int  iMagBits;
    int  iValue;
    int  iNewValue;
    int  iExtra;
    int  iZig;
    int  k;

    /* Stays "" unless a refusal below replaces it. */
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    if (schIn->JPEGS_iSpectralStart == 0)
    {   /* An AC scan that claims to start at the DC. The two are   */
        /* coded by different rules and cannot share a scan.        */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: a progressive AC scan may not start at coefficient 0, which is the DC");
        return(FALSE);
    }

    if (schIn->JPEGS_iApproxHigh == 0)
    {   /* FIRST PASS over this band: values arrive whole, shifted up   */
        /* by Al so later refinements have room underneath.             */
        iShift = schIn->JPEGS_iApproxLow;

        if (pgIo->JPEGPG_iEobRun > 0)
        {   /* A previous block's end-of-band run still covers this block,   */
            /* so NOTHING is read and the band stays untouched. In a valid   */
            /* first-pass progression those coefficients are still zero.     */
            pgIo->JPEGPG_iEobRun = pgIo->JPEGPG_iEobRun - 1;

            /* Covered by the run, and correctly left untouched. */
            return(TRUE);
        }

        /* The walk covers this scan's band, not the whole block. */
        k = schIn->JPEGS_iSpectralStart;

        do
        {   /* One (run, value) pair per iteration, or one fast hit.  The   */
            /* prefix is set to the fast table's first entry first: the     */
            /* peek leaves it as it was only for a null reader, which no    */
            /* caller passes, but the compiler cannot see that past the     */
            /* unchecked entry.                                             */
            iPrefix = 0;
            JPEGBR_PeekFast(brdIo, &iPrefix);

            /* Zero in the table means the pair did not fit its packing. */
            iPacked = (int)tblAc->JPEGHT_pFastAc[iPrefix];

            if (iPacked != 0)
            {   /* FAST PATH: run, coefficient and bit cost in one     */
                /* table read, exactly as the baseline loop does it.   */
                k = k + (int)(((uint32_t)iPacked >> 4) & UINT32_C(15));

                if (!JPEGBR_TrySpendBits(brdIo,
                                        (int)((uint32_t)iPacked & UINT32_C(15)),
                                        sReason))
                {   /* The reader refused: the file is truncated inside this       */
                    /* code, a shortfall the window's padding hid from the peek.   */
                    return(FALSE);
                }

                /* The scatter, the value raised to its bit position. */
                iZig = (int)JPEG_arrDezigzag[k];
                k    = k + 1;

                if (!Jpeg_Mul2ShortsValid(Jpeg_ArithmeticShift32(iPacked, 8), 1 << iShift))
                {   /* Raised, it would not fit a short: refused, as   */
                    /* the baseline path refuses its products.         */
                    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: progressive AC coefficient at zig-zag %d is out of range", (k - 1));
                    return(FALSE);
                }

                /* Raised to its bit position. */
                arrBlockIo[iZig] = (int16_t)((Jpeg_ArithmeticShift32(iPacked, 8)) * (1 << iShift));
            }
            else
            {   /* SLOW PATH: the symbol and magnitude read apart. */
                if (!JPEGBR_TryDecodeHuffman(brdIo, tblAc, &iSymbol, sReason))
                {   /* An AC code the table does not contain. */
                    return(FALSE);
                }

                /* The symbol packs the zero run high, the width low. */
                iMagBits = iSymbol & 0x0F;
                iRun     = iSymbol >> 4;

                if (iMagBits == 0)
                {   /* No magnitude bits: a structural symbol. */
                    if (iRun < 15)
                    {   /* END-OF-BAND RUN. The band is empty in this   */
                        /* block and in the next (1 << r) - 1 blocks,   */
                        /* with r further bits refining the count.      */
                        pgIo->JPEGPG_iEobRun = 1 << iRun;

                        if (iRun > 0)
                        {   /* A longer run carries its extra length. */
                            if (!JPEGBR_TryGetBits(brdIo, iRun, &iExtra, sReason))
                            {   /* The run length ran off the end. */
                                return(FALSE);
                            }

                            /* The extra bits lengthen the run's count. */
                            pgIo->JPEGPG_iEobRun = pgIo->JPEGPG_iEobRun + iExtra;
                        }

                        /* This block is the first the run covers, so   */
                        /* it is spent here and the rest carry over.    */
                        pgIo->JPEGPG_iEobRun = pgIo->JPEGPG_iEobRun - 1;
                        break;
                    }

                    /* ZRL: sixteen zeroes, position only. */
                    k = k + 16;
                }
                else
                {   /* A real coefficient after iRun zeroes. */
                    k = k + iRun;

                    /* The scatter; the padding takes a run past 63. */
                    iZig = (int)JPEG_arrDezigzag[k];
                    k    = k + 1;

                    if (!JPEGBR_TryReceiveExtend(brdIo, iMagBits, &iValue, sReason))
                    {   /* The magnitude bits ran out. */
                        return(FALSE);
                    }

                    if (!Jpeg_Mul2ShortsValid(iValue, 1 << iShift))
                    {   /* Raised, it would not fit a short: refused,   */
                        /* as the fast path above refuses it.           */
                        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: progressive AC coefficient at zig-zag %d is out of range", (k - 1));
                        return(FALSE);
                    }

                    /* Raised to its bit position. */
                    arrBlockIo[iZig] = (int16_t)(iValue * (1 << iShift));
                }
            }
        }
        while (k <= schIn->JPEGS_iSpectralEnd);
    }
    else
    {   /* REFINEMENT PASS: one more bit for everything already here,   */
        /* and possibly one newly introduced coefficient.               */
        iBitValue = 1 << schIn->JPEGS_iApproxLow;

        if (pgIo->JPEGPG_iEobRun > 0)
        {   /* The band introduces nothing new in this block -- but   */
            /* every coefficient ALREADY in it still spends its       */
            /* correction bit, so this is emphatically not a skip.    */
            pgIo->JPEGPG_iEobRun = pgIo->JPEGPG_iEobRun - 1;

            for (k = schIn->JPEGS_iSpectralStart;
                 k <= schIn->JPEGS_iSpectralEnd; k++)
            {   /* One band position per iteration. */
                iZig = (int)JPEG_arrDezigzag[k];

                if (arrBlockIo[iZig] != 0)
                {   /* A live coefficient, so a bit is waiting. */
                    if (!JPEGBR_TryGetBit(brdIo, &bBit, sReason))
                    {   /* The file is truncated at a correction bit. */
                        return(FALSE);
                    }

                    /* The rule the other refinement walk shares. */
                    Jpeg_ApplyRefinementBit(arrBlockIo, iZig, bBit, iBitValue);
                }
            }
        }
        else
        {   /* The ordinary refinement walk: symbols name runs of      */
            /* ZERO positions and introduce at most one coefficient.   */
            k = schIn->JPEGS_iSpectralStart;

            do
            {   /* One symbol, then the advance it describes. */
                if (!JPEGBR_TryDecodeHuffman(brdIo, tblAc, &iSymbol, sReason))
                {   /* An AC code the table does not contain. */
                    return(FALSE);
                }

                /* The symbol's two nibbles, and no new value so far. */
                iMagBits  = iSymbol & 0x0F;
                iRun      = iSymbol >> 4;
                iNewValue = 0;

                if (iMagBits == 0)
                {   /* Structural: an end-of-band run, or a ZRL. */
                    if (iRun < 15)
                    {   /* END-OF-BAND RUN, one shorter than the       */
                        /* first-pass form because this block is       */
                        /* finished by the advance below rather than   */
                        /* by breaking out.                            */
                        pgIo->JPEGPG_iEobRun = (1 << iRun) - 1;

                        if (iRun > 0)
                        {   /* Extra length bits, as in the first pass. */
                            if (!JPEGBR_TryGetBits(brdIo, iRun, &iExtra, sReason))
                            {   /* The run length ran off the end. */
                                return(FALSE);
                            }

                            /* The extra bits lengthen the run's count. */
                            pgIo->JPEGPG_iEobRun = pgIo->JPEGPG_iEobRun + iExtra;
                        }

                        /* Force the advance to run to the end of the   */
                        /* band, spending every correction bit on the   */
                        /* way, and introduce nothing.                  */
                        iRun = JPEG_BLOCK_SAMPLES;
                    }

                    /* r == 15 with s == 0 needs no branch: see the   */
                    /* function header.                               */
                }
                else
                {   /* A coefficient is being introduced. */
                    if (iMagBits != 1)
                    {   /* A refinement can only ever ADD one unit at   */
                        /* position Al, so the only legal magnitude     */
                        /* width is 1. Anything else means the stream   */
                        /* and the table disagree.                      */
                        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: progressive AC refinement magnitude width %d is illegal; only 1 is defined", iMagBits);
                        return(FALSE);
                    }

                    if (!JPEGBR_TryGetBit(brdIo, &bBit, sReason))
                    {   /* The file is truncated at the sign bit. */
                        return(FALSE);
                    }

                    if (bBit)
                    {   /* Sign bit set: the new coefficient is   */
                        /* positive.                              */
                        iNewValue = iBitValue;
                    }
                    else
                    {   /* Clear: negative. */
                        iNewValue = -iBitValue;
                    }
                }

                /* ADVANCE BY iRun, spending a correction bit at every    */
                /* live coefficient passed and counting down only the     */
                /* zero ones, then plant the new value in the zero slot   */
                /* the run lands on.                                      */
                while (k <= schIn->JPEGS_iSpectralEnd)
                {   /* One band position per iteration. */
                    iZig = (int)JPEG_arrDezigzag[k];
                    k    = k + 1;

                    if (arrBlockIo[iZig] != 0)
                    {   /* Live: this position owes a correction bit   */
                        /* and does NOT count against the run.         */
                        if (!JPEGBR_TryGetBit(brdIo, &bBit, sReason))
                        {   /* The file is truncated at a correction bit. */
                            return(FALSE);
                        }

                        /* The rule the end-of-band walk shares. */
                        Jpeg_ApplyRefinementBit(arrBlockIo, iZig, bBit,
                                                iBitValue);
                    }
                    else
                    {   /* A zero position, which is what the run   */
                        /* counts.                                  */
                        if (iRun == 0)
                        {   /* The run is spent, so this slot is where   */
                            /* the new coefficient goes -- and writing   */
                            /* a zero here, the ZRL case, is a correct   */
                            /* no-op.                                    */
                            arrBlockIo[iZig] = (int16_t)iNewValue;
                            break;
                        }

                        /* One more zero position of the run passed. */
                        iRun = iRun - 1;
                    }
                }
            }
            while (k <= schIn->JPEGS_iSpectralEnd);
        }
    }

    /* This scan's contribution to the block's band is in place. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_ApplyRefinementBit:                                                   */
/*                                                                            */
/* Applies one successive-approximation correction bit to a                   */
/* coefficient that is already non-zero.                                      */
/*                                                                            */
/* FACTORED OUT BECAUSE THE REFINEMENT PASS DOES THIS IN TWO PLACES           */
/* -- once inside an end-of-band run and once during the ordinary             */
/* advance -- and the two must agree exactly.  The rule is easy to            */
/* state and easy to get subtly wrong: the bit moves the magnitude            */
/* AWAY FROM ZERO by one unit, so a positive coefficient rises and a          */
/* negative one falls, and nothing happens at all when that unit is           */
/* already present.  Two copies would be two chances to write the             */
/* positive case correctly and the negative case as an OR.                    */
/*                                                                            */
/* Not a Try function: it cannot fail.  The caller has already read           */
/* the bit and established that the coefficient is non-zero, so there         */
/* is no input left that could be rejected.                                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrBlockIo : The block being refined, in natural order -- the block    */
/*                  itself.                                                   */
/*     iZig       : Natural-order index of the coefficient to touch.          */
/*     bBitSet    : The correction bit just read from the stream.             */
/*     iBitValue  : The magnitude one unit represents, 1 << Al.               */
/*                                                                            */
/* Returns:                                                                   */
/*     void       : The coefficient is updated in place.                      */
/*----------------------------------------------------------------------------*/
static void Jpeg_ApplyRefinementBit(int16_t arrBlockIo[], int iZig, int bBitSet, int iBitValue)
{
    if (!bBitSet)
    {   /* A clear bit says this coefficient is already as precise as   */
        /* this scan can make it.                                       */
        return;
    }

    if (((uint32_t)arrBlockIo[iZig] & (uint32_t)iBitValue) != 0)
    {   /* The unit's bit is already set in the value: nothing is   */
        /* added, as in stb.  Its source gives no reason for the    */
        /* test, so none is claimed here.                           */
        return;
    }

    if (arrBlockIo[iZig] > 0)
    {   /* Positive: away from zero is upward. */
        arrBlockIo[iZig] = Jpeg_Signed16((uint32_t)(arrBlockIo[iZig] + iBitValue));
    }
    else
    {   /* Negative: away from zero is downward. */
        arrBlockIo[iZig] = Jpeg_Signed16((uint32_t)(arrBlockIo[iZig] - iBitValue));
    }
}

/*----------------------------------------------------------------------------*/
/* Jpeg_TryParseSos:                                                          */
/*                                                                            */
/* Parses an SOS segment into a JPEGS_strctScanHeader.  The entropy-coded     */
/* bytes begin immediately after it, with no length and no marker to          */
/* announce them, which is why this is the one segment whose parse            */
/* has to leave the reader exactly where it stopped.                          */
/*                                                                            */
/* Transcoded from stbi__process_scan_header.                                 */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo     : Positioned on the segment length.  Left immediately         */
/*                after the segment, on the first entropy byte.               */
/*     hdrIn    : The frame header, needed to resolve component ids           */
/*                and to know whether progressive rules apply.                */
/*     tsIo     : The table store whose scan record and vectors the header    */
/*                is built over (the same record for every scan, nothing of   */
/*                it freed by a release), or null -- or a store with no scan  */
/*                room -- to allocate them.                                   */
/*     ppSchOut : Receives the parsed scan header; 0 on failure.              */
/*     sReason  : Set to the cause when the return is FALSE.                  */
/*                                                                            */
/* Returns:                                                                   */
/*     int      : TRUE when the scan header is valid and consistent with the  */
/*                frame; FALSE when it is refused, sReason saying why.        */
/*----------------------------------------------------------------------------*/
static int Jpeg_TryParseSos(BYTER_strctReader *brIo, JPEGH_strctHeader *hdrIn,
    JPEGTS_strctTableStore *tsIo, JPEGS_strctScanHeader **ppSchOut, char sReason[])
{
    JPEGS_strctScanHeader *schNew;
    int                    iLength;
    int                    iCount;
    int                    iId;
    int                    iTables;
    int                    iApprox;
    int                    iWhich;
    int                    i;

    /* No scan record yet; one made below is this parser's until it is   */
    /* handed to the caller.                                             */
    schNew = 0;

    /* Fail closed: no scan header unless every test below passes. */
    (*ppSchOut) = 0;
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    if (!Jpeg_TryReadSegmentLength(brIo, JPEG_MARKER_SOS, &iLength, sReason))
    {   /* No length where the segment must start. */
        goto Jpeg_TryParseSos_error_cleanup;
    }

    if (!BYTER_TryReadU8(brIo, &iCount))
    {   /* The payload ended before the component count. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: SOS ended where its component count belongs");
        goto Jpeg_TryParseSos_error_cleanup;
    }

    if (iCount < 1 || iCount > JPEG_MAX_COMPONENTS ||
        iCount > hdrIn->JPEGH_iComponentCount)
    {   /* A scan cannot carry more components than the frame has,   */
        /* and cannot carry none.                                    */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: SOS names %d components but the frame has %d", iCount, hdrIn->JPEGH_iComponentCount);
        goto Jpeg_TryParseSos_error_cleanup;
    }

    /* The payload is fixed by the component count: one byte of count,   */
    /* two per component, then the three spectral bytes.  The two the    */
    /* length field counts for itself are already gone from iLength.     */
    /* Checking it here means a damaged count is caught before it        */
    /* drives the loop below.                                            */
    if (iLength != (JPEG_SOS_FIXED_BYTES + (2 * iCount)))
    {   /* The declared length contradicts the component count. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: SOS length %d does not match its %d components", (iLength + JPEG_SEGMENT_LENGTH_BYTES), iCount);
        goto Jpeg_TryParseSos_error_cleanup;
    }

    /* One entry per scanned component in each of the three arrays. */
    if (tsIo != 0 && tsIo->JPEGTS_pScan != 0)
    {   /* With a store's scan room: its one record, rebuilt for this scan,   */
        /* and the three vectors laid over its scan ints, each                */
        /* JPEG_DECODE_COMPONENTS long and zeroed as calloc would leave       */
        /* them.  All of it is the store's, so never freed here.              */
        schNew = tsIo->JPEGTS_pScan;
        JPEGS_Init(schNew);
        memset(tsIo->JPEGTS_piScanVectors, 0, (size_t)JPEG_DECODE_SCAN_INTS * sizeof(*tsIo->JPEGTS_piScanVectors));
        schNew->JPEGS_iVectorsLength   = JPEG_DECODE_COMPONENTS;
        schNew->JPEGS_iComponentCount  = iCount;
        schNew->JPEGS_piComponentIndex = &tsIo->JPEGTS_piScanVectors[0];
        schNew->JPEGS_piDcTable        = &tsIo->JPEGTS_piScanVectors[JPEG_DECODE_COMPONENTS];
        schNew->JPEGS_piAcTable        = &tsIo->JPEGTS_piScanVectors[2 * JPEG_DECODE_COMPONENTS];
    }
    else
    {   /* No store: the record and its vectors allocated here. */
        schNew = malloc(sizeof(*schNew));

        if (schNew == 0)
        {   /* Out of memory for the scan record: refused. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not allocate the scan header");
            goto Jpeg_TryParseSos_error_cleanup;
        }

        /* The record is this parser's, marked so before its vectors are   */
        /* made, so a refusal frees whatever was made.                     */
        JPEGS_Init(schNew);
        schNew->JPEGS_bOwnRecord = TRUE;
        schNew->JPEGS_bOwnVectors = TRUE;
        schNew->JPEGS_iVectorsLength = iCount;
        schNew->JPEGS_iComponentCount = iCount;
        schNew->JPEGS_piComponentIndex = calloc((size_t)iCount, sizeof(*schNew->JPEGS_piComponentIndex));
        schNew->JPEGS_piDcTable = calloc((size_t)iCount, sizeof(*schNew->JPEGS_piDcTable));
        schNew->JPEGS_piAcTable = calloc((size_t)iCount, sizeof(*schNew->JPEGS_piAcTable));

        if (schNew->JPEGS_piComponentIndex == 0 ||
            schNew->JPEGS_piDcTable == 0 || schNew->JPEGS_piAcTable == 0)
        {   /* Out of memory for a vector: refused; the cleanup frees the   */
            /* record and any vectors made.                                 */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not allocate scan selectors");
            goto Jpeg_TryParseSos_error_cleanup;
        }
    }

    for (i = 0; i < iCount; i++)
    {   /* One scanned component per iteration. */
        if (!BYTER_TryReadU8(brIo, &iId))
        {   /* Ran out inside the component list. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: SOS ended at component %d", i);
            goto Jpeg_TryParseSos_error_cleanup;
        }

        if (!BYTER_TryReadU8(brIo, &iTables))
        {   /* The id arrived but not its table selectors. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: SOS component %d has no table selector byte", i);
            goto Jpeg_TryParseSos_error_cleanup;
        }

        /* Resolve the id to a frame component. A linear search over    */
        /* at most four entries, which is what the format's own         */
        /* structure invites -- ids are arbitrary bytes, not indices.   */
        for (iWhich = 0; iWhich < hdrIn->JPEGH_iComponentCount; iWhich++)
        {   /* Compare against each frame component's declared id. */
            if (hdrIn->JPEGH_ppComponents[iWhich]->JPEGC_iId == iId)
            {   /* Found the component this scan entry refers to. */
                break;
            }
        }

        if (iWhich == hdrIn->JPEGH_iComponentCount)
        {   /* An id the frame never declared. Refused rather than   */
            /* guessed at, because guessing produces a decode that   */
            /* looks right and assigns the wrong plane.              */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: SOS names component id %d, which the frame header does not declare", iId);
            goto Jpeg_TryParseSos_error_cleanup;
        }

        /* The selector byte packs Td high and Ta low. */
        schNew->JPEGS_piDcTable[i] = iTables >> 4;
        schNew->JPEGS_piAcTable[i] = iTables & 0x0F;

        if (schNew->JPEGS_piDcTable[i] >= JPEG_MAX_HUFF_TABLES)
        {   /* Td is four bits wide but only four tables exist. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: SOS component %d selects DC Huffman table %d, which is out of range", i, schNew->JPEGS_piDcTable[i]);
            goto Jpeg_TryParseSos_error_cleanup;
        }

        if (schNew->JPEGS_piAcTable[i] >= JPEG_MAX_HUFF_TABLES)
        {   /* Ta, same reasoning. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: SOS component %d selects AC Huffman table %d, which is out of range", i, schNew->JPEGS_piAcTable[i]);
            goto Jpeg_TryParseSos_error_cleanup;
        }

        /* The frame's index for the id, which is what the scan uses. */
        schNew->JPEGS_piComponentIndex[i] = iWhich;
    }

    if (!BYTER_TryReadU8(brIo, &schNew->JPEGS_iSpectralStart) ||
        !BYTER_TryReadU8(brIo, &schNew->JPEGS_iSpectralEnd) ||
        !BYTER_TryReadU8(brIo, &iApprox))
    {   /* The three bytes that close every SOS. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: SOS ended before its spectral selection bytes");
        goto Jpeg_TryParseSos_error_cleanup;
    }

    /* The last byte packs Ah high and Al low. */
    schNew->JPEGS_iApproxHigh = iApprox >> 4;
    schNew->JPEGS_iApproxLow  = iApprox & 0x0F;

    if (hdrIn->JPEGH_bProgressive)
    {   /* A progressive scan codes a band of coefficients at a band       */
        /* of bit positions, so all four values -- Ss, Se, and Ah and      */
        /* Al sharing a byte -- carry real meaning, and their ranges are   */
        /* what is checked here; the progressive scan walk adds one more   */
        /* refusal, an AC scan naming more than one component.             */
        /* Only the ranges, as stb checks them: a refinement scan's Al     */
        /* need not be one below its Ah, and no scan is held to the        */
        /* scans before it -- a DC first pass ahead of the AC bands,       */
        /* each band refined a bit at a time.  libjpeg-turbo 3.1.4         */
        /* refuses the first and only warns of the second; here each       */
        /* scan's bits go where its own header puts them.                  */
        if (schNew->JPEGS_iSpectralStart > JPEG_MAX_SPECTRAL ||
            schNew->JPEGS_iSpectralEnd > JPEG_MAX_SPECTRAL ||
            schNew->JPEGS_iSpectralStart > schNew->JPEGS_iSpectralEnd ||
            schNew->JPEGS_iApproxHigh > JPEG_MAX_APPROX ||
            schNew->JPEGS_iApproxLow > JPEG_MAX_APPROX)
        {   /* A band that does not exist or runs backwards. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: progressive SOS has an impossible spectral selection: Ss=%d Se=%d Ah=%d Al=%d", schNew->JPEGS_iSpectralStart, schNew->JPEGS_iSpectralEnd, schNew->JPEGS_iApproxHigh, schNew->JPEGS_iApproxLow);
            goto Jpeg_TryParseSos_error_cleanup;
        }
    }
    else
    {   /* A baseline scan codes the whole block at full precision, so Ss   */
        /* and the Ah / Al pair each have one legal value, 0, checked       */
        /* here; Se is tolerated and forced below.  The checks help catch   */
        /* a progressive file carrying a baseline frame marker -- most of   */
        /* its scans start past the DC or refine bits -- before its bytes   */
        /* decode to noise as baseline coefficients.                        */
        if (schNew->JPEGS_iSpectralStart != 0)
        {   /* A baseline scan that claims not to start at the DC. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: baseline SOS must start at coefficient 0, not %d", schNew->JPEGS_iSpectralStart);
            goto Jpeg_TryParseSos_error_cleanup;
        }

        if (schNew->JPEGS_iApproxHigh != 0 || schNew->JPEGS_iApproxLow != 0)
        {   /* Successive approximation in a baseline scan. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: baseline SOS must not use successive approximation, but declares Ah=%d Al=%d", schNew->JPEGS_iApproxHigh, schNew->JPEGS_iApproxLow);
            goto Jpeg_TryParseSos_error_cleanup;
        }

        /* Se is tolerated at any value and forced, exactly as the       */
        /* source does, whose comment says it "should be 63, but might   */
        /* be 0": the baseline walk covers the whole block whatever      */
        /* the byte says, so it carries nothing to preserve.             */
        schNew->JPEGS_iSpectralEnd = JPEG_MAX_SPECTRAL;
    }

    /* Handed to the caller only now that all of it has passed. */
    (*ppSchOut) = schNew;

    /* A scan header consistent with its frame, and the reader is now   */
    /* sitting on the first entropy-coded byte.                         */
    return(TRUE);

Jpeg_TryParseSos_error_cleanup:
    /* No partial scan reaches the caller: the release frees the record    */
    /* and its vectors where this parser made them, and leaves a store's   */
    /* record to the store.                                                */
    JPEGS_Release(&schNew);

    /* Refused: no scan record was handed to the caller, sReason says   */
    /* why.                                                             */
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* JPEG_TryWalkToScan:                                                        */
/*                                                                            */
/* Continues a walk that has already reached the frame header, past           */
/* any further table segments, and stops having parsed the first SOS.         */
/*                                                                            */
/* WHY THIS IS A SEPARATE WALK RATHER THAN AN EXTENSION OF                    */
/* JPEG_TryWalkToFrameHeader, which is the thing not to "tidy up"             */
/* later: that function is also the body of JPEG_TryReadHeader, the cheap     */
/* header-only entry point.  It stops at SOF ON PURPOSE, because that is the  */
/* last byte it needs, and reading on to the first SOS would make a header    */
/* probe parse every table segment as well.  Decoding needs more, so          */
/* decoding calls this afterwards.                                            */
/*                                                                            */
/* Jpeg_WriteMarkerSegments itself puts DHT after SOF, so a decoder           */
/* that skipped this walk would find no Huffman tables even in this           */
/* library's own files.                                                       */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo       : Positioned immediately after the frame header.            */
/*                  Left on the first entropy-coded byte.  A null pointer is  */
/*                  refused, as for hdrIo and ppSchOut.                       */
/*     hdrIo      : The frame header. A DRI met here updates its              */
/*                  restart interval, which is why it is in/out.              */
/*     arrQuantIo : The four 64-entry quantisation tables, in natural         */
/*                  order. Filled by any DQT met here.                        */
/*     arrHuffIo  : The eight Huffman table slots. Filled by any DHT.         */
/*     tsIo       : The table store those tables are built over, or null for  */
/*                  tables the parsers allocate.                              */
/*     ppSchOut   : Receives the parsed scan header; 0 on failure.            */
/*     sReason    : Set to the cause when the return is FALSE.                */
/*                                                                            */
/* Returns:                                                                   */
/*     int        : TRUE when an SOS was reached and parsed; FALSE when the   */
/*                  walk or the scan header is refused, sReason saying why.   */
/*----------------------------------------------------------------------------*/
int JPEG_TryWalkToScan(BYTER_strctReader *brIo, JPEGH_strctHeader *hdrIo, int *arrQuantIo[],
    JPEGHT_strctHuffmanTable *arrHuffIo[], JPEGTS_strctTableStore *tsIo,
    JPEGS_strctScanHeader **ppSchOut, char sReason[])
{
    char sMarkerText[sizeof("SOF14 (differential arithmetic progressive)")];
    int  iMarker;

    if (brIo == 0 || hdrIo == 0 || ppSchOut == 0)
    {   /* No reader, no frame header or no place for the scan header:      */
        /* refused before anything is read (the refusal text is kept word   */
        /* for word for the callers).                                       */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: invalid scan reader/header/output");
        return(FALSE);
    }

    /* Fail closed: no scan header unless an SOS parses below. */
    (*ppSchOut) = 0;
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    for (;;)
    {   /* One marker per iteration until SOS or an error ends it. */
        if (!JPEG_TryReadMarker(brIo, &iMarker, sReason))
        {   /* The file ended with no scan in it, so it declares an   */
            /* image and then never codes one.                        */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: no scan (SOS) before the end of the data");
            return(FALSE);
        }

        if (iMarker == JPEG_MARKER_SOS)
        {   /* The thing we came for. */
            return(Jpeg_TryParseSos(brIo, hdrIo, tsIo, ppSchOut, sReason));
        }

        if (iMarker == JPEG_MARKER_EOI)
        {   /* EOI appeared without any scan. This distinguishes an     */
            /* explicit end marker from running out of bytes; it does   */
            /* not establish why the scan is missing.                   */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: reached EOI without finding a scan");
            return(FALSE);
        }

        if (JPEG_IsStartOfFrame(iMarker))
        {   /* A second frame header. Multi-frame JPEG is not a thing   */
            /* this library decodes, and silently taking the first      */
            /* would be a guess about which one the data belongs to.    */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: a second frame header (%s) appeared before any scan", JPEG_MarkerToText(iMarker, sMarkerText, (int)sizeof(sMarkerText)));
            return(FALSE);
        }

        if (!Jpeg_TryProcessSegment(brIo, iMarker, hdrIo, arrQuantIo, arrHuffIo, tsIo,
                                    sReason))
        {   /* A malformed segment, one this library does not support, or no   */
            /* memory for a table.  The message already names which.           */
            return(FALSE);
        }
    }
}

/*----------------------------------------------------------------------------*/
/* Jpeg_ComponentBlockCounts:                                                 */
/*                                                                            */
/* Works out how many 8x8 blocks one component occupies, across and           */
/* down, in a NON-INTERLEAVED scan.                                           */
/*                                                                            */
/* THESE ARE NOT THE FRAME's MCU COUNTS, AND THE DIFFERENCE MATTERS.  An      */
/* interleaved scan is walked in MCUs, and a component's blocks inside one    */
/* are fixed by its sampling factors.  A non-interleaved scan's MCU is one    */
/* block of its component: the scan is that component's own blocks in         */
/* raster order, and how many there are depends only on the component's own   */
/* effective size.  The frame's MCU counts can differ from it: at a width of  */
/* 17 with luma sampled 2 and chroma 1, the frame has two MCUs across and     */
/* luma three blocks, so using them here would decode too FEW of a            */
/* full-resolution component's blocks.                                        */
/*                                                                            */
/* The effective size is the image size scaled by this component's            */
/* sampling factors against the maxima, rounded UP -- a chroma plane          */
/* at half resolution still needs a whole final block for an odd              */
/* remainder.                                                                 */
/*                                                                            */
/* Not a Try function: every input has already been validated by              */
/* Jpeg_TryParseSof, which rejects a zero factor and a zero                   */
/* dimension, so there is no failure left to report.                          */
/*                                                                            */
/* Arguments:                                                                 */
/*     hdrIn        : The frame header, for the image size and the            */
/*                    sampling maxima.                                        */
/*     iComponent   : Index into hdrIn->JPEGH_ppComponents.                   */
/*     piBlocksXOut : Receives the block count across.                        */
/*     piBlocksYOut : Receives the block count down.                          */
/*                                                                            */
/* Returns:                                                                   */
/*     void         : Both counts are at least 1.                             */
/*----------------------------------------------------------------------------*/
static void Jpeg_ComponentBlockCounts(JPEGH_strctHeader *hdrIn, int iComponent, int *piBlocksXOut,
    int *piBlocksYOut)
{
    JPEGC_strctComponent *cmpUse;
    int                   iEffectiveWidth;
    int                   iEffectiveHeight;

    /* The component whose factors scale the image size below. */
    cmpUse = hdrIn->JPEGH_ppComponents[iComponent];

    /* Scale by this component's factors against the frame's maxima,   */
    /* rounding up so a partial sample still gets covered.             */
    iEffectiveWidth = ((hdrIn->JPEGH_iWidth * cmpUse->JPEGC_iHorizontalFactor) +
                       hdrIn->JPEGH_iMaxHorizontalFactor - 1) /
                      hdrIn->JPEGH_iMaxHorizontalFactor;

    iEffectiveHeight = ((hdrIn->JPEGH_iHeight * cmpUse->JPEGC_iVerticalFactor) +
                        hdrIn->JPEGH_iMaxVerticalFactor - 1) /
                       hdrIn->JPEGH_iMaxVerticalFactor;

    /* Then round each up to whole blocks. */
    (*piBlocksXOut) = (iEffectiveWidth + 7) / 8;
    (*piBlocksYOut) = (iEffectiveHeight + 7) / 8;
}

/*----------------------------------------------------------------------------*/
/* JPEG_TryDecodeScanBlocks:                                                  */
/*                                                                            */
/* Decodes a whole baseline scan into coefficient blocks, handling            */
/* restart markers: one component's blocks in raster order, or                */
/* several components taking turns inside each MCU.  Every block              */
/* comes out dequantised and in natural order.                                */
/*                                                                            */
/* HOW RESTARTS WORK, because the countdown is easy to get subtly             */
/* wrong.  In a non-interleaved scan every BLOCK is one MCU, so the           */
/* interval counts blocks; in an interleaved scan it counts MCUs.             */
/* Between continuing intervals the encoder writes an RSTn marker,            */
/* flushes to a byte boundary and resets its own DC predictor; the decoder    */
/* must discard its partial byte, clear the predictor and carry on, which     */
/* Jpeg_TryHandleRestart does.  If what is waiting is NOT a restart           */
/* marker the scan simply ENDS -- that is the source's behaviour, and         */
/* it yields the blocks decoded so far rather than nothing at all.            */
/* The positions never reached keep their decoded byte at zero, and a         */
/* component the scan does not name keeps its store untouched, which the      */
/* caller has to handle.                                                      */
/*                                                                            */
/* A COMPONENT AN EARLIER SCAN SUPPLIED IS DECODED AND DISCARDED: its         */
/* blocks go through a 64-sample block on this function's stack, so the       */
/* stream is read past them correctly and the coefficients the first scan     */
/* gave stand.  stb writes every scan's blocks into the component's plane,    */
/* so there a later scan's blocks replace an earlier one's; the two differ    */
/* only on a file that supplies a component in two baseline scans.            */
/*                                                                            */
/* Transcoded from the baseline half of                                       */
/* stbi__parse_entropy_coded_data, minus the IDCT call, which this            */
/* function deliberately leaves to its caller.                                */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo         : Positioned on the first entropy-coded byte.  A null     */
/*                    pointer is refused, as for every pointer argument.      */
/*     hdrIn        : The frame header.                                       */
/*     schIn        : The scan header from Jpeg_TryParseSos.                  */
/*     arrQuantIn   : The four quantisation tables, natural order.            */
/*     arrHuffIn    : The eight Huffman table slots.                          */
/*     arrStoresIo  : One coefficient store per FRAME component.  Each        */
/*                    component this scan supplies first is readied           */
/*                    (Jpeg_TryPrepareStore: storage made when absent, the    */
/*                    scan's grid recorded) and its blocks decoded into it;   */
/*                    on a FALSE return the caller still releases them.       */
/*     piMarkerOut  : Receives the marker that ended the scan, or             */
/*                    JPEG_MARKER_NONE when the scan ended before the         */
/*                    reader met one -- the caller then scans for it.         */
/*     sReason      : Set to the cause when the return is FALSE.              */
/*                                                                            */
/* Returns:                                                                   */
/*     int          : TRUE when the scan was read, to its end or to a stop    */
/*                    where a restart was due; FALSE on a null argument, a    */
/*                    missing table, a store too small, no memory, or a       */
/*                    corrupt block.                                          */
/*----------------------------------------------------------------------------*/
int JPEG_TryDecodeScanBlocks(BYTER_strctReader *brIo, JPEGH_strctHeader *hdrIn,
    JPEGS_strctScanHeader *schIn, int *arrQuantIn[], JPEGHT_strctHuffmanTable *arrHuffIn[],
    JPEGCS_strctCoefficientStore arrStoresIo[], int *piMarkerOut,
    char sReason[])
{
    char sPrefix[sizeof("JPEG: MCU (,) component : ") + (3 * sizeof(int) * CHAR_BIT)];

    JPEGBR_strctBitReader         brdEntropy;
    JPEGC_strctComponent         *cmpUse;
    JPEGHT_strctHuffmanTable     *arrScanDc[JPEG_MAX_COMPONENTS];
    JPEGHT_strctHuffmanTable     *arrScanAc[JPEG_MAX_COMPONENTS];
    JPEGCS_strctCoefficientStore *arrScanStore[JPEG_MAX_COMPONENTS];
    int16_t                       arrDiscard[JPEG_BLOCK_SAMPLES];
    int16_t                      *pBlock;
    int                          *arrScanQuant[JPEG_MAX_COMPONENTS];
    int                           aiScanIndex[JPEG_MAX_COMPONENTS];
    int                           aiScanBlocksX[JPEG_MAX_COMPONENTS];
    int                           aiScanBlocksY[JPEG_MAX_COMPONENTS];
    int                           aiDcPred[JPEG_MAX_COMPONENTS];
    int                           iComponent;
    int                           iToGo;
    int                           iInterval;
    int                           iSlot;
    int                           iBlockX;
    int                           iBlockY;
    int                           k;
    int                           i;
    int                           j;
    int                           x;
    int                           y;

    if (brIo == 0 || hdrIn == 0 || schIn == 0 || arrQuantIn == 0 ||
        arrHuffIn == 0 || arrStoresIo == 0 || piMarkerOut == 0)
    {   /* A null argument: refused before anything is touched (the   */
        /* refusal text is kept word for word for the callers).       */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: invalid baseline scan arguments");
        return(FALSE);
    }

    /* No marker known until the walk below meets one. */
    (*piMarkerOut) = JPEG_MARKER_NONE;
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    /* Per SCANNED component, in the scan's own order.                       */
    /* At most JPEG_MAX_COMPONENTS entries are selected by the parsed SOS;   */
    /* a null store entry means "decode into the discard block".             */
    memset(aiScanIndex, 0, sizeof(aiScanIndex));
    memset(aiScanBlocksX, 0, sizeof(aiScanBlocksX));
    memset(aiScanBlocksY, 0, sizeof(aiScanBlocksY));
    memset(arrScanQuant, 0, sizeof(arrScanQuant));
    memset(arrScanDc, 0, sizeof(arrScanDc));
    memset(arrScanAc, 0, sizeof(arrScanAc));
    memset(arrScanStore, 0, sizeof(arrScanStore));

    /* RESOLVE EVERY SCANNED COMPONENT BEFORE DECODING ANYTHING.        */
    /* A table this scan needs but the file never defined is a fault    */
    /* in the FILE, and finding all of them up front means the reason   */
    /* names the missing table rather than reporting a corrupt block    */
    /* three hundred blocks later.                                      */
    for (k = 0; k < schIn->JPEGS_iComponentCount; k++)
    {   /* One scanned component per iteration, in interleave order. */
        iComponent     = schIn->JPEGS_piComponentIndex[k];
        aiScanIndex[k] = iComponent;
        cmpUse         = hdrIn->JPEGH_ppComponents[iComponent];

        /* The frame, not the scan, says which DQT slot this one uses. */
        arrScanQuant[k] = arrQuantIn[cmpUse->JPEGC_iQuantTable];

        if (arrScanQuant[k] == 0)
        {   /* A slot no DQT filled: the file names a table it never   */
            /* defined, refused by name rather than decoded flat.      */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: component %d needs quantisation table %d, which the file never defined", iComponent, cmpUse->JPEGC_iQuantTable);
            goto JPEG_TryDecodeScanBlocks_error_cleanup;
        }

        /* The scan's DC selector, in the DC half of the eight slots. */
        iSlot        = (JPEG_HUFFMAN_CLASS_DC * JPEG_MAX_HUFF_TABLES) +
                       schIn->JPEGS_piDcTable[k];
        arrScanDc[k] = arrHuffIn[iSlot];

        if (arrScanDc[k] == 0)
        {   /* A scan selecting a DC table no DHT defined. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the scan needs DC Huffman table %d, which the file never defined", schIn->JPEGS_piDcTable[k]);
            goto JPEG_TryDecodeScanBlocks_error_cleanup;
        }

        /* And its AC selector, in the AC half. */
        iSlot        = (JPEG_HUFFMAN_CLASS_AC * JPEG_MAX_HUFF_TABLES) +
                       schIn->JPEGS_piAcTable[k];
        arrScanAc[k] = arrHuffIn[iSlot];

        if (arrScanAc[k] == 0)
        {   /* Same for AC. Checked separately so the reason names   */
            /* which of the two is missing.                          */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the scan needs AC Huffman table %d, which the file never defined", schIn->JPEGS_piAcTable[k]);
            goto JPEG_TryDecodeScanBlocks_error_cleanup;
        }

        /* THE TWO INTERLEAVE MODES SIZE THEIR GRIDS DIFFERENTLY, and          */
        /* this is the single most important difference between them.          */
        /* A non-interleaved scan holds exactly the blocks the                 */
        /* component's own size needs.  An interleaved one is walked           */
        /* in whole MCUs, so the last MCU of a row or column is                */
        /* decoded in full even where it hangs off the edge -- the             */
        /* grid is MCU-ALIGNED and can be larger, and the surplus is dropped   */
        /* only at color conversion.                                           */
        if (schIn->JPEGS_iComponentCount == 1)
        {   /* Non-interleaved: the component's own blocks. */
            Jpeg_ComponentBlockCounts(hdrIn, iComponent, &iBlockX, &iBlockY);
        }
        else
        {   /* Interleaved: MCU-aligned, so a whole number of MCUs. */
            iBlockX = hdrIn->JPEGH_iMcuCountX * cmpUse->JPEGC_iHorizontalFactor;
            iBlockY = hdrIn->JPEGH_iMcuCountY * cmpUse->JPEGC_iVerticalFactor;
        }

        /* The scan's grid for this component, which the walk below uses   */
        /* whether its blocks are kept or discarded.                       */
        aiScanBlocksX[k] = iBlockX;
        aiScanBlocksY[k] = iBlockY;

        if (arrStoresIo[iComponent].JPEGCS_bHave)
        {   /* An earlier scan supplied this component (or this scan named   */
            /* it already): its blocks here are decoded into the discard     */
            /* block and its store left as it is.                            */
            arrScanStore[k] = 0;
        }
        else
        {   /* First supplied here: its store readied at this scan's grid,   */
            /* every decoded byte zero until its block decodes.              */
            if (!Jpeg_TryPrepareStore(hdrIn, iComponent, iBlockX, iBlockY, FALSE,
                                      &arrStoresIo[iComponent], sReason))
            {   /* No storage could be made, or a caller's store is too small. */
                goto JPEG_TryDecodeScanBlocks_error_cleanup;
            }

            /* This scan's blocks of the component go into its store. */
            arrScanStore[k] = &arrStoresIo[iComponent];
        }
    }

    /* The predictors start at zero, and the reader over the entropy data. */
    memset(aiDcPred, 0, sizeof(aiDcPred));
    JPEGBR_Init(&brdEntropy, brIo);

    /* A restart interval of zero means "no restarts", expressed as a   */
    /* countdown that cannot reach zero within any real image rather    */
    /* than as a flag tested in the inner loop. That is the source's    */
    /* trick and it keeps the hot path branch-free of the question.     */
    if (hdrIn->JPEGH_iRestartInterval > 0)
    {   /* DRI gave a real interval. */
        iInterval = hdrIn->JPEGH_iRestartInterval;
    }
    else
    {   /* No DRI, so nothing will ever restart. */
        iInterval = INT_MAX;
    }

    /* The countdown starts full. */
    iToGo = iInterval;

    if (schIn->JPEGS_iComponentCount == 1)
    {   /* NON-INTERLEAVED: one component, its own blocks in raster   */
        /* order, and every BLOCK counts as one MCU for restarts.     */
        iComponent = aiScanIndex[0];
        iBlockX    = aiScanBlocksX[0];
        iBlockY    = aiScanBlocksY[0];

        for (y = 0; y < iBlockY; y++)
        {   /* One row of blocks per iteration. */
            for (x = 0; x < iBlockX; x++)
            {   /* One block per iteration: its place in the store, or the      */
                /* discard block when an earlier scan supplied the component.   */
                if (arrScanStore[0] == 0)
                {   /* Decoded only to read the stream past it. */
                    pBlock = arrDiscard;
                }
                else
                {   /* Decoded where it lives in the component's store. */
                    pBlock = &arrScanStore[0]->JPEGCS_pCoefficients[((y * iBlockX) + x) * JPEG_BLOCK_SAMPLES];
                }

                if (!Jpeg_TryDecodeBlockAt(&brdEntropy, arrScanDc[0], arrScanAc[0],
                                           arrScanQuant[0], aiDcPred, iComponent,
                                           pBlock, sReason))
                {   /* A corrupt block. Refused rather than skipped:    */
                    /* the DC predictor is a running total, so every    */
                    /* later block would be wrong too and the damage    */
                    /* would look like a decoder fault, not bad data.   */
                    Jpeg_SetReason(sPrefix, (int)sizeof(sPrefix), "JPEG: block (%d,%d): ", x, y);
                    Jpeg_PrefixReason(sReason, IMG_REASON_BYTES, sPrefix);
                    goto JPEG_TryDecodeScanBlocks_error_cleanup;
                }

                if (arrScanStore[0] != 0)
                {   /* Kept: the block counted as decoded at its raster position. */
                    arrScanStore[0]->JPEGCS_pDecoded[(y * iBlockX) + x] = 1;
                }

                /* One block done against the restart interval. */
                iToGo = iToGo - 1;

                if (iToGo <= 0)
                {   /* The interval expired; a continuing scan needs an RSTn here. */
                    if (!Jpeg_TryHandleRestart(&brdEntropy, aiDcPred, 0))
                    {   /* Not a restart: stop at this boundary, which can   */
                        /* also be the normal scan end. Keep the blocks      */
                        /* already decoded.                                  */
                        (*piMarkerOut) = brdEntropy.JPEGBR_iMarker;

                        /* Keep the accepted blocks up to this scan boundary. */
                        return(TRUE);
                    }

                    /* Resynchronised: a full interval again. */
                    iToGo = iInterval;
                }
            }
        }
    }
    else
    {   /* INTERLEAVED: the components take turns INSIDE each MCU,    */
        /* each contributing h x v blocks, and the whole MCU counts   */
        /* as one unit for restarts.  The order is the SCAN's, not    */
        /* the frame's, which is why aiScanIndex exists.              */
        for (j = 0; j < hdrIn->JPEGH_iMcuCountY; j++)
        {   /* One MCU row per iteration. */
            for (i = 0; i < hdrIn->JPEGH_iMcuCountX; i++)
            {   /* One MCU per iteration. */
                for (k = 0; k < schIn->JPEGS_iComponentCount; k++)
                {   /* One component's turn within this MCU. */
                    iComponent = aiScanIndex[k];
                    cmpUse     = hdrIn->JPEGH_ppComponents[iComponent];

                    for (y = 0; y < cmpUse->JPEGC_iVerticalFactor; y++)
                    {   /* This component's block rows in the MCU. */
                        for (x = 0; x < cmpUse->JPEGC_iHorizontalFactor; x++)
                        {   /* One block per iteration: where it sits in   */
                            /* this component's MCU-aligned grid.          */
                            iBlockX = (i * cmpUse->JPEGC_iHorizontalFactor) + x;
                            iBlockY = (j * cmpUse->JPEGC_iVerticalFactor) + y;

                            /* Its place in the store at the scan's grid,    */
                            /* or the discard block, as in the walk above.   */
                            if (arrScanStore[k] == 0)
                            {   /* Decoded only to read the stream past it. */
                                pBlock = arrDiscard;
                            }
                            else
                            {   /* Decoded where it lives in the component's store. */
                                pBlock = &arrScanStore[k]->JPEGCS_pCoefficients[
                                    ((iBlockY * aiScanBlocksX[k]) + iBlockX) * JPEG_BLOCK_SAMPLES];
                            }

                            if (!Jpeg_TryDecodeBlockAt(&brdEntropy, arrScanDc[k],
                                                       arrScanAc[k], arrScanQuant[k],
                                                       aiDcPred, iComponent, pBlock,
                                                       sReason))
                            {   /* A corrupt block anywhere derails    */
                                /* every component after it, because   */
                                /* they share one bit stream.          */
                                Jpeg_SetReason(sPrefix, (int)sizeof(sPrefix), "JPEG: MCU (%d,%d) component %d: ", i, j, iComponent);
                                Jpeg_PrefixReason(sReason, IMG_REASON_BYTES, sPrefix);
                                goto JPEG_TryDecodeScanBlocks_error_cleanup;
                            }

                            if (arrScanStore[k] != 0)
                            {   /* Kept: the block counted as decoded at its grid position. */
                                arrScanStore[k]->JPEGCS_pDecoded[
                                    (iBlockY * aiScanBlocksX[k]) + iBlockX] = 1;
                            }
                        }
                    }
                }

                /* THE COUNTDOWN IS PER MCU, NOT PER BLOCK, here.       */
                /* A restart interval counts MCUs, and an interleaved   */
                /* MCU holds several blocks -- decrementing per block   */
                /* would look for a marker in the middle of one.        */
                iToGo = iToGo - 1;

                if (iToGo <= 0)
                {   /* The interval expired between MCUs. */
                    if (!Jpeg_TryHandleRestart(&brdEntropy, aiDcPred, 0))
                    {   /* Not a restart: stop at this boundary, which can   */
                        /* also be the normal scan end.  Keep the blocks     */
                        /* already decoded.                                  */
                        (*piMarkerOut) = brdEntropy.JPEGBR_iMarker;

                        /* Keep the accepted blocks up to this scan boundary. */
                        return(TRUE);
                    }

                    /* Resynchronised: a full interval again. */
                    iToGo = iInterval;
                }
            }
        }
    }

    /* The whole walk finished: the marker the reader met, if it met one   */
    /* before the last block.                                              */
    (*piMarkerOut) = brdEntropy.JPEGBR_iMarker;

    /* Every block position in every scanned component was decoded. */
    return(TRUE);

JPEG_TryDecodeScanBlocks_error_cleanup:
    /* Nothing of this function's own to free: the stores are the   */
    /* caller's, and the caller releases them on this refusal.      */
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_TryPrepareStore:                                                      */
/*                                                                            */
/* Readies one component's coefficient store for the scan that supplies       */
/* it: room for every block the component can have, the supplying grid        */
/* recorded, and each block's decoded byte set for what follows.              */
/*                                                                            */
/* THE ROOM IS THE COMPONENT's MCU-ALIGNED BLOCKS, the larger of the two      */
/* shapes a scan can give it (see JPEGCS_strctCoefficientStore), so the       */
/* same storage serves an interleaved and a non-interleaved scan alike,       */
/* and a later scan never needs more.  A store with no storage is given       */
/* storage made here, which the store then owns; a store with storage is      */
/* used as it is, refused when it holds less than that room.                  */
/*                                                                            */
/* BASELINE AND PROGRESSIVE DIFFER IN WHAT IS CLEARED.  A baseline block is   */
/* cleared by its decoder before it is filled, and one no scan reaches        */
/* must stay out of the plane, so the decoded bytes start at zero and the     */
/* coefficients are left as they are.  A progressive scan ADDS to what        */
/* earlier scans left, and a block no scan writes still holds real, zero      */
/* coefficients, so the coefficients start at zero and every decoded byte     */
/* at one -- the same as allocating every block zero-filled up front.         */
/*                                                                            */
/* Arguments:                                                                 */
/*     hdrIn        : The frame header: the MCU counts and the component's    */
/*                    sampling factors.                                       */
/*     iComponent   : The frame component, an index into the header's list.   */
/*     iBlocksX     : The supplying scan's block columns, and the stride.     */
/*     iBlocksY     : The supplying scan's block rows.                        */
/*     bProgressive : TRUE for a progressive frame's store (coefficients      */
/*                    zeroed, every block decoded), FALSE for a baseline      */
/*                    scan's (no block decoded yet).                          */
/*     storeIo      : The store, its storage made here when it has none.      */
/*     sReason      : Receives what could not be done on a FALSE return.      */
/*                                                                            */
/* Returns:                                                                   */
/*     int          : TRUE when the store is ready; FALSE when its storage    */
/*                    could not be made, is smaller than the component's      */
/*                    room, or would hold more samples than an int counts.    */
/*----------------------------------------------------------------------------*/
static int Jpeg_TryPrepareStore(JPEGH_strctHeader *hdrIn, int iComponent, int iBlocksX,
    int iBlocksY, int bProgressive, JPEGCS_strctCoefficientStore *storeIo, char sReason[])
{
    JPEGC_strctComponent *cmpUse;
    int64_t               lBlocks;

    /* The component's MCU-aligned block count, in int64_t: a frame's    */
    /* sixteen-bit sides times the sampling factors can pass int range   */
    /* once multiplied by the 64 samples of a block.                     */
    cmpUse  = hdrIn->JPEGH_ppComponents[iComponent];
    lBlocks = (int64_t)(hdrIn->JPEGH_iMcuCountX * cmpUse->JPEGC_iHorizontalFactor) *
              (int64_t)(hdrIn->JPEGH_iMcuCountY * cmpUse->JPEGC_iVerticalFactor);

    if ((lBlocks * JPEG_BLOCK_SAMPLES) > (int64_t)INT_MAX)
    {   /* More samples than an int can count: refused, in the words of   */
        /* the coefficients' allocation failure below.                    */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not allocate coefficient block");
        return(FALSE);
    }

    if (storeIo->JPEGCS_pCoefficients == 0 && storeIo->JPEGCS_pDecoded == 0)
    {   /* No storage yet: the decoder makes both arrays, zero-filled, and   */
        /* the store owns them from here, so JPEGCS_Release frees them on    */
        /* every exit, a partial allocation included.                        */
        storeIo->JPEGCS_bOwnStorage = TRUE;
        storeIo->JPEGCS_pDecoded = calloc((size_t)lBlocks, sizeof(*storeIo->JPEGCS_pDecoded));

        if (storeIo->JPEGCS_pDecoded == 0)
        {   /* The block grid -- its decoded bytes -- could not be made. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not allocate component block grid");
            return(FALSE);
        }

        /* The grid's length recorded once it exists. */
        storeIo->JPEGCS_iDecodedLength = (int)lBlocks;

        /* The coefficients, every block's 64 samples in one run. */
        storeIo->JPEGCS_pCoefficients = calloc((size_t)(lBlocks * JPEG_BLOCK_SAMPLES),
                                               sizeof(*storeIo->JPEGCS_pCoefficients));

        if (storeIo->JPEGCS_pCoefficients == 0)
        {   /* The coefficient blocks could not be made. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not allocate coefficient block");
            return(FALSE);
        }

        /* The coefficients' length, now that they exist. */
        storeIo->JPEGCS_iCoefficientsLength = (int)(lBlocks * JPEG_BLOCK_SAMPLES);
    }

    if (storeIo->JPEGCS_pCoefficients == 0 || storeIo->JPEGCS_pDecoded == 0 ||
        (int64_t)storeIo->JPEGCS_iCoefficientsLength < (lBlocks * JPEG_BLOCK_SAMPLES) ||
        (int64_t)storeIo->JPEGCS_iDecodedLength < lBlocks)
    {   /* A caller's store missing one array or holding less than the room. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: component %d's coefficient store holds less than its %lld blocks", iComponent, (long long)lBlocks);
        return(FALSE);
    }

    if (bProgressive)
    {   /* PROGRESSIVE: zero coefficients for the scans to refine, and   */
        /* every block counted as decoded.                               */
        memset(storeIo->JPEGCS_pCoefficients, 0,
               (size_t)(lBlocks * JPEG_BLOCK_SAMPLES) * sizeof(*storeIo->JPEGCS_pCoefficients));
        memset(storeIo->JPEGCS_pDecoded, 1, (size_t)lBlocks);
    }
    else
    {   /* BASELINE: no block decoded yet; each block's decoder clears it. */
        memset(storeIo->JPEGCS_pDecoded, 0, (size_t)lBlocks);
    }

    /* The supplying grid, which is also the stride, and the component   */
    /* counted as supplied so a later scan of it is discarded.           */
    storeIo->JPEGCS_iBlocksX = iBlocksX;
    storeIo->JPEGCS_iBlocksY = iBlocksY;
    storeIo->JPEGCS_bHave    = TRUE;

    /* Ready for the scan. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* JPEG_TryReadLaterScans:                                                    */
/*                                                                            */
/* A sequential frame's scans after its first, read until every               */
/* component has its blocks.  A sequential file may carry its                 */
/* components in several scans -- one per component, say, each                */
/* non-interleaved -- and stb_image reads every scan whatever the             */
/* frame, so a component the first scan did not carry is filled from          */
/* the scan that does.  A component already filled keeps its first            */
/* blocks.  Tables between the scans are read as the progressive              */
/* walk reads them.  The frame ending first is no failure here: a             */
/* component still without blocks is the caller's refusal.                    */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo         : Positioned where the last scan's decode left it.        */
/*     hdrIn        : The frame header.  A null pointer is refused, as for    */
/*                    arrStoresIo.                                            */
/*     arrQuantIo   : The four quantisation tables; a DQT between             */
/*                    scans replaces one.                                     */
/*     arrHuffIo    : The eight Huffman slots; likewise for a DHT.            */
/*     tsIo         : The table store those tables are built over, or null    */
/*                    for tables the parsers allocate.                        */
/*     iMarkerIn    : The marker that ended the last scan, or                 */
/*                    JPEG_MARKER_NONE when it ended before one.              */
/*     arrStoresIo  : One coefficient store per frame component; a later      */
/*                    scan fills a store no scan has supplied yet, and its    */
/*                    blocks of a store already supplied are discarded.       */
/*     sReason      : Set to the cause when the return is FALSE.              */
/*                                                                            */
/* Returns:                                                                   */
/*     int          : TRUE when every component has its blocks or the frame   */
/*                    ended; FALSE on a null argument, a malformed scan,      */
/*                    scan header or segment, a second frame header, or no    */
/*                    memory.                                                 */
/*----------------------------------------------------------------------------*/
int JPEG_TryReadLaterScans(BYTER_strctReader *brIo, JPEGH_strctHeader *hdrIn, int *arrQuantIo[],
    JPEGHT_strctHuffmanTable *arrHuffIo[], JPEGTS_strctTableStore *tsIo, int iMarkerIn,
    JPEGCS_strctCoefficientStore arrStoresIo[], char sReason[])
{
    char sMarkerText[sizeof("SOF14 (differential arithmetic progressive)")];

    JPEGS_strctScanHeader *schNext;
    int                    iMarker;
    int                    i;
    int                    bMissing;

    if (hdrIn == 0 || arrStoresIo == 0)
    {   /* No frame header or no stores: refused before anything is read   */
        /* (the refusal text is kept word for word for the callers).       */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: invalid later-scan geometry storage");
        return(FALSE);
    }

    /* Each later scan's header is this function's own until it is released. */
    schNext = 0;

    /* No reason yet; the walk starts at the last scan's marker. */
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");
    iMarker = iMarkerIn;

    for (;;)
    {   /* One later scan per iteration, until nothing is missing or   */
        /* the frame ends.                                             */

        /* Whether any component is still without blocks. */
        bMissing = FALSE;

        for (i = 0; i < hdrIn->JPEGH_iComponentCount; i++)
        {   /* One frame component per iteration. */
            if (!arrStoresIo[i].JPEGCS_bHave)
            {   /* Still without blocks: a later scan must carry it. */
                bMissing = TRUE;
            }
        }

        if (!bMissing)
        {   /* Every component has its blocks: whatever follows is not   */
            /* read, as a one-scan file's tail never was.                */
            return(TRUE);
        }

        if (iMarker == JPEG_MARKER_NONE)
        {   /* The last scan stopped short of its marker: find it. */
            if (!Jpeg_TryScanForMarker(brIo, &iMarker, sReason))
            {   /* No marker and no more data: the frame ends here,   */
                /* and the caller refuses what is still missing.      */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");
                return(TRUE);
            }
        }

        while (iMarker != JPEG_MARKER_SOS)
        {   /* One marker per iteration until the next scan starts. */
            if (iMarker == JPEG_MARKER_EOI)
            {   /* The frame is complete, a component still missing:   */
                /* the caller's refusal names it.                      */
                return(TRUE);
            }

            if (JPEG_IsStartOfFrame(iMarker))
            {   /* A second frame header mid-file. */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: a second frame header (%s) appeared between sequential scans", JPEG_MarkerToText(iMarker, sMarkerText, (int)sizeof(sMarkerText)));
                goto JPEG_TryReadLaterScans_error_cleanup;
            }

            if (!JPEG_IsRestart(iMarker))
            {   /* A table or metadata segment between the scans, read   */
                /* into the tables the next scan uses.                   */
                if (!Jpeg_TryProcessSegment(brIo, iMarker, hdrIn, arrQuantIo, arrHuffIo, tsIo,
                                            sReason))
                {   /* A malformed segment, refused. */
                    goto JPEG_TryReadLaterScans_error_cleanup;
                }
            }

            /* The next marker; a stray restart marker needs nothing   */
            /* but this step over it.                                  */
            if (!JPEG_TryReadMarker(brIo, &iMarker, sReason))
            {   /* No marker next: the data ends here, tolerated, and   */
                /* the caller refuses what is still missing.            */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");
                return(TRUE);
            }
        }

        /* The next scan's header, then its blocks. */
        if (!Jpeg_TryParseSos(brIo, hdrIn, tsIo, &schNext, sReason))
        {   /* A malformed scan header. */
            goto JPEG_TryReadLaterScans_error_cleanup;
        }

        /* The scan decoded straight into the stores: a component no       */
        /* earlier scan carried is taken from this one, at the grid this   */
        /* scan gives it (a non-interleaved scan sizes it to the           */
        /* component itself), and a component already carried keeps its    */
        /* first blocks, this scan's being discarded.                      */
        if (!JPEG_TryDecodeScanBlocks(brIo, hdrIn, schNext, arrQuantIo, arrHuffIo,
                                      arrStoresIo, &iMarker, sReason))
        {   /* The scan's entropy-coded data was refused. */
            goto JPEG_TryReadLaterScans_error_cleanup;
        }

        /* This scan's header is finished with. */
        JPEGS_Release(&schNext);
    }

JPEG_TryReadLaterScans_error_cleanup:
    /* The stores stay the caller's, the components already taken among   */
    /* them; only this scan's header is this function's to release.       */
    JPEGS_Release(&schNext);

    /* Refused, sReason saying why; the stores keep what the scans before   */
    /* this one supplied.                                                   */
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_TryHandleRestart:                                                     */
/*                                                                            */
/* Consumes a restart marker if one is waiting, and resets the state          */
/* a restart is defined to reset.                                             */
/*                                                                            */
/* FACTORED OUT BECAUSE BOTH INTERLEAVE MODES DO IT IDENTICALLY, and          */
/* because the half that gets forgotten is the DC predictors rather           */
/* than the marker.  Forgetting the predictors still decodes the              */
/* first interval perfectly and produces a brightness that drifts             */
/* from there on -- a fault that looks like a bad file.  One copy is          */
/* one place to get it right.                                                 */
/*                                                                            */
/* THE END-OF-BAND RUN IS RESET TOO, and that half is progressive-            */
/* only and easy to miss.  A restart resynchronises the entropy               */
/* stream completely, so a run still counting down across blocks does         */
/* not continue past the marker.  Letting it survive silently                 */
/* swallows the first blocks of the next interval -- they are treated         */
/* as empty rather than decoded -- which reads as patches of missing          */
/* detail rather than as a fault.                                             */
/*                                                                            */
/* Arguments:                                                                 */
/*     brdIo       : The entropy reader; this helper tops it up so a pending  */
/*                   marker can be latched.                                   */
/*     arrDcPredIo : Per-component DC predictors, zeroed on a real            */
/*                   restart and left alone otherwise.                        */
/*     pgIo        : Progressive state whose end-of-band run is               */
/*                   cleared, or null on the baseline path, which has         */
/*                   no such run to clear.                                    */
/*                                                                            */
/* Returns:                                                                   */
/*     int         : TRUE when a restart was consumed and the caller should   */
/*                   continue; FALSE when what is waiting is NOT a restart,   */
/*                   which ends the scan.                                     */
/*----------------------------------------------------------------------------*/
static int Jpeg_TryHandleRestart(JPEGBR_strctBitReader *brdIo, int arrDcPredIo[],
    JPEGPG_strctProgressiveState *pgIo)
{
    int i;

    /* The marker is discovered by the refill, not by looking ahead,   */
    /* so the reader has to be walked far enough to meet it first.     */
    JPEGBR_TopUp(brdIo);

    /* Any of the eight restart markers is taken, in any order, as       */
    /* stb takes them: the number a marker carries is not checked        */
    /* against the interval it should close.  The data between markers   */
    /* is decoded in file order either way, so a well-formed file is     */
    /* unaffected; a file that lost an interval has its later ones       */
    /* placed early, where libjpeg-turbo 3.1.4 tracks the expected       */
    /* number and hands a mismatch to its resynchronisation.             */
    if (!JPEG_IsRestart(brdIo->JPEGBR_iMarker))
    {   /* Whatever is here, it is not a restart, so the scan ends. */
        return(FALSE);
    }

    /* The reader drops its partial byte and clears the stall. */
    JPEGBR_Reset(brdIo);

    for (i = 0; i < JPEG_MAX_COMPONENTS; i++)
    {   /* Every component's running DC returns to zero. */
        arrDcPredIo[i] = 0;
    }

    if (pgIo != 0)
    {   /* A progressive scan: the band run stops at the marker. */
        pgIo->JPEGPG_iEobRun = 0;
    }

    /* Resynchronised, and the caller may carry on. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_TryPrepareProgressive:                                                */
/*                                                                            */
/* Readies every component's store for a progressive frame, before any        */
/* scan is read.                                                              */
/*                                                                            */
/* EVERY BLOCK IS READY UP FRONT, the opposite of a baseline scan's           */
/* block-by-block decode.  A progressive scan does not necessarily visit      */
/* every block -- an end-of-band run skips whole stretches, and a band        */
/* scan touches only part of each block -- so a block that no scan ever       */
/* wrote is still a real block whose coefficients are all legitimately        */
/* zero.                                                                      */
/*                                                                            */
/* THE GRID IS MCU-ALIGNED FOR EVERY COMPONENT.  See the note on              */
/* JPEGPG_strctProgressiveState: one store serves a DC scan that may          */
/* interleave its components and the per-component AC scans, so it takes the  */
/* larger shape, and the non-interleaved walk uses the component's own        */
/* extent -- never larger -- at that stride.                                  */
/*                                                                            */
/* Every dimension it uses was validated by Jpeg_TryParseSof, which lets a    */
/* header alone size all of this before any scan is read.  A failure          */
/* leaves the stores readied so far as they are, for the caller's release.    */
/*                                                                            */
/* Arguments:                                                                 */
/*     hdrIn       : The frame header, for the component list and the MCU     */
/*                   counts.                                                  */
/*     arrStoresIo : One store per frame component, readied here.             */
/*                                                                            */
/* Returns:                                                                   */
/*     int         : TRUE when every store is ready, all coefficients zero;   */
/*                   FALSE when one could not be made or a caller's store is  */
/*                   too small.                                               */
/*----------------------------------------------------------------------------*/
static int Jpeg_TryPrepareProgressive(JPEGH_strctHeader *hdrIn,
    JPEGCS_strctCoefficientStore arrStoresIo[])
{
    char                  sIgnored[IMG_REASON_BYTES];
    JPEGC_strctComponent *cmpUse;
    int                   i;

    for (i = 0; i < hdrIn->JPEGH_iComponentCount; i++)
    {   /* One component per iteration: its store at the MCU-aligned   */
        /* shape.  The helper's own reason is not used -- the caller   */
        /* answers every failure here in the frame's one sentence.     */
        cmpUse = hdrIn->JPEGH_ppComponents[i];

        if (!Jpeg_TryPrepareStore(hdrIn, i,
                                  hdrIn->JPEGH_iMcuCountX * cmpUse->JPEGC_iHorizontalFactor,
                                  hdrIn->JPEGH_iMcuCountY * cmpUse->JPEGC_iVerticalFactor,
                                  TRUE, &arrStoresIo[i], sIgnored))
        {   /* Not enough memory, or a caller's store too small: the frame is refused. */
            return(FALSE);
        }
    }

    /* Ready for the first scan to start refining. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* JPEG_TryDecodeScanProgressive:                                             */
/*                                                                            */
/* Walks one progressive scan's entropy data, refining the frame's            */
/* coefficient buffers in place.                                              */
/*                                                                            */
/* Transcoded from the progressive half of                                    */
/* stbi__parse_entropy_coded_data.                                            */
/*                                                                            */
/* THE INTERLEAVE RULE IS NOT THE BASELINE ONE, and this is the trap          */
/* the function exists to get right.  A progressive DC scan may               */
/* interleave several components and is walked in MCUs; a progressive         */
/* AC scan is ALWAYS single-component and is walked in that                   */
/* component's own blocks, because a band of one component cannot be          */
/* interleaved with a band of another.  So the mode is chosen by the          */
/* scan's component COUNT exactly as in baseline, but the two arms            */
/* select the applicable block decoder and the non-interleaved arm            */
/* indexes at a stride it does not walk.                                      */
/*                                                                            */
/* A SHORT SCAN IS NOT AN ERROR, matching the baseline walk: when the         */
/* restart check finds something that is not a restart, what has been         */
/* decoded so far stands and the caller moves on to the next marker.          */
/* A progressive file that loses its last scans is still a decodable          */
/* picture, merely a less refined one -- which is the entire premise          */
/* of progressive coding.                                                     */
/*                                                                            */
/* WHY THE MARKER COMES BACK OUT.  The bit reader looks ahead, so by          */
/* the time the last block is decoded it has usually already met the          */
/* next marker, CONSUMED its two bytes and latched it.  A caller that         */
/* then went looking for a marker at the byte cursor would be two             */
/* bytes past it.  But the look-ahead is only a few bytes deep, so            */
/* the reader can equally stop short of the marker -- which is why            */
/* the caller must handle both and cannot simply assume either.               */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo        : The byte reader, positioned at the entropy data.  A null */
/*                   pointer is refused, as for every pointer argument.       */
/*     hdrIn       : The frame header.                                        */
/*     schIn       : This scan's header.                                      */
/*     arrHuffIn   : All defined Huffman tables, DC then AC.                  */
/*     pgIo        : The frame's coefficients, refined in place.              */
/*     piMarkerOut : Receives the marker that ended the entropy data if the   */
/*                   reader happened to run into one, or JPEG_MARKER_NONE if  */
/*                   it stopped before reaching it.  BOTH ARE NORMAL -- see   */
/*                   above.                                                   */
/*     sReason     : Receives the cause when the return is FALSE.             */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when this scan was accepted, including tolerated            */
/*           termination; FALSE when the scan was refused.                    */
/*----------------------------------------------------------------------------*/
int JPEG_TryDecodeScanProgressive(BYTER_strctReader *brIo, JPEGH_strctHeader *hdrIn,
    JPEGS_strctScanHeader *schIn, JPEGHT_strctHuffmanTable *arrHuffIn[],
    JPEGPG_strctProgressiveState *pgIo, int *piMarkerOut, char sReason[])
{
    char sPrefix[sizeof("JPEG: progressive MCU (,) component : ") + (3 * sizeof(int) * CHAR_BIT)];

    JPEGBR_strctBitReader     brdEntropy;
    JPEGC_strctComponent     *cmpUse;
    JPEGHT_strctHuffmanTable *tblUse;
    JPEGHT_strctHuffmanTable *arrScanDc[JPEG_MAX_COMPONENTS];
    JPEGHT_strctHuffmanTable *arrScanAc[JPEG_MAX_COMPONENTS];
    int16_t                  *pComponentCoefficients;
    int                       aiScanIndex[JPEG_MAX_COMPONENTS];
    int                       aiDcPred[JPEG_MAX_COMPONENTS];
    int                       iComponent;
    int                       iStride;
    int                       iWalkX;
    int                       iWalkY;
    int                       iToGo;
    int                       iInterval;
    int                       iSlot;
    int                       iBlockX;
    int                       iBlockY;
    int                       k;
    int                       i;
    int                       j;
    int                       x;
    int                       y;

    if (brIo == 0 || hdrIn == 0 || schIn == 0 || arrHuffIn == 0 ||
        pgIo == 0 || piMarkerOut == 0)
    {   /* A null argument: refused before anything is touched (the   */
        /* refusal text is kept word for word for the callers).       */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: invalid progressive scan arguments");
        return(FALSE);
    }

    /* No marker and no reason, until something below says otherwise. */
    (*piMarkerOut) = JPEG_MARKER_NONE;
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    /* Per SCANNED component, in the scan's own order: only the first    */
    /* JPEGS_iComponentCount entries are used, the parsed SOS bounding   */
    /* that count.                                                       */
    memset(aiScanIndex, 0, sizeof(aiScanIndex));
    memset(arrScanDc, 0, sizeof(arrScanDc));
    memset(arrScanAc, 0, sizeof(arrScanAc));

    /* RESOLVE EVERY TABLE THIS SCAN NEEDS BEFORE DECODING ANYTHING,    */
    /* the same discipline the baseline walk uses and for the same      */
    /* reason: a missing table named up front beats a corrupt block     */
    /* reported three hundred blocks later.                             */
    /*                                                                  */
    /* ONLY THE TABLES THE SCAN ACTUALLY USES ARE REQUIRED, which is    */
    /* the one difference from baseline.  A DC walk reads no AC table   */
    /* and an AC walk no DC table, so the unused selector may point     */
    /* at a slot no DHT ever filled.  Demanding both would refuse a     */
    /* file for a table nothing reads.                                  */
    for (k = 0; k < schIn->JPEGS_iComponentCount; k++)
    {   /* One scanned component per iteration, in interleave order. */
        iComponent     = schIn->JPEGS_piComponentIndex[k];
        aiScanIndex[k] = iComponent;

        if (schIn->JPEGS_iSpectralStart == 0)
        {   /* A DC scan: its first pass decodes through a DC table,     */
            /* which must exist; a refinement pass (Ah not zero) reads   */
            /* one bit per block and no table, so its selector is not    */
            /* held against it, as stb's walk does not.                  */
            iSlot  = (JPEG_HUFFMAN_CLASS_DC * JPEG_MAX_HUFF_TABLES) +
                     schIn->JPEGS_piDcTable[k];
            tblUse = arrHuffIn[iSlot];

            if (tblUse == 0 && schIn->JPEGS_iApproxHigh == 0)
            {   /* A first DC pass naming a table no DHT built. */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the progressive DC scan needs Huffman table %d, which the file never defined", schIn->JPEGS_piDcTable[k]);
                return(FALSE);
            }

            /* The table this component's DC walk will use. */
            arrScanDc[k] = tblUse;
        }
        else
        {   /* An AC scan, so an AC table must exist instead. */
            iSlot  = (JPEG_HUFFMAN_CLASS_AC * JPEG_MAX_HUFF_TABLES) +
                     schIn->JPEGS_piAcTable[k];
            tblUse = arrHuffIn[iSlot];

            if (tblUse == 0)
            {   /* A progressive AC scan naming a table no DHT built. */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the progressive AC scan needs Huffman table %d, which the file never defined", schIn->JPEGS_piAcTable[k]);
                return(FALSE);
            }

            /* The table this component's AC walk will use. */
            arrScanAc[k] = tblUse;
        }
    }

    /* Predictors at zero for this scan, and a reader over its data. */
    memset(aiDcPred, 0, sizeof(aiDcPred));
    JPEGBR_Init(&brdEntropy, brIo);

    /* THE BAND RUN STARTS IDLE AT EVERY SCAN, not merely at every    */
    /* restart. stbi__jpeg_reset is called at the head of each scan   */
    /* and clears it there too; a run left over from the previous     */
    /* scan would swallow the first blocks of this one.               */
    pgIo->JPEGPG_iEobRun = 0;

    if (hdrIn->JPEGH_iRestartInterval > 0)
    {   /* DRI gave a real interval. */
        iInterval = hdrIn->JPEGH_iRestartInterval;
    }
    else
    {   /* No DRI, so nothing will ever restart. */
        iInterval = INT_MAX;
    }

    /* The countdown starts full. */
    iToGo = iInterval;

    if (schIn->JPEGS_iComponentCount == 1)
    {   /* NON-INTERLEAVED: this component's own blocks in raster   */
        /* order, every block counting as one MCU for restarts.     */
        iComponent             = aiScanIndex[0];
        pComponentCoefficients = pgIo->JPEGPG_pStores[iComponent].JPEGCS_pCoefficients;
        iStride                = pgIo->JPEGPG_pStores[iComponent].JPEGCS_iBlocksX;

        /* THE WALK AND THE STRIDE CAN BE DIFFERENT NUMBERS HERE. The   */
        /* extent comes from the component's own size; the index        */
        /* multiplier is the MCU-aligned width the buffer was built     */
        /* with. Using one for both shears the image.                   */
        Jpeg_ComponentBlockCounts(hdrIn, iComponent, &iWalkX, &iWalkY);

        for (y = 0; y < iWalkY; y++)
        {   /* One row of blocks per iteration. */
            for (x = 0; x < iWalkX; x++)
            {   /* One block per iteration. */
                if (schIn->JPEGS_iSpectralStart == 0)
                {   /* A DC scan that happens to name one component: the   */
                    /* block refined where it lies in the store.           */
                    if (!Jpeg_TryDecodeBlockProgDcAt(&brdEntropy, arrScanDc[0], aiDcPred,
                                                     iComponent, schIn,
                                                     &pComponentCoefficients[((y * iStride) + x) * JPEG_BLOCK_SAMPLES],
                                                     sReason))
                    {   /* A corrupt block derails everything after. */
                        Jpeg_SetReason(sPrefix, (int)sizeof(sPrefix), "JPEG: progressive DC block (%d,%d): ", x, y);
                        Jpeg_PrefixReason(sReason, IMG_REASON_BYTES, sPrefix);
                        return(FALSE);
                    }
                }
                else
                {   /* The ordinary case: a band of one component,   */
                    /* refined in place, the scan's run passed on.   */
                    if (!Jpeg_TryDecodeBlockProgAcAt(&brdEntropy, arrScanAc[0], schIn, pgIo,
                                                     &pComponentCoefficients[((y * iStride) + x) * JPEG_BLOCK_SAMPLES],
                                                     sReason))
                    {   /* A corrupt block derails everything after. */
                        Jpeg_SetReason(sPrefix, (int)sizeof(sPrefix), "JPEG: progressive AC block (%d,%d): ", x, y);
                        Jpeg_PrefixReason(sReason, IMG_REASON_BYTES, sPrefix);
                        return(FALSE);
                    }
                }

                /* One block done against the restart interval. */
                iToGo = iToGo - 1;

                if (iToGo <= 0)
                {   /* The interval expired, so an RSTn ought to be   */
                    /* sitting here -- unless this was the scan's     */
                    /* last block, where the next marker ends it.     */
                    if (!Jpeg_TryHandleRestart(&brdEntropy, aiDcPred, pgIo))
                    {   /* Not a restart: stop this scan at the boundary,   */
                        /* which can also be its normal end. Keep its       */
                        /* accepted refinements.                            */
                        (*piMarkerOut) = brdEntropy.JPEGBR_iMarker;

                        /* Keep the accepted refinements up to this scan boundary. */
                        return(TRUE);
                    }

                    /* Resynchronised: a full interval again. */
                    iToGo = iInterval;
                }
            }
        }
    }
    else
    {   /* INTERLEAVED: only a DC scan can be, and it is walked in    */
        /* whole MCUs with the components taking turns inside each.   */
        if (schIn->JPEGS_iSpectralStart != 0)
        {   /* An AC scan naming several components: malformed, as       */
            /* libjpeg-turbo's jdphuff.c holds too ("AC scans may have   */
            /* only one component").  stb has no such test: its          */
            /* interleaved walk just calls the DC decoder.               */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: a progressive AC scan must name exactly one component, but this one names %d", schIn->JPEGS_iComponentCount);
            return(FALSE);
        }

        for (j = 0; j < hdrIn->JPEGH_iMcuCountY; j++)
        {   /* One MCU row per iteration. */
            for (i = 0; i < hdrIn->JPEGH_iMcuCountX; i++)
            {   /* One MCU per iteration. */
                for (k = 0; k < schIn->JPEGS_iComponentCount; k++)
                {   /* One component's turn within this MCU. */
                    iComponent             = aiScanIndex[k];
                    cmpUse                 = hdrIn->JPEGH_ppComponents[iComponent];
                    pComponentCoefficients = pgIo->JPEGPG_pStores[iComponent].JPEGCS_pCoefficients;
                    iStride                = pgIo->JPEGPG_pStores[iComponent].JPEGCS_iBlocksX;

                    for (y = 0; y < cmpUse->JPEGC_iVerticalFactor; y++)
                    {   /* This component's block rows in the MCU. */
                        for (x = 0; x < cmpUse->JPEGC_iHorizontalFactor; x++)
                        {   /* One block per iteration: where it sits in   */
                            /* this component's MCU-aligned grid.          */
                            iBlockX = (i * cmpUse->JPEGC_iHorizontalFactor) + x;
                            iBlockY = (j * cmpUse->JPEGC_iVerticalFactor) + y;

                            if (!Jpeg_TryDecodeBlockProgDcAt(&brdEntropy, arrScanDc[k], aiDcPred,
                                                             iComponent, schIn,
                                                             &pComponentCoefficients[((iBlockY * iStride) + iBlockX) * JPEG_BLOCK_SAMPLES],
                                                             sReason))
                            {   /* One corrupt block derails every     */
                                /* component after it in the stream.   */
                                Jpeg_SetReason(sPrefix, (int)sizeof(sPrefix), "JPEG: progressive MCU (%d,%d) component %d: ", i, j, iComponent);
                                Jpeg_PrefixReason(sReason, IMG_REASON_BYTES, sPrefix);
                                return(FALSE);
                            }
                        }
                    }
                }

                /* The countdown is per MCU, not per block, exactly   */
                /* as in the baseline interleaved walk.               */
                iToGo = iToGo - 1;

                if (iToGo <= 0)
                {   /* The interval expired between MCUs. */
                    if (!Jpeg_TryHandleRestart(&brdEntropy, aiDcPred, pgIo))
                    {   /* Not a restart: stop at this boundary, which can   */
                        /* also be the normal scan end.  Keep the accepted   */
                        /* refinements.                                      */
                        (*piMarkerOut) = brdEntropy.JPEGBR_iMarker;

                        /* Keep the accepted refinements up to this scan boundary. */
                        return(TRUE);
                    }

                    /* Resynchronised: a full interval again. */
                    iToGo = iInterval;
                }
            }
        }
    }

    /* The reader has usually met the next marker on its look-ahead   */
    /* by now; when it has not, this stays JPEG_MARKER_NONE and the   */
    /* caller scans forward for it instead.                           */
    (*piMarkerOut) = brdEntropy.JPEGBR_iMarker;

    /* Every block this scan was responsible for has been refined. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_DequantizeProgressive:                                                */
/*                                                                            */
/* Multiplies every coefficient of every block by its quantisation            */
/* table, once the last scan has been read.                                   */
/*                                                                            */
/* THIS IS THE STEP THE BASELINE PATH DOES INSIDE THE BLOCK DECODER,          */
/* moved to the end because a progressive block is revisited.  See            */
/* the note on JPEGPG_strctProgressiveState: scaling on the first visit       */
/* would leave every later refinement adding un-scaled units to scaled        */
/* ones, which produces an image that is right in its low frequencies         */
/* and increasingly wrong in its detail -- plausible enough to pass a         */
/* casual look.                                                               */
/*                                                                            */
/* Both sides are already in NATURAL order -- the coefficients were           */
/* scattered through the dezigzag table as they were decoded, and             */
/* Jpeg_TryParseDqt de-zigzags the tables as it reads them -- so this         */
/* is a straight element-wise multiply with no reordering.                    */
/*                                                                            */
/* Not a Try function: every table a component names is defined, the caller   */
/* having refused a frame that names one that is not, and a product that      */
/* will not fit a short is saturated rather than refused.  See the note on    */
/* the clamp below.  It takes the progressive state that carries the stores.  */
/*                                                                            */
/* Arguments:                                                                 */
/*     pgIo       : The frame's state; its stores' coefficients are scaled    */
/*                  in place.                                                 */
/*     hdrIn      : The frame header, for the per-component table             */
/*                  selection.                                                */
/*     arrQuantIn : The four quantisation tables, natural order; every one a  */
/*                  component names is defined, its caller having refused a   */
/*                  frame that names one that is not.                         */
/*                                                                            */
/* Returns:                                                                   */
/*     void       : Every coefficient is dequantised.                         */
/*----------------------------------------------------------------------------*/
static void Jpeg_DequantizeProgressive(JPEGPG_strctProgressiveState *pgIo,
    JPEGH_strctHeader *hdrIn, int *arrQuantIn[])
{
    JPEGCS_strctCoefficientStore *storeUse;
    int16_t                      *pBlock;
    int                          *piTable;
    int                           iProduct;
    int                           iComponent;
    int                           b;
    int                           i;

    for (iComponent = 0; iComponent < hdrIn->JPEGH_iComponentCount; iComponent++)
    {   /* One component per iteration: its store, its blocks (the       */
        /* MCU-aligned grid it was readied at) and the table its frame   */
        /* entry names.                                                  */
        storeUse = &pgIo->JPEGPG_pStores[iComponent];
        piTable  = arrQuantIn[
            hdrIn->JPEGH_ppComponents[iComponent]->JPEGC_iQuantTable];

        for (b = 0; b < (storeUse->JPEGCS_iBlocksX * storeUse->JPEGCS_iBlocksY); b++)
        {   /* One block per iteration, at its place in the store. */
            pBlock = &storeUse->JPEGCS_pCoefficients[b * JPEG_BLOCK_SAMPLES];

            for (i = 0; i < JPEG_BLOCK_SAMPLES; i++)
            {   /* One coefficient per iteration: an int, so the   */
                /* multiply itself cannot overflow.                */
                iProduct = pBlock[i] * piTable[i];

                /* SATURATED RATHER THAN REFUSED, a departure both from    */
                /* the baseline decoder's Jpeg_Mul2ShortsValid check       */
                /* and from the source: stb multiplies into a short and    */
                /* lets it wrap. A wrap can turn an extreme coefficient    */
                /* into an opposite-sign value, while a clamp only loses   */
                /* the excess. Why refusing was passed over is not         */
                /* recorded; by here every scan has already been read.     */
                if (iProduct > INT16_MAX)
                {   /* Above the range a short can hold. */
                    iProduct = INT16_MAX;
                }
                else if (iProduct < INT16_MIN)
                {   /* Below it. */
                    iProduct = INT16_MIN;
                }

                /* Safe now, and the block is its own destination. */
                pBlock[i] = (int16_t)iProduct;
            }
        }
    }
}

/*----------------------------------------------------------------------------*/
/* Jpeg_TryScanForMarker:                                                     */
/*                                                                            */
/* Walks forward through the data until it finds the next real                */
/* marker, skipping anything that is not one.                                 */
/*                                                                            */
/* WHY THIS IS NOT JPEG_TryReadMarker.  That function demands a 0xFF          */
/* at the cursor and reports a fault when it does not find one, which         */
/* is exactly right between segments, where the position is known             */
/* precisely.  After a scan's entropy data the position is NOT known          */
/* precisely: the encoder pads to a byte boundary, the bit reader             */
/* stops when its window is full rather than when the data runs out,          */
/* and some encoders leave junk before the next marker.  Demanding            */
/* the marker be the very next byte would refuse ordinary files.              */
/*                                                                            */
/* A STUFFED 0xFF00 IS SKIPPED RATHER THAN REPORTED, for the same             */
/* reason: it means the walk is still inside entropy data that the            */
/* bit reader did not consume, which is normal here and a fault only          */
/* where the position was supposed to be exact.                               */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo        : The byte reader, advanced past the marker found.         */
/*     piMarkerOut : Receives the marker's second byte.                       */
/*     sReason     : Receives the cause when the return is FALSE.             */
/*                                                                            */
/* Returns:                                                                   */
/*     int         : TRUE when a marker was found; FALSE when the data ran    */
/*                   out first (or ended in a lone 0xFF), which for a         */
/*                   progressive file is the end of the work rather than an   */
/*                   error.                                                   */
/*----------------------------------------------------------------------------*/
static int Jpeg_TryScanForMarker(BYTER_strctReader *brIo, int *piMarkerOut, char sReason[])
{
    int iByte;
    int iNext;

    /* No marker and no reason, until something below says otherwise. */
    (*piMarkerOut) = JPEG_MARKER_NONE;
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    for (;;)
    {   /* One byte per iteration until a marker turns up. */
        if (!BYTER_TryReadU8(brIo, &iByte))
        {   /* The data ended with no further marker in it. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the data ended while looking for the marker after a scan");
            return(FALSE);
        }

        if (iByte != 0xFF)
        {   /* Padding, or entropy data the bit reader left behind. */
            continue;
        }

        for (;;)
        {   /* Consume a run of fill bytes, if there is one. */
            if (!BYTER_TryReadU8(brIo, &iNext))
            {   /* A trailing 0xFF that names nothing. */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the data ends with an unterminated marker after a scan");
                return(FALSE);
            }

            if (iNext != JPEG_MARKER_FILL)
            {   /* The first byte after the fill run. */
                break;
            }
        }

        if (iNext == JPEG_MARKER_STUFF)
        {   /* A stuffed literal, so this 0xFF was data. Keep going. */
            continue;
        }

        /* Past the fill and not stuffed, so this is the marker. */
        (*piMarkerOut) = iNext;

        /* A real marker, with any fill before it consumed. */
        return(TRUE);
    }
}

/*----------------------------------------------------------------------------*/
/* JPEG_TryDecodeProgressiveFrame:                                            */
/*                                                                            */
/* Decodes the reached scans of a progressive frame into one                  */
/* coefficient buffer and dequantises the result.                             */
/*                                                                            */
/* Transcoded from the scan loop of stbi__decode_jpeg_image plus              */
/* stbi__jpeg_finish.                                                         */
/*                                                                            */
/* THE SEGMENTS BETWEEN SCANS ARE NOT DECORATION.  A progressive file         */
/* may define NEW HUFFMAN TABLES between one scan and the next, as            */
/* stb's scan loop allows for.  A driver that looked only for the next SOS    */
/* and skipped the segments would decode the first scan and then fail on      */
/* a table the file did define and it did not read.                           */
/*                                                                            */
/* A MISSING EOI IS TOLERATED, and so is a scan that ends early.              */
/* Progressive coding exists so that a partial file is a viewable             */
/* picture, and refusing one because its last refinement is missing           */
/* would throw that picture away.  What is decoded stands, and the            */
/* caller gets it.  sReason may then hold why the walk stopped, on a          */
/* true return; only a false return makes it the result.                      */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo       : The byte reader, positioned at the first scan's           */
/*                  entropy data.                                             */
/*     hdrIn      : The frame header.                                         */
/*     schFirst   : The first scan's header, already parsed by                */
/*                  JPEG_TryWalkToScan.                                       */
/*     arrQuantIo : The quantisation tables; a later DQT may add to           */
/*                  them, which is why this is not read-only.                 */
/*     arrHuffIo  : The Huffman tables, likewise added to by a later          */
/*                  DHT.                                                      */
/*     tsIo       : The table store those later tables are built over, or     */
/*                  null for tables the parsers allocate.                     */
/*     arrStoresIo : One coefficient store per frame component, which         */
/*                   receive the finished, dequantised coefficients; a store  */
/*                   with no storage is given storage the decoder owns, and   */
/*                   on a FALSE return the caller still releases them.        */
/*     sReason     : Receives the cause when the return is FALSE.  A null     */
/*                   brIo, hdrIn, schFirst, arrQuantIo, arrHuffIo or          */
/*                   arrStoresIo is refused.                                  */
/*                                                                            */
/* Returns:                                                                   */
/*     int         : TRUE when the frame was decoded; FALSE when the file is  */
/*                   malformed, an argument is null, a store is too small or  */
/*                   memory ran out.                                          */
/*----------------------------------------------------------------------------*/
int JPEG_TryDecodeProgressiveFrame(BYTER_strctReader *brIo, JPEGH_strctHeader *hdrIn,
    JPEGS_strctScanHeader *schFirst, int *arrQuantIo[], JPEGHT_strctHuffmanTable *arrHuffIo[],
    JPEGTS_strctTableStore *tsIo, JPEGCS_strctCoefficientStore arrStoresIo[], char sReason[])
{
    char sMarkerText[sizeof("SOF14 (differential arithmetic progressive)")];

    JPEGPG_strctProgressiveState  pgFrame;
    JPEGPG_strctProgressiveState *pgNew;
    JPEGS_strctScanHeader        *schUse;
    int                           bDone;
    int                           bFoundScan;
    int                           iMarker;
    int                           iScans;
    int                           i;

    if (brIo == 0 || hdrIn == 0 || schFirst == 0 || arrQuantIo == 0 ||
        arrHuffIo == 0 || arrStoresIo == 0)
    {   /* A null argument: refused before anything is touched (the   */
        /* refusal text is kept word for word for the callers).       */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: invalid progressive frame arguments");
        return(FALSE);
    }

    /* The first scan is borrowed and later scan headers are local.  The   */
    /* progressive state is a record of this function's own, over the      */
    /* caller's stores, so it needs no allocation and no release of its    */
    /* storage -- the stores stay the caller's on every exit.              */
    JPEGPG_Init(&pgFrame);
    pgNew = &pgFrame;
    schUse = schFirst;
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    /* The frame's stores, every block sized by the header alone    */
    /* before any scan is read -- so a damaged header can ask for   */
    /* more than the machine has, and that is a refusal.            */
    if (!Jpeg_TryPrepareProgressive(hdrIn, arrStoresIo))
    {   /* Not enough memory for the frame's coefficients, or a caller's store too small: refused. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: a progressive frame of %dx%d needs more memory than is available", hdrIn->JPEGH_iWidth, hdrIn->JPEGH_iHeight);
        goto JPEG_TryDecodeProgressiveFrame_error_cleanup;
    }

    /* The state borrows the readied stores for the whole frame. */
    pgFrame.JPEGPG_pStores       = arrStoresIo;
    pgFrame.JPEGPG_iStoresLength = hdrIn->JPEGH_iComponentCount;

    /* The walk starts on the scan in hand. */
    schUse = schFirst;
    bDone  = FALSE;
    iScans = 0;

    while (!bDone)
    {   /* One scan, then whatever segments precede the next one. */
        if (!JPEG_TryDecodeScanProgressive(brIo, hdrIn, schUse, arrHuffIo,
                                           pgNew, &iMarker, sReason))
        {   /* A malformed scan. Refused rather than salvaged: unlike   */
            /* a scan that merely ends early, its header or its data    */
            /* is wrong, and a later scan would refine coefficients     */
            /* from a stream no longer known to be in step.             */
            goto JPEG_TryDecodeProgressiveFrame_error_cleanup;
        }

        /* One more scan is folded in. */
        iScans = iScans + 1;

        if (iMarker == JPEG_MARKER_NONE)
        {   /* The reader stopped before reaching the next marker, so   */
            /* walk forward and find it.                                */
            if (!Jpeg_TryScanForMarker(brIo, &iMarker, sReason))
            {   /* No marker and no more data: the file simply ends    */
                /* here, which is tolerated. What is decoded stands.   */
                break;
            }
        }

        /* The marker in hand starts the walk to the next scan. */
        bFoundScan = FALSE;

        while (!bFoundScan)
        {   /* One marker per iteration until the next scan starts,   */
            /* the file ends, or something is wrong.                  */
            if (iMarker == JPEG_MARKER_EOI)
            {   /* The frame is complete. */
                bDone = TRUE;
                break;
            }

            if (iMarker == JPEG_MARKER_SOS)
            {   /* The next scan. Parsing it also validates Ss, Se,            */
                /* Ah and Al against the progressive rules.  The header this   */
                /* loop parsed last is released first; schFirst stays the      */
                /* caller's.                                                   */
                if (schUse != schFirst)
                {   /* A header this loop parsed: this function's to release. */
                    JPEGS_Release(&schUse);
                }

                if (!Jpeg_TryParseSos(brIo, hdrIn, tsIo, &schUse, sReason))
                {   /* A malformed scan header. */
                    goto JPEG_TryDecodeProgressiveFrame_error_cleanup;
                }

                /* Ends this inner walk; the outer loop decodes it. */
                bFoundScan = TRUE;
                break;
            }

            if (JPEG_IsStartOfFrame(iMarker))
            {   /* A second frame header mid-file. */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: a second frame header (%s) appeared between progressive scans", JPEG_MarkerToText(iMarker, sMarkerText, (int)sizeof(sMarkerText)));
                goto JPEG_TryDecodeProgressiveFrame_error_cleanup;
            }

            if (!JPEG_IsRestart(iMarker))
            {   /* A table or metadata segment. THIS is where the new   */
                /* Huffman tables between scans are read.               */
                if (!Jpeg_TryProcessSegment(brIo, iMarker, hdrIn, arrQuantIo,
                                            arrHuffIo, tsIo, sReason))
                {   /* A malformed segment, refused, where stb's loop   */
                    /* keeps what it has and returns success.           */
                    goto JPEG_TryDecodeProgressiveFrame_error_cleanup;
                }
            }

            /* A stray restart marker between scans carries no          */
            /* payload and needs nothing but stepping over, which the   */
            /* branch above deliberately does not do for it.            */
            if (!JPEG_TryReadMarker(brIo, &iMarker, sReason))
            {   /* No marker next: the data ended with no EOI, or what   */
                /* follows is not a marker.  Both stop the walk here,    */
                /* tolerated, and what is decoded stands.                */
                bDone = TRUE;
                break;
            }
        }
    }

    if (iScans == 0)
    {   /* Defensive: the loop always runs once, so this cannot be      */
        /* reached today. Stated anyway because a zero-scan frame       */
        /* would silently produce a mid-grey image, and a future edit   */
        /* to the loop shape is exactly how that would happen.          */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the progressive frame carried no scans");
        goto JPEG_TryDecodeProgressiveFrame_error_cleanup;
    }

    for (i = 0; i < hdrIn->JPEGH_iComponentCount; i++)
    {   /* One component per iteration: its table must have been       */
        /* defined, or the frame is refused by name, not dequantised   */
        /* flat.                                                       */
        if (arrQuantIo[hdrIn->JPEGH_ppComponents[i]->JPEGC_iQuantTable] == 0)
        {   /* A table the file never defined. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: component %d needs quantisation table %d, which the file never defined", i, hdrIn->JPEGH_ppComponents[i]->JPEGC_iQuantTable);
            goto JPEG_TryDecodeProgressiveFrame_error_cleanup;
        }
    }

    /* Nothing can touch the coefficients again, so this is the   */
    /* moment the quantisation tables apply.                      */
    Jpeg_DequantizeProgressive(pgNew, hdrIn, arrQuantIo);

    /* The last header this loop parsed, finished with. */
    if (schUse != schFirst)
    {   /* A later header: released; schFirst stays the caller's on success   */
        /* as on failure.                                                     */
        JPEGS_Release(&schUse);
    }

    /* Every scan reached before tolerated termination is folded into the stores. */
    return(TRUE);

JPEG_TryDecodeProgressiveFrame_error_cleanup:
    /* A refusal abandons the frame, but not schFirst. */
    if (schUse != schFirst)
    {   /* A header this loop parsed, or the null a refused parse left:   */
        /* released (a null releases nothing).                            */
        JPEGS_Release(&schUse);
    }

    /* The state is this function's own record on the stack and owns        */
    /* nothing; the stores, whatever they hold now, are the caller's to     */
    /* release.  So it is only cleared, by its Init -- all JPEGPG_Release   */
    /* would do to it.  Release is not called: inlined here, its free of    */
    /* a record it made itself sits on a path the compiler cannot prove     */
    /* dead for a stack record, and the armv7 cross compiler refuses that   */
    /* free (-Wfree-nonheap-object) though it never runs.                   */
    JPEGPG_Init(&pgFrame);

    /* Refused: schFirst and the stores stay the caller's, sReason says   */
    /* why, and there is no picture.                                      */
    return(FALSE);
}

/*-----------------------------------------------------------------------------*/
/* THE INVERSE DCT AND ITS CONSTANTS                                           */
/*                                                                             */
/* Transcoded from stbi__idct_block and its STBI__IDCT_1D macro,               */
/* which stb in turn derived from the Independent JPEG Group's                 */
/* jidctint.c "slow" integer IDCT -- the accurate one, not the fast            */
/* approximation.                                                              */
/*                                                                             */
/* THE COEFFICIENTS ARE CONSTANT DATA, each the integer stb's macro gives.     */
/* stb writes them as stbi__f2f(0.5411961f) and friends: scale a real number   */
/* by 4096, add a half, truncate.  THE TRUNCATION IS TOWARD ZERO ON BOTH       */
/* SIDES, which matters because several coefficients are negative: adding 0.5  */
/* before truncating is not nearest rounding for a negative input, so          */
/* f2f(-1.847759065) is -7567, not -7568.  The twelve integers (their          */
/* definitions, each beside its decimal) were generated once outside the       */
/* program by that very formula, not transcribed by hand -- a single wrong     */
/* constant would give an image that is almost right, slightly soft or faintly */
/* ringing, the hardest kind of error to see.                                  */
/*-----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* Jpeg_Clamp:                                                                */
/*                                                                            */
/* Saturates an int into a byte, which is what turns a mathematically         */
/* correct but out-of-range IDCT result into a displayable sample.            */
/*                                                                            */
/* OUT OF RANGE IS NORMAL, not a sign of damage: the IDCT of a real           */
/* block routinely overshoots slightly at a sharp edge, which is              */
/* ringing, and the format expects the decoder to clip it.  Treating          */
/* an overshoot as corruption would reject ordinary photographs.              */
/*                                                                            */
/* Arguments:                                                                 */
/*     iValue  : The IDCT output, already level-shifted.                      */
/*                                                                            */
/* Returns:                                                                   */
/*     uint8_t : iValue clipped to 0 to 255.                                  */
/*----------------------------------------------------------------------------*/
static uint8_t Jpeg_Clamp(int iValue)
{
    if (iValue < 0)
    {   /* Undershoot, which a dark edge produces. */
        return(0);
    }

    if (iValue > 255)
    {   /* Overshoot, which a bright edge produces. */
        return(255);
    }

    /* Already in range, which is the overwhelmingly common case. */
    return((uint8_t)iValue);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_Idct1D:                                                               */
/*                                                                            */
/* One dimension of the inverse DCT over eight samples, leaving its           */
/* results in the eight outputs the caller then combines.                     */
/*                                                                            */
/* WHY THIS IS A FUNCTION WITH SIXTEEN PARAMETERS rather than                 */
/* something tidier.  In the source it is a MACRO, textually pasted           */
/* into both passes, and it deliberately leaves eight named                   */
/* intermediates in the caller's scope because the two passes combine         */
/* them DIFFERENTLY -- the first pass shifts by 10 and stores, the            */
/* second adds the level shift, shifts by 17 and clamps.  A function keeps    */
/* the arithmetic in ONE place, which is what matters: a discrepancy between  */
/* two copies of a thirty-line butterfly would be nearly impossible to spot   */
/* and would show up only as a subtly wrong image.                            */
/*                                                                            */
/* THE OUTPUTS ARE NOT SAMPLES.  piEven0 to piEven3 and piOdd0 to piOdd3      */
/* are the butterfly's halves; a sample is a sum or difference of one         */
/* from each, which is why the caller does the combining.                     */
/*                                                                            */
/* Arguments:                                                                 */
/*     iIn0    : First natural-order input.                                   */
/*     iIn1    : Second natural-order input.                                  */
/*     iIn2    : Third natural-order input.                                   */
/*     iIn3    : Fourth natural-order input.                                  */
/*     iIn4    : Fifth natural-order input.                                   */
/*     iIn5    : Sixth natural-order input.                                   */
/*     iIn6    : Seventh natural-order input.                                 */
/*     iIn7    : Eighth natural-order input.                                  */
/*     piEven0 : Receives even-part result zero.                              */
/*     piEven1 : Receives even-part result one.                               */
/*     piEven2 : Receives even-part result two.                               */
/*     piEven3 : Receives even-part result three.                             */
/*     piOdd0  : Receives odd-part result zero.                               */
/*     piOdd1  : Receives odd-part result one.                                */
/*     piOdd2  : Receives odd-part result two.                                */
/*     piOdd3  : Receives odd-part result three.                              */
/*                                                                            */
/* Returns:                                                                   */
/*     void    : Results are in the eight out parameters.                     */
/*----------------------------------------------------------------------------*/
static void Jpeg_Idct1D(int iIn0, int iIn1, int iIn2, int iIn3, int iIn4, int iIn5, int iIn6,
    int iIn7, int *piEven0, int *piEven1, int *piEven2, int *piEven3, int *piOdd0, int *piOdd1,
    int *piOdd2, int *piOdd3)
{
    int iTerm1;
    int iTerm2;
    int iTerm3;
    int iTerm4;
    int iTerm5;

    /* THE EVEN PART, from coefficients 2 and 6. One multiply is             */
    /* shared between the two outputs, which is the whole reason this        */
    /* form is faster than the definition.  piOdd0 to piOdd3 serve here      */
    /* only as this part's scratch; the odd part below reassigns all         */
    /* four before they mean what their names say.  The arithmetic is done   */
    /* in uint32_t and turned back by Jpeg_Signed32, so an overflow wraps    */
    /* in two's complement rather than being undefined.                      */
    iTerm2 = iIn2;
    iTerm3 = iIn6;
    iTerm1 = Jpeg_Signed32(((uint32_t)iTerm2 + (uint32_t)iTerm3) * (uint32_t)JPEG_IDCT_C_0_541196);
    (*piOdd2)  = Jpeg_Signed32((uint32_t)iTerm1 + ((uint32_t)iTerm3 * (uint32_t)JPEG_IDCT_C_N1_847759));
    (*piOdd3)  = Jpeg_Signed32((uint32_t)iTerm1 + ((uint32_t)iTerm2 * (uint32_t)JPEG_IDCT_C_0_765367));

    /* Coefficients 0 and 4 need no multiply at all -- their weights   */
    /* are 1, so they are only scaled up to match the others.          */
    iTerm2 = iIn0;
    iTerm3 = iIn4;
    (*piOdd0)  = Jpeg_Signed32(((uint32_t)iTerm2 + (uint32_t)iTerm3) << (uint32_t)JPEG_IDCT_SCALE_BITS);
    (*piOdd1)  = Jpeg_Signed32(((uint32_t)iTerm2 - (uint32_t)iTerm3) << (uint32_t)JPEG_IDCT_SCALE_BITS);

    /* The even part's four results, from those two pairs. */
    (*piEven0) = Jpeg_Signed32((uint32_t)(*piOdd0) + (uint32_t)(*piOdd3));
    (*piEven3) = Jpeg_Signed32((uint32_t)(*piOdd0) - (uint32_t)(*piOdd3));
    (*piEven1) = Jpeg_Signed32((uint32_t)(*piOdd1) + (uint32_t)(*piOdd2));
    (*piEven2) = Jpeg_Signed32((uint32_t)(*piOdd1) - (uint32_t)(*piOdd2));

    /* THE ODD PART, from coefficients 1, 3, 5 and 7. */
    (*piOdd0) = iIn7;
    (*piOdd1) = iIn5;
    (*piOdd2) = iIn3;
    (*piOdd3) = iIn1;

    /* The pair sums, and the one multiply all four outputs share. */
    iTerm3 = Jpeg_Signed32((uint32_t)(*piOdd0) + (uint32_t)(*piOdd2));
    iTerm4 = Jpeg_Signed32((uint32_t)(*piOdd1) + (uint32_t)(*piOdd3));
    iTerm1 = Jpeg_Signed32((uint32_t)(*piOdd0) + (uint32_t)(*piOdd3));
    iTerm2 = Jpeg_Signed32((uint32_t)(*piOdd1) + (uint32_t)(*piOdd2));
    iTerm5 = Jpeg_Signed32(((uint32_t)iTerm3 + (uint32_t)iTerm4) * (uint32_t)JPEG_IDCT_C_1_175876);

    /* Each input's own multiplier. */
    (*piOdd0) = Jpeg_Signed32((uint32_t)(*piOdd0) * (uint32_t)JPEG_IDCT_C_0_298631);
    (*piOdd1) = Jpeg_Signed32((uint32_t)(*piOdd1) * (uint32_t)JPEG_IDCT_C_2_053120);
    (*piOdd2) = Jpeg_Signed32((uint32_t)(*piOdd2) * (uint32_t)JPEG_IDCT_C_3_072711);
    (*piOdd3) = Jpeg_Signed32((uint32_t)(*piOdd3) * (uint32_t)JPEG_IDCT_C_1_501321);

    /* Each pair's multiplier, the shared term in the first two. */
    iTerm1 = Jpeg_Signed32((uint32_t)iTerm5 + ((uint32_t)iTerm1 * (uint32_t)JPEG_IDCT_C_N0_899976));
    iTerm2 = Jpeg_Signed32((uint32_t)iTerm5 + ((uint32_t)iTerm2 * (uint32_t)JPEG_IDCT_C_N2_562915));
    iTerm3 = Jpeg_Signed32((uint32_t)iTerm3 * (uint32_t)JPEG_IDCT_C_N1_961571);
    iTerm4 = Jpeg_Signed32((uint32_t)iTerm4 * (uint32_t)JPEG_IDCT_C_N0_390181);

    /* The four odd outputs, each the sum of its three terms. */
    (*piOdd3) = Jpeg_Signed32((uint32_t)(*piOdd3) + (uint32_t)iTerm1 + (uint32_t)iTerm4);
    (*piOdd2) = Jpeg_Signed32((uint32_t)(*piOdd2) + (uint32_t)iTerm2 + (uint32_t)iTerm3);
    (*piOdd1) = Jpeg_Signed32((uint32_t)(*piOdd1) + (uint32_t)iTerm2 + (uint32_t)iTerm4);
    (*piOdd0) = Jpeg_Signed32((uint32_t)(*piOdd0) + (uint32_t)iTerm1 + (uint32_t)iTerm3);
}

/*----------------------------------------------------------------------------*/
/* JPEG_IdctBlock:                                                            */
/*                                                                            */
/* Turns one 8x8 block of dequantised coefficients into 64 samples,           */
/* level-shifted and clamped, written into a caller's plane.                  */
/*                                                                            */
/* TWO PASSES, COLUMNS THEN ROWS, because a 2-D DCT is separable --           */
/* eight one-dimensional transforms down, then eight across, is the           */
/* same answer as the two-dimensional definition and costs vastly             */
/* less.  The intermediate keeps TWO EXTRA BITS of precision (the             */
/* first pass shifts by 10 rather than 12) so the rounding of the             */
/* first pass does not accumulate visibly into the second.                    */
/*                                                                            */
/* THE ALL-ZERO COLUMN SHORTCUT IS NOT AN OPTIMISATION ONLY.  When            */
/* every AC coefficient in a column is zero the transform of that             */
/* column is a constant, and computing it directly as d[0] * 4 avoids         */
/* the butterfly's multiplies AND is exactly what the general path            */
/* gives: (d[0] << 12) + 512, shifted right by 10, is d[0] * 4.               */
/*                                                                            */
/* THE LEVEL SHIFT AND THE ROUNDING RIDE ALONG WITH THE SECOND PASS.          */
/* JPEG codes samples centred on zero, so 128 has to be added back;           */
/* adding it BEFORE the final shift, pre-scaled by 1 << 17, costs             */
/* nothing, and the 65536 beside it is the half-bit that turns a              */
/* truncating shift into a rounding one.                                      */
/*                                                                            */
/* NOTHING IN THIS LIBRARY CALLS THIS: the decoder calls Jpeg_IdctBlockAt     */
/* directly.  It is public so a caller can drive the transform with           */
/* arbitrary coefficients, which a whole-file path cannot reach.              */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufBlockIn : 64 dequantised coefficients in NATURAL order; a null     */
/*                   pointer or fewer than 64 is refused.                     */
/*     mbufPlaneIo : Destination plane, one byte per sample.                  */
/*     iOffset     : Index in mbufPlaneIo of this block's top-left.           */
/*     iStride     : Samples per plane row.                                   */
/*                                                                            */
/* Returns:                                                                   */
/*     int         : TRUE when 64 samples are written; FALSE when a buffer    */
/*                   or the block's span in the plane does not hold it.       */
/*----------------------------------------------------------------------------*/
int JPEG_IdctBlock(IMG_strctShorts mbufBlockIn, IMG_strctBytes mbufPlaneIo, int iOffset, int iStride)
{
    int16_t *pBlockIn;
    int      iBlockInLength;
    uint8_t *pPlaneIo;
    int      iPlaneIoLength;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pBlockIn       = mbufBlockIn.IMGSH_pData;
    iBlockInLength = mbufBlockIn.IMGSH_iCount;
    pPlaneIo       = mbufPlaneIo.IMGBY_pData;
    iPlaneIoLength = mbufPlaneIo.IMGBY_iCount;

    /* THE ENTRY CHECK FOR AN OUTSIDE CALLER's BUFFERS: both end rows bound   */
    /* every referenced index, even for overlapping or reverse rows.  The     */
    /* decoder itself calls Jpeg_IdctBlockAt directly, its plane checked      */
    /* once, so this test runs only for a caller from outside.                */
    if (pBlockIn == 0 || iBlockInLength < JPEG_BLOCK_SAMPLES ||
        pPlaneIo == 0 || iOffset < 0 ||
        ((int64_t)iOffset + 7) >= iPlaneIoLength ||
        ((int64_t)iOffset + (7 * (int64_t)iStride)) < 0 ||
        ((int64_t)iOffset + (7 * (int64_t)iStride) + 7) >= iPlaneIoLength)
    {   /* A buffer or span that does not hold the block: refused. */
        return(FALSE);
    }

    /* Checked: the transform itself. */
    Jpeg_IdctBlockAt(pBlockIn, pPlaneIo, iOffset, iStride);

    /* The 64 samples are written. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_IdctBlockAt:                                                          */
/*                                                                            */
/* The inverse DCT of one block into the plane, with NO bounds test: the      */
/* transform JPEG_IdctBlock runs once its entry check has passed, and the     */
/* decoder's plane builder runs directly once it has checked its whole plane  */
/* (THE INVERSE DCT AND ITS CONSTANTS, above, and JPEG_IdctBlock's header     */
/* describe the arithmetic).  A caller hands it a block of 64 coefficients    */
/* and a plane span whose eight rows of eight samples at iOffset are inside   */
/* the plane.                                                                 */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrBlockIn : 64 dequantised coefficients in NATURAL order.             */
/*     arrPlaneIo : the destination plane, one byte per sample.               */
/*     iOffset    : the index in arrPlaneIo of the block's top-left.          */
/*     iStride    : samples per plane row.                                    */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the 64 samples are written.                                     */
/*----------------------------------------------------------------------------*/
static void Jpeg_IdctBlockAt(const int16_t arrBlockIn[], uint8_t arrPlaneIo[], int iOffset,
    int iStride)
{
    int   aiWork[JPEG_BLOCK_SAMPLES];
    int   iDcTerm;
    int   iRowBase;
    int   iEven0;
    int   iEven1;
    int   iEven2;
    int   iEven3;
    int   iOdd0;
    int   iOdd1;
    int   iOdd2;
    int   iOdd3;
    int   i;

    /* The first pass's output, wider than a short for its two extra bits. */
    memset(aiWork, 0, sizeof(aiWork));

    for (i = 0; i < 8; i++)
    {   /* One COLUMN per iteration; the stride through the block is   */
        /* eight because the block is stored row-major.                */
        if (arrBlockIn[i + 8] == 0 && arrBlockIn[i + 16] == 0 &&
            arrBlockIn[i + 24] == 0 && arrBlockIn[i + 32] == 0 &&
            arrBlockIn[i + 40] == 0 && arrBlockIn[i + 48] == 0 &&
            arrBlockIn[i + 56] == 0)
        {   /* Every AC in this column is zero, so the column        */
            /* transforms to a constant. Times four because the      */
            /* general path would leave the same two extra bits of   */
            /* precision the next pass expects.                      */
            iDcTerm = arrBlockIn[i] * 4;

            /* The same value down all eight rows of the column. */
            aiWork[i]      = iDcTerm;
            aiWork[i + 8]  = iDcTerm;
            aiWork[i + 16] = iDcTerm;
            aiWork[i + 24] = iDcTerm;
            aiWork[i + 32] = iDcTerm;
            aiWork[i + 40] = iDcTerm;
            aiWork[i + 48] = iDcTerm;
            aiWork[i + 56] = iDcTerm;
        }
        else
        {   /* A column with real content, so the full butterfly. */
            Jpeg_Idct1D((int)arrBlockIn[i], (int)arrBlockIn[i + 8],
                        (int)arrBlockIn[i + 16], (int)arrBlockIn[i + 24],
                        (int)arrBlockIn[i + 32], (int)arrBlockIn[i + 40],
                        (int)arrBlockIn[i + 48], (int)arrBlockIn[i + 56],
                        &iEven0, &iEven1, &iEven2, &iEven3,
                        &iOdd0, &iOdd1, &iOdd2, &iOdd3);

            /* Round rather than truncate, keeping two extra bits. */
            iEven0 = Jpeg_Signed32((uint32_t)iEven0 + 512);
            iEven1 = Jpeg_Signed32((uint32_t)iEven1 + 512);
            iEven2 = Jpeg_Signed32((uint32_t)iEven2 + 512);
            iEven3 = Jpeg_Signed32((uint32_t)iEven3 + 512);

            /* Sum and difference of a pair give a mirrored row pair. */
            aiWork[i]      = Jpeg_ArithmeticShift32(Jpeg_Signed32((uint32_t)iEven0 + (uint32_t)iOdd3), JPEG_IDCT_PASS1_BITS);
            aiWork[i + 56] = Jpeg_ArithmeticShift32(Jpeg_Signed32((uint32_t)iEven0 - (uint32_t)iOdd3), JPEG_IDCT_PASS1_BITS);
            aiWork[i + 8]  = Jpeg_ArithmeticShift32(Jpeg_Signed32((uint32_t)iEven1 + (uint32_t)iOdd2), JPEG_IDCT_PASS1_BITS);
            aiWork[i + 48] = Jpeg_ArithmeticShift32(Jpeg_Signed32((uint32_t)iEven1 - (uint32_t)iOdd2), JPEG_IDCT_PASS1_BITS);
            aiWork[i + 16] = Jpeg_ArithmeticShift32(Jpeg_Signed32((uint32_t)iEven2 + (uint32_t)iOdd1), JPEG_IDCT_PASS1_BITS);
            aiWork[i + 40] = Jpeg_ArithmeticShift32(Jpeg_Signed32((uint32_t)iEven2 - (uint32_t)iOdd1), JPEG_IDCT_PASS1_BITS);
            aiWork[i + 24] = Jpeg_ArithmeticShift32(Jpeg_Signed32((uint32_t)iEven3 + (uint32_t)iOdd0), JPEG_IDCT_PASS1_BITS);
            aiWork[i + 32] = Jpeg_ArithmeticShift32(Jpeg_Signed32((uint32_t)iEven3 - (uint32_t)iOdd0), JPEG_IDCT_PASS1_BITS);
        }
    }

    for (i = 0; i < 8; i++)
    {   /* One ROW per iteration. No all-zero shortcut here: the       */
        /* first pass spread each column's content across every row,   */
        /* so a row of zeroes is no longer likely.                     */
        iRowBase = i * 8;

        Jpeg_Idct1D(aiWork[iRowBase], aiWork[iRowBase + 1],
                    aiWork[iRowBase + 2], aiWork[iRowBase + 3],
                    aiWork[iRowBase + 4], aiWork[iRowBase + 5],
                    aiWork[iRowBase + 6], aiWork[iRowBase + 7],
                    &iEven0, &iEven1, &iEven2, &iEven3,
                    &iOdd0, &iOdd1, &iOdd2, &iOdd3);

        /* The half-bit for rounding, plus the level shift pre-scaled   */
        /* so it survives the shift below.                              */
        iEven0 = Jpeg_Signed32((uint32_t)iEven0 + 65536 + ((uint32_t)JPEG_LEVEL_SHIFT << (uint32_t)JPEG_IDCT_PASS2_BITS));
        iEven1 = Jpeg_Signed32((uint32_t)iEven1 + 65536 + ((uint32_t)JPEG_LEVEL_SHIFT << (uint32_t)JPEG_IDCT_PASS2_BITS));
        iEven2 = Jpeg_Signed32((uint32_t)iEven2 + 65536 + ((uint32_t)JPEG_LEVEL_SHIFT << (uint32_t)JPEG_IDCT_PASS2_BITS));
        iEven3 = Jpeg_Signed32((uint32_t)iEven3 + 65536 + ((uint32_t)JPEG_LEVEL_SHIFT << (uint32_t)JPEG_IDCT_PASS2_BITS));

        /* Sum and difference of a pair give a mirrored column pair,      */
        /* clamped because an IDCT result may overshoot the byte range.   */
        arrPlaneIo[iOffset + (i * iStride)]     = Jpeg_Clamp(Jpeg_ArithmeticShift32(Jpeg_Signed32((uint32_t)iEven0 + (uint32_t)iOdd3), JPEG_IDCT_PASS2_BITS));
        arrPlaneIo[iOffset + (i * iStride) + 7] = Jpeg_Clamp(Jpeg_ArithmeticShift32(Jpeg_Signed32((uint32_t)iEven0 - (uint32_t)iOdd3), JPEG_IDCT_PASS2_BITS));
        arrPlaneIo[iOffset + (i * iStride) + 1] = Jpeg_Clamp(Jpeg_ArithmeticShift32(Jpeg_Signed32((uint32_t)iEven1 + (uint32_t)iOdd2), JPEG_IDCT_PASS2_BITS));
        arrPlaneIo[iOffset + (i * iStride) + 6] = Jpeg_Clamp(Jpeg_ArithmeticShift32(Jpeg_Signed32((uint32_t)iEven1 - (uint32_t)iOdd2), JPEG_IDCT_PASS2_BITS));
        arrPlaneIo[iOffset + (i * iStride) + 2] = Jpeg_Clamp(Jpeg_ArithmeticShift32(Jpeg_Signed32((uint32_t)iEven2 + (uint32_t)iOdd1), JPEG_IDCT_PASS2_BITS));
        arrPlaneIo[iOffset + (i * iStride) + 5] = Jpeg_Clamp(Jpeg_ArithmeticShift32(Jpeg_Signed32((uint32_t)iEven2 - (uint32_t)iOdd1), JPEG_IDCT_PASS2_BITS));
        arrPlaneIo[iOffset + (i * iStride) + 3] = Jpeg_Clamp(Jpeg_ArithmeticShift32(Jpeg_Signed32((uint32_t)iEven3 + (uint32_t)iOdd0), JPEG_IDCT_PASS2_BITS));
        arrPlaneIo[iOffset + (i * iStride) + 4] = Jpeg_Clamp(Jpeg_ArithmeticShift32(Jpeg_Signed32((uint32_t)iEven3 - (uint32_t)iOdd0), JPEG_IDCT_PASS2_BITS));
    }

    /* Both passes are complete and every transformed sample has been clamped. */
}

/*----------------------------------------------------------------------------*/
/* THE CHROMA RESAMPLERS                                                      */
/*                                                                            */
/* A subsampled JPEG stores its chroma planes SMALLER than its luma           */
/* plane, and these five functions put them back to full size, one            */
/* row at a time.  Which one a component uses follows from its                */
/* sampling factors against the frame's maxima: hs = h_max / h and            */
/* vs = v_max / v, so 4:2:0 chroma is hs 2 and vs 2, 4:2:2 chroma is          */
/* hs 2 and vs 1, and anything already full size is hs 1 and vs 1.            */
/*                                                                            */
/* THEY ARE NOT DUPLICATION.  The obvious implementation of "make             */
/* this row twice as wide" is to emit every sample twice, and it is WRONG FOR */
/* THE FILTER CHOSEN HERE: the 2x filters interpolate, weighting the nearer   */
/* source sample three to one against its neighbour, and they treat the       */
/* first and last sample of a row as special cases with no neighbour on one   */
/* side.  Plain duplication is correct at every interior sample of a          */
/* FLAT region and wrong only on gradients and at edges -- which is           */
/* to say, wrong exactly where a tolerance-based image comparison is          */
/* least likely to notice.                                                    */
/*                                                                            */
/* ALL FIVE SHARE ONE SIGNATURE so a caller can choose between them           */
/* on the component's factors without special-casing the call.  stb           */
/* uses a function pointer for that; this library uses a switch on an         */
/* identifier instead, because an explicit dispatch keeps every name          */
/* greppable where a runtime-resolved one does not.                           */
/*                                                                            */
/* THE RETURN VALUE IS THE BUFFER THAT HOLDS THE RESULT, and it is            */
/* not always mbufOutIo.  JPEG_ResampleRow1 has nothing to do and             */
/* hands back the INPUT buffer untouched, exactly as the source does.         */
/* That is not a micro-optimisation to be tidied away: in a 4:2:0             */
/* image the LUMA plane -- the largest of the three -- uses that              */
/* resampler on every row, so copying instead would add a full-frame          */
/* memory copy per image for no benefit whatsoever.  Callers must             */
/* use the returned pointer and offset rather than assuming mbufOutIo.        */
/*                                                                            */
/* Transcoded from resample_row_1, stbi__resample_row_v_2,                    */
/* stbi__resample_row_h_2, stbi__resample_row_hv_2 and                        */
/* stbi__resample_row_generic.  stb's SIMD variant of hv_2 is not             */
/* transcoded.                                                                */
/*----------------------------------------------------------------------------*/

/*------------------------------------------------------------------------------*/
/* JPEG_ResampleRow1:                                                           */
/*                                                                              */
/* The no-op resampler, for a component already at full resolution.             */
/*                                                                              */
/* Returns the INPUT buffer rather than writing anything -- see the             */
/* note above for why that is deliberate and must not be "fixed".               */
/*                                                                              */
/* Arguments:                                                                   */
/*     mbufOutIo      : Ignored; present so all five share a shape.             */
/*     iOutOffset     : Ignored.                                                */
/*     mbufNear       : The row itself.                                         */
/*     iNearOffset    : Where that row starts.                                  */
/*     mbufFar        : Ignored; there is nothing to interpolate with.          */
/*     iFarOffset     : Ignored.                                                */
/*     iWidth         : Ignored.                                                */
/*     iStep          : Ignored.                                                */
/*     piResultOffset : Receives iNearOffset.                                   */
/*                                                                              */
/* Returns:                                                                     */
/*     const uint8_t * : pNear, unchanged, or null when piResultOffset is null. */
/*------------------------------------------------------------------------------*/
const uint8_t * JPEG_ResampleRow1(IMG_strctBytes mbufOutIo, int iOutOffset,
    IMG_strctBytes mbufNear, int iNearOffset, IMG_strctBytes mbufFar, int iFarOffset, int iWidth, int iStep, int *piResultOffset)
{
    uint8_t                  *pOutIo;
    int                       iOutIoLength;
    uint8_t                  *pNear;
    int                       iNearLength;
    uint8_t                  *pFar;
    int                       iFarLength;
    volatile int              iUnused;
    const uint8_t * volatile  pUnused;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pOutIo       = mbufOutIo.IMGBY_pData;
    iOutIoLength = mbufOutIo.IMGBY_iCount;
    pNear        = mbufNear.IMGBY_pData;
    iNearLength  = mbufNear.IMGBY_iCount;
    pFar         = mbufFar.IMGBY_pData;
    iFarLength   = mbufFar.IMGBY_iCount;

    /* Unused arguments belong to the common signature and do not affect this row. */
    iUnused = iOutIoLength;
    iUnused = iOutOffset;
    iUnused = iNearLength;
    iUnused = iFarLength;
    iUnused = iFarOffset;
    iUnused = iWidth;
    iUnused = iStep;
    iUnused = iUnused;
    pUnused = pOutIo;
    pUnused = pFar;
    pUnused = pUnused;

    if (piResultOffset == 0)
    {   /* No place for the offset: no row can be handed back, so null. */
        return(0);
    }

    /* The row starts where the input row does: the input is handed back. */
    (*piResultOffset) = iNearOffset;

    /* Nothing to resample: the caller already has the row it wants. */
    return(pNear);
}

/*----------------------------------------------------------------------------*/
/* JPEG_ResampleRowV2:                                                        */
/*                                                                            */
/* Doubles a component VERTICALLY: one output row interpolated                */
/* between the nearer source row and the one beyond it.                       */
/*                                                                            */
/* THE 3:1 WEIGHTING IS THE INTERPOLATION.  An output row sits one            */
/* quarter of the way between two source rows, not halfway, because           */
/* doubling produces TWO output rows per source row and each is               */
/* nearer to one source than the other.  The caller supplies whichever        */
/* neighbour is correct for the row being produced, which is why              */
/* this function does not know or care which of the two it is making.         */
/*                                                                            */
/* The +2 before the shift is rounding: it turns a truncating divide          */
/* by four into a rounding one.                                               */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufOutIo      : Receives iWidth samples.                              */
/*     iOutOffset     : Where to write them.                                  */
/*     mbufNear       : The nearer source row.                                */
/*     iNearOffset    : Where it starts.                                      */
/*     mbufFar        : The further source row.                               */
/*     iFarOffset     : Where it starts.                                      */
/*     iWidth         : Samples in a source row; below one is refused.        */
/*     iStep          : Ignored; vertical doubling does not widen.            */
/*     piResultOffset : Receives iOutOffset.                                  */
/*                                                                            */
/* Returns:                                                                   */
/*     const uint8_t * : pOutIo on success; null when piResultOffset is null  */
/*                       or a row does not hold iWidth samples.               */
/*----------------------------------------------------------------------------*/
const uint8_t * JPEG_ResampleRowV2(IMG_strctBytes mbufOutIo, int iOutOffset,
    IMG_strctBytes mbufNear, int iNearOffset, IMG_strctBytes mbufFar, int iFarOffset, int iWidth, int iStep, int *piResultOffset)
{
    uint8_t     *pOutIo;
    int          iOutIoLength;
    uint8_t     *pNear;
    int          iNearLength;
    uint8_t     *pFar;
    int          iFarLength;
    volatile int iUnused;
    int          i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pOutIo       = mbufOutIo.IMGBY_pData;
    iOutIoLength = mbufOutIo.IMGBY_iCount;
    pNear        = mbufNear.IMGBY_pData;
    iNearLength  = mbufNear.IMGBY_iCount;
    pFar         = mbufFar.IMGBY_pData;
    iFarLength   = mbufFar.IMGBY_iCount;

    /* Unused arguments belong to the common signature and do not affect this row. */
    iUnused = iStep;
    iUnused = iUnused;

    if (piResultOffset == 0 || pNear == 0 || iWidth < 1 ||
        iNearOffset < 0 || ((int64_t)iNearOffset + iWidth) > iNearLength ||
        iOutOffset < 0 || iOutIoLength < 0 || iFarOffset < 0 || iFarLength < 0)
    {   /* No offset place, no near row or one short of iWidth samples, a    */
        /* width below one, or a negative offset or length: refused, null.   */
        return(0);
    }

    if (pFar == 0 || ((int64_t)iFarOffset + iWidth) > iFarLength)
    {   /* Vertical interpolation reads the complete second row as well. */
        return(0);
    }

    if (pOutIo == 0 || ((int64_t)iOutOffset + (int64_t)iWidth) > iOutIoLength)
    {   /* The full expanded row must fit before any output sample is written. */
        return(0);
    }

    for (i = 0; i < iWidth; i++)
    {   /* Three parts the near row, one part the far one. */
        pOutIo[iOutOffset + i] =
            (uint8_t)(((3 * (int)pNear[iNearOffset + i]) +
                    (int)pFar[iFarOffset + i] + 2) >> 2);
    }

    /* The result starts where the caller asked it written. */
    (*piResultOffset) = iOutOffset;

    /* One row, same width, interpolated between two source rows. */
    return(pOutIo);
}

/*----------------------------------------------------------------------------*/
/* JPEG_ResampleRowH2:                                                        */
/*                                                                            */
/* Doubles a row HORIZONTALLY, producing 2 * iWidth samples.                  */
/*                                                                            */
/* THE TWO END SAMPLES ARE COPIED, NOT INTERPOLATED, and that is the          */
/* detail most easily got wrong.  The first output sample has no              */
/* source sample to its left and the last has none to its right, so           */
/* each simply takes the value it sits on.  Interpolating them                */
/* against a phantom neighbour -- or against the wrong one -- can             */
/* change the edge samples and put a visible seam down an image edge.         */
/*                                                                            */
/* A ONE-SAMPLE ROW IS ITS OWN CASE.  There is no neighbour in either         */
/* direction, so both outputs are the input.  Not a theoretical               */
/* corner: a chroma plane of a very narrow image really is one sample         */
/* wide, and the general loop below would read past the row's end.            */
/*                                                                            */
/* THIS FUNCTION CARRIES THE FILE HEADER'S FIRST TWO DEVIATIONS, each         */
/* taken from libjpeg-turbo 3.1.4's h2v1_fancy_upsample.  FIRST, stb          */
/* swaps the two operands of the LAST interpolated output, weighting          */
/* the farther sample by three where every other output weights the           */
/* nearer one. This implementation uses the nearer-sample rule. SECOND, the   */
/* interior's rounding bias alternates +1 / +2 by output parity,              */
/* which is libjpeg's ordered dither and came out closer to GDI+              */
/* than stb's uniform +2 (as found).  Do not restore either.                  */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufOutIo      : Receives 2 * iWidth samples.                          */
/*     iOutOffset     : Where to write them.                                  */
/*     mbufNear       : The source row.                                       */
/*     iNearOffset    : Where it starts.                                      */
/*     mbufFar        : Ignored; horizontal doubling uses one row.            */
/*     iFarOffset     : Ignored.                                              */
/*     iWidth         : Samples in the source row, at least 1.                */
/*     iStep          : Ignored.                                              */
/*     piResultOffset : Receives iOutOffset.                                  */
/*                                                                            */
/* Returns:                                                                   */
/*     const uint8_t * : pOutIo on success; null when piResultOffset is null, */
/*                       iWidth is below one or a row does not hold its       */
/*                       samples.                                             */
/*----------------------------------------------------------------------------*/
const uint8_t * JPEG_ResampleRowH2(IMG_strctBytes mbufOutIo, int iOutOffset,
    IMG_strctBytes mbufNear, int iNearOffset, IMG_strctBytes mbufFar, int iFarOffset, int iWidth, int iStep, int *piResultOffset)
{
    uint8_t                  *pOutIo;
    int                       iOutIoLength;
    uint8_t                  *pNear;
    int                       iNearLength;
    uint8_t                  *pFar;
    int                       iFarLength;
    volatile int              iUnused;
    const uint8_t * volatile  pUnused;
    int                       iBlend;
    int                       i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pOutIo       = mbufOutIo.IMGBY_pData;
    iOutIoLength = mbufOutIo.IMGBY_iCount;
    pNear        = mbufNear.IMGBY_pData;
    iNearLength  = mbufNear.IMGBY_iCount;
    pFar         = mbufFar.IMGBY_pData;
    iFarLength   = mbufFar.IMGBY_iCount;

    /* Unused arguments belong to the common signature and do not affect this row. */
    iUnused = iFarLength;
    iUnused = iFarOffset;
    iUnused = iStep;
    iUnused = iUnused;
    pUnused = pFar;
    pUnused = pUnused;

    if (piResultOffset == 0 || pNear == 0 || iWidth < 1 ||
        iNearOffset < 0 || ((int64_t)iNearOffset + iWidth) > iNearLength ||
        iOutOffset < 0 || iOutIoLength < 0)
    {   /* No offset place, no source row or one short of iWidth samples,   */
        /* a width below one, or a negative offset or length: refused,      */
        /* null.                                                            */
        return(0);
    }

    if (pOutIo == 0 || ((int64_t)iOutOffset + (2 * (int64_t)iWidth)) > iOutIoLength)
    {   /* The full expanded row must fit before any output sample is written. */
        return(0);
    }

    /* The result starts where the caller asked it written. */
    (*piResultOffset) = iOutOffset;

    if (iWidth == 1)
    {   /* One sample and no neighbour either side, so there is   */
        /* nothing to interpolate and both outputs take it.       */
        pOutIo[iOutOffset]     = pNear[iNearOffset];
        pOutIo[iOutOffset + 1] = pNear[iNearOffset];

        /* A two-sample row, both the same. */
        return(pOutIo);
    }

    /* The first output sample has no left neighbour: it is a copy. */
    pOutIo[iOutOffset] = pNear[iNearOffset];

    /* The second leans three to one toward the sample it sits on. */
    pOutIo[iOutOffset + 1] =
        (uint8_t)((((int)pNear[iNearOffset] * 3) +
                (int)pNear[iNearOffset + 1] + 2) >> 2);

    for (i = 1; i < (iWidth - 1); i++)
    {   /* Every interior sample produces two outputs, each leaning   */
        /* three to one toward it and one part toward the neighbour   */
        /* on that side.  The rounding bias is deliberately NOT       */
        /* hoisted with the triple: the two outputs round apart.      */
        iBlend = 3 * (int)pNear[iNearOffset + i];

        /* THE EVEN OUTPUT ROUNDS WITH +1 AND THE ODD ONE WITH +2.        */
        /* That asymmetry is libjpeg's ordered dither, not a typo.        */
        /* A sample landing exactly halfway rounds DOWN at an even        */
        /* output position and UP at an odd one, so a run of halfway      */
        /* cases alternates rather than drifting the whole row one        */
        /* way.  stb biases both by +2; deviation 2 in the file header    */
        /* carries the comparison against GDI+ behind libjpeg's scheme.   */
        pOutIo[iOutOffset + (i * 2)] =
            (uint8_t)((iBlend + (int)pNear[iNearOffset + i - 1] + 1) >> 2);
        pOutIo[iOutOffset + (i * 2) + 1] =
            (uint8_t)((iBlend + (int)pNear[iNearOffset + i + 1] + 2) >> 2);
    }

    /* THE LAST INTERPOLATED OUTPUT, AND A DELIBERATE DEVIATION FROM     */
    /* stb.  It leans three to one toward the sample it SITS ON --       */
    /* the last one -- mirroring what the first column does.  stb        */
    /* has these two operands the other way round, weighting the         */
    /* last-but-one sample, which flattens a steadily rising input at    */
    /* the row's end.  DEVIATION 1 in this file's header has the         */
    /* example and why this file takes it for a slip in stb rather       */
    /* than a different filter.  Its +1 is NOT a special case: this is   */
    /* an EVEN output position, so the ordered dither above gives it     */
    /* +1 exactly like every other even output.                          */
    pOutIo[iOutOffset + (i * 2)] =
        (uint8_t)((((int)pNear[iNearOffset + iWidth - 1] * 3) +
                (int)pNear[iNearOffset + iWidth - 2] + 1) >> 2);

    /* And the last has no right neighbour: another copy. */
    pOutIo[iOutOffset + (i * 2) + 1] = pNear[iNearOffset + iWidth - 1];

    /* Twice as many samples, interpolated except at the two ends. */
    return(pOutIo);
}

/*----------------------------------------------------------------------------*/
/* JPEG_ResampleRowHV2:                                                       */
/*                                                                            */
/* Doubles a row in BOTH directions at once: 2 * iWidth samples,              */
/* each interpolated vertically between two source rows and                   */
/* horizontally between two source columns.                                   */
/*                                                                            */
/* THIS IS THE 4:2:0 CASE.                                                    */
/*                                                                            */
/* IT IS NOT TWO PASSES.  Doing the vertical blend and then the               */
/* horizontal one would round twice and cost a temporary row; instead         */
/* each source column's vertical blend is computed ONCE, kept in              */
/* iThisColumn, carried into the next iteration as iPrevColumn, and           */
/* the two horizontal outputs are formed from that pair.  The divisor         */
/* is sixteen rather than four because the values being combined are          */
/* themselves already scaled by four -- 3*near + far, not                     */
/* (3*near + far)/4.                                                          */
/*                                                                            */
/* THE ENDS ARE VERTICAL-ONLY.  The first and last output samples             */
/* have no horizontal neighbour, so they take their column's vertical         */
/* blend directly, divided by four rather than sixteen.                       */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufOutIo      : Receives 2 * iWidth samples.                          */
/*     iOutOffset     : Where to write them.                                  */
/*     mbufNear       : The nearer source row.                                */
/*     iNearOffset    : Where it starts.                                      */
/*     mbufFar        : The further source row.                               */
/*     iFarOffset     : Where it starts.                                      */
/*     iWidth         : Samples in a source row, at least 1.                  */
/*     iStep          : Ignored.                                              */
/*     piResultOffset : Receives iOutOffset.                                  */
/*                                                                            */
/* Returns:                                                                   */
/*     const uint8_t * : pOutIo on success; null when piResultOffset is null, */
/*                       iWidth is below one or a row does not hold its       */
/*                       samples.                                             */
/*----------------------------------------------------------------------------*/
const uint8_t * JPEG_ResampleRowHV2(IMG_strctBytes mbufOutIo, int iOutOffset,
    IMG_strctBytes mbufNear, int iNearOffset, IMG_strctBytes mbufFar, int iFarOffset, int iWidth, int iStep, int *piResultOffset)
{
    uint8_t     *pOutIo;
    int          iOutIoLength;
    uint8_t     *pNear;
    int          iNearLength;
    uint8_t     *pFar;
    int          iFarLength;
    volatile int iUnused;
    int          iPrevColumn;
    int          iThisColumn;
    int          i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pOutIo       = mbufOutIo.IMGBY_pData;
    iOutIoLength = mbufOutIo.IMGBY_iCount;
    pNear        = mbufNear.IMGBY_pData;
    iNearLength  = mbufNear.IMGBY_iCount;
    pFar         = mbufFar.IMGBY_pData;
    iFarLength   = mbufFar.IMGBY_iCount;

    /* Unused arguments belong to the common signature and do not affect this row. */
    iUnused = iStep;
    iUnused = iUnused;

    if (piResultOffset == 0 || pNear == 0 || iWidth < 1 ||
        iNearOffset < 0 || ((int64_t)iNearOffset + iWidth) > iNearLength ||
        iOutOffset < 0 || iOutIoLength < 0 || iFarOffset < 0 || iFarLength < 0)
    {   /* No offset place, no near row or one short of iWidth samples, a    */
        /* width below one, or a negative offset or length: refused, null.   */
        return(0);
    }

    if (pFar == 0 || ((int64_t)iFarOffset + iWidth) > iFarLength)
    {   /* Vertical interpolation reads the complete second row as well. */
        return(0);
    }

    if (pOutIo == 0 || ((int64_t)iOutOffset + (2 * (int64_t)iWidth)) > iOutIoLength)
    {   /* The full expanded row must fit before any output sample is written. */
        return(0);
    }

    /* The result starts where the caller asked it written. */
    (*piResultOffset) = iOutOffset;

    if (iWidth == 1)
    {   /* One column, so no horizontal interpolation is possible and   */
        /* both outputs are the vertical blend of that column.          */
        pOutIo[iOutOffset] =
            (uint8_t)(((3 * (int)pNear[iNearOffset]) +
                    (int)pFar[iFarOffset] + 2) >> 2);
        pOutIo[iOutOffset + 1] = pOutIo[iOutOffset];

        /* Two samples, both the same vertical blend. */
        return(pOutIo);
    }

    /* The vertical blend of the first column, kept UNSCALED so the   */
    /* horizontal step below can combine two of them at full          */
    /* precision.                                                     */
    iThisColumn = (3 * (int)pNear[iNearOffset]) + (int)pFar[iFarOffset];

    /* The first output has no left neighbour: vertical blend only. */
    pOutIo[iOutOffset] = (uint8_t)((iThisColumn + 2) >> 2);

    for (i = 1; i < iWidth; i++)
    {   /* One source column per iteration, producing the two outputs   */
        /* that straddle the gap between it and the previous column.    */
        iPrevColumn = iThisColumn;
        iThisColumn = (3 * (int)pNear[iNearOffset + i]) +
                      (int)pFar[iFarOffset + i];

        /* Each output leans three to one toward its nearer column. */
        pOutIo[iOutOffset + (i * 2) - 1] =
            (uint8_t)(((3 * iPrevColumn) + iThisColumn + 8) >> 4);
        pOutIo[iOutOffset + (i * 2)] =
            (uint8_t)(((3 * iThisColumn) + iPrevColumn + 8) >> 4);
    }

    /* The last output has no right neighbour: vertical blend only. */
    pOutIo[iOutOffset + (iWidth * 2) - 1] = (uint8_t)((iThisColumn + 2) >> 2);

    /* Twice as wide, and vertically blended throughout. */
    return(pOutIo);
}

/*----------------------------------------------------------------------------*/
/* JPEG_ResampleRowGeneric:                                                   */
/*                                                                            */
/* Widens a row by any whole factor, by NEAREST NEIGHBOUR -- every            */
/* input sample repeated iStep times.                                         */
/*                                                                            */
/* THE FALLBACK, AND IT IS DELIBERATELY CRUDE.  Jpeg_TryParseSof              */
/* allows sampling factors up to four, so ratios of 3 and 4 reach             */
/* here.  The source does not interpolate them and neither does this,         */
/* so a file using one decodes with blockier chroma than a dedicated          */
/* filter would give.  This is the one resampler for which plain              */
/* duplication IS the design.                                                 */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufOutIo      : Receives iWidth * iStep samples.                      */
/*     iOutOffset     : Where to write them.                                  */
/*     mbufNear       : The source row.                                       */
/*     iNearOffset    : Where it starts.                                      */
/*     mbufFar        : Ignored.                                              */
/*     iFarOffset     : Ignored.                                              */
/*     iWidth         : Samples in the source row, at least 1.                */
/*     iStep          : How many times to repeat each, at least 1.            */
/*     piResultOffset : Receives iOutOffset.                                  */
/*                                                                            */
/* Returns:                                                                   */
/*     const uint8_t * : pOutIo on success; null when piResultOffset is null, */
/*                       iWidth or iStep is below one or a row does not hold  */
/*                       its samples.                                         */
/*----------------------------------------------------------------------------*/
const uint8_t * JPEG_ResampleRowGeneric(IMG_strctBytes mbufOutIo, int iOutOffset,
    IMG_strctBytes mbufNear, int iNearOffset, IMG_strctBytes mbufFar, int iFarOffset, int iWidth, int iStep, int *piResultOffset)
{
    uint8_t                  *pOutIo;
    int                       iOutIoLength;
    uint8_t                  *pNear;
    int                       iNearLength;
    uint8_t                  *pFar;
    int                       iFarLength;
    volatile int              iUnused;
    const uint8_t * volatile  pUnused;
    int                       i;
    int                       j;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pOutIo       = mbufOutIo.IMGBY_pData;
    iOutIoLength = mbufOutIo.IMGBY_iCount;
    pNear        = mbufNear.IMGBY_pData;
    iNearLength  = mbufNear.IMGBY_iCount;
    pFar         = mbufFar.IMGBY_pData;
    iFarLength   = mbufFar.IMGBY_iCount;

    /* Unused arguments belong to the common signature and do not affect this row. */
    iUnused = iFarLength;
    iUnused = iFarOffset;
    iUnused = iUnused;
    pUnused = pFar;
    pUnused = pUnused;

    if (piResultOffset == 0 || pNear == 0 || iWidth < 1 ||
        iNearOffset < 0 || ((int64_t)iNearOffset + iWidth) > iNearLength ||
        iOutOffset < 0 || iOutIoLength < 0 || iStep < 1)
    {   /* No offset place, no source row or one short of iWidth samples,   */
        /* a width or step below one, or a negative offset or length:       */
        /* refused, null.                                                   */
        return(0);
    }

    if (pOutIo == 0 || ((int64_t)iOutOffset + ((int64_t)iWidth * iStep)) > iOutIoLength)
    {   /* The full expanded row must fit before any output sample is written. */
        return(0);
    }

    for (i = 0; i < iWidth; i++)
    {   /* One source sample per iteration. */
        for (j = 0; j < iStep; j++)
        {   /* Repeated iStep times, with no blending at all. */
            pOutIo[iOutOffset + (i * iStep) + j] = pNear[iNearOffset + i];
        }
    }

    /* The result starts where the caller asked it written. */
    (*piResultOffset) = iOutOffset;

    /* iStep times as many samples, each a copy. */
    return(pOutIo);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_ResamplerKindFor:                                                     */
/*                                                                            */
/* Picks the resampler for one pair of expansion factors.                     */
/*                                                                            */
/* THE FALLBACK IS NOT DEAD CODE.  Jpeg_TryParseSof lets sampling             */
/* factors up to four through, so ratios of 3 and 4 can occur; the            */
/* source has no dedicated filter for them, and neither does this.            */
/*                                                                            */
/* Arguments:                                                                 */
/*     iHs   : Horizontal expansion, at least 1.                              */
/*     iVs   : Vertical expansion, at least 1.                                */
/*                                                                            */
/* Returns:                                                                   */
/*     int   : One of the JPEG_RESAMPLE_* identifiers.                        */
/*----------------------------------------------------------------------------*/
static int Jpeg_ResamplerKindFor(int iHs, int iVs)
{
    if (iHs == 1 && iVs == 1)
    {   /* Already full size. */
        return(JPEG_RESAMPLE_ROW1);
    }

    if (iHs == 1 && iVs == 2)
    {   /* Half height only. */
        return(JPEG_RESAMPLE_ROW_V2);
    }

    if (iHs == 2 && iVs == 1)
    {   /* Half width only -- 4:2:2 chroma. */
        return(JPEG_RESAMPLE_ROW_H2);
    }

    if (iHs == 2 && iVs == 2)
    {   /* Half in both -- 4:2:0 chroma, the common case. */
        return(JPEG_RESAMPLE_ROW_HV2);
    }

    /* Some other legal but unusual ratio. */
    return(JPEG_RESAMPLE_GENERIC);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_ResampleOneRow:                                                       */
/*                                                                            */
/* Runs one component's chosen resampler over the two source rows its         */
/* state currently straddles, then advances that state by one output          */
/* row.                                                                       */
/*                                                                            */
/* WHICH SOURCE ROW IS "NEAR" FLIPS HALFWAY THROUGH THE PHASE, and            */
/* that is the subtlest thing here.  When a chroma row is expanded to         */
/* two output rows, the first output sits nearer the PREVIOUS source          */
/* row and the second nearer the NEXT one, so the pair handed to the          */
/* filter swaps over.  Get it wrong and the image is not obviously            */
/* broken -- it is shifted half a chroma row, which reads as slightly         */
/* soft color rather than as a fault.                                         */
/*                                                                            */
/* THE ADVANCE STOPS AT THE COMPONENT'S LAST ROW.  line1 is only              */
/* moved on while there is another source row to move to; at the              */
/* bottom edge both pointers settle on the final row and the filter           */
/* blends it with itself, which is the correct edge behaviour and             */
/* also what stops the walk reading past the plane.                           */
/*                                                                            */
/* Arguments:                                                                 */
/*     rsIo        : The component's walk state, advanced by one row.         */
/*     arrPlaneIn  : The component's block-aligned sample plane.              */
/*     piOffsetOut : Receives where the expanded row starts.                  */
/*                                                                            */
/* Returns:                                                                   */
/*     const uint8_t * : The expanded row's storage, possibly the plane       */
/*                       itself; null when the resampler refused its spans,   */
/*                       the state then not advanced.                         */
/*----------------------------------------------------------------------------*/
static const uint8_t * Jpeg_ResampleOneRow(JPEGRS_strctResamplerState *rsIo,
    uint8_t arrPlaneIn[], int *piOffsetOut)
{
    const uint8_t *pRow;
    int            iPlaneLength;
    int            iNear;
    int            iFar;
    int            bSecondHalf;

    /* The visible plane prefix covers real rows at the block-aligned stride. */
    iPlaneLength = rsIo->JPEGRS_iStride * rsIo->JPEGRS_iHeightLores;

    /* Past the halfway point of the phase the NEXT source row is the   */
    /* nearer one, so the pair swaps over.                              */
    bSecondHalf = (rsIo->JPEGRS_iYStep >= (rsIo->JPEGRS_iVs >> 1));

    if (bSecondHalf)
    {   /* Nearer the later row. */
        iNear = rsIo->JPEGRS_iLine1;
        iFar  = rsIo->JPEGRS_iLine0;
    }
    else
    {   /* Nearer the earlier row. */
        iNear = rsIo->JPEGRS_iLine0;
        iFar  = rsIo->JPEGRS_iLine1;
    }

    if (rsIo->JPEGRS_iKind == JPEG_RESAMPLE_ROW1)
    {   /* Nothing to do; the plane row IS the output row. */
        pRow = JPEG_ResampleRow1(IMG_Bytes(rsIo->JPEGRS_pLineBuffer, rsIo->JPEGRS_iLineBufferLength), 0,
                                 IMG_Bytes(arrPlaneIn, iPlaneLength), iNear,
                                 IMG_Bytes(arrPlaneIn, iPlaneLength), iFar,
                                 rsIo->JPEGRS_iWidthLores, rsIo->JPEGRS_iHs,
                                 piOffsetOut);
    }
    else if (rsIo->JPEGRS_iKind == JPEG_RESAMPLE_ROW_V2)
    {   /* Vertical doubling. */
        pRow = JPEG_ResampleRowV2(IMG_Bytes(rsIo->JPEGRS_pLineBuffer, rsIo->JPEGRS_iLineBufferLength), 0,
                                  IMG_Bytes(arrPlaneIn, iPlaneLength), iNear,
                                  IMG_Bytes(arrPlaneIn, iPlaneLength), iFar,
                                  rsIo->JPEGRS_iWidthLores, rsIo->JPEGRS_iHs,
                                  piOffsetOut);
    }
    else if (rsIo->JPEGRS_iKind == JPEG_RESAMPLE_ROW_H2)
    {   /* Horizontal doubling. */
        pRow = JPEG_ResampleRowH2(IMG_Bytes(rsIo->JPEGRS_pLineBuffer, rsIo->JPEGRS_iLineBufferLength), 0,
                                  IMG_Bytes(arrPlaneIn, iPlaneLength), iNear,
                                  IMG_Bytes(arrPlaneIn, iPlaneLength), iFar,
                                  rsIo->JPEGRS_iWidthLores, rsIo->JPEGRS_iHs,
                                  piOffsetOut);
    }
    else if (rsIo->JPEGRS_iKind == JPEG_RESAMPLE_ROW_HV2)
    {   /* Both directions -- the 4:2:0 case. */
        pRow = JPEG_ResampleRowHV2(IMG_Bytes(rsIo->JPEGRS_pLineBuffer, rsIo->JPEGRS_iLineBufferLength), 0,
                                   IMG_Bytes(arrPlaneIn, iPlaneLength), iNear,
                                   IMG_Bytes(arrPlaneIn, iPlaneLength), iFar,
                                   rsIo->JPEGRS_iWidthLores, rsIo->JPEGRS_iHs,
                                   piOffsetOut);
    }
    else
    {   /* Some other legal ratio: nearest neighbour. */
        pRow = JPEG_ResampleRowGeneric(IMG_Bytes(rsIo->JPEGRS_pLineBuffer, rsIo->JPEGRS_iLineBufferLength), 0,
                                       IMG_Bytes(arrPlaneIn, iPlaneLength), iNear,
                                       IMG_Bytes(arrPlaneIn, iPlaneLength), iFar,
                                       rsIo->JPEGRS_iWidthLores,
                                       rsIo->JPEGRS_iHs, piOffsetOut);
    }

    if (pRow == 0)
    {   /* The resampler refused its spans: null, and the component's row   */
        /* walk is not advanced.                                            */
        return(0);
    }

    /* Advance the phase, and the source rows with it when it wraps. */
    rsIo->JPEGRS_iYStep = rsIo->JPEGRS_iYStep + 1;

    if (rsIo->JPEGRS_iYStep >= rsIo->JPEGRS_iVs)
    {   /* This source row is spent; step to the next pair. */
        rsIo->JPEGRS_iYStep = 0;
        rsIo->JPEGRS_iLine0 = rsIo->JPEGRS_iLine1;
        rsIo->JPEGRS_iYPos  = rsIo->JPEGRS_iYPos + 1;

        if (rsIo->JPEGRS_iYPos < rsIo->JPEGRS_iHeightLores)
        {   /* There is another source row, so line1 moves on. At the   */
            /* bottom edge it does NOT, leaving both pointers on the    */
            /* last row so the filter blends it with itself.            */
            rsIo->JPEGRS_iLine1 = rsIo->JPEGRS_iLine1 + rsIo->JPEGRS_iStride;
        }
    }

    /* One row at the image's full width. */
    return(pRow);
}

/*-----------------------------------------------------------------------------*/
/* THE COLOR TRANSFORM                                                         */
/*                                                                             */
/* A color JPEG usually stores LUMA and two CHROMA DIFFERENCES rather than     */
/* red, green and blue -- a raw-RGB file (components named 'R', 'G' and 'B')   */
/* and the four-component forms are the exceptions this file reads             */
/* elsewhere -- because the eye is far more sensitive to brightness than to    */
/* color and that is what makes chroma subsampling nearly free.  Undoing it    */
/* is the last step of a color decode:                                         */
/*                                                                             */
/*     R = Y                 + 1.40200 * (Cr - 128)                            */
/*     G = Y - 0.34414 * (Cb - 128) - 0.71414 * (Cr - 128)                     */
/*     B = Y + 1.77200 * (Cb - 128)                                            */
/*                                                                             */
/* Transcoded from stbi__YCbCr_to_RGB_row, in fixed point, with the four       */
/* constants as data generated by stb's stbi__float2fixed formula, as the      */
/* IDCT's are -- a mistyped digit here would tint the whole image, which reads */
/* as a plausible photograph taken under odd light rather than as a bug.       */
/* NOT THE IDCT's SCALE: these are scaled by 4096 and then shifted up a        */
/* further 8, 20 fractional bits (JPEG_YCBCR_FRACTION_BITS), because the       */
/* conversion works at 20 bits while the transform works at 12.                */
/*-----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* Jpeg_Blinn8x8:                                                             */
/*                                                                            */
/* Multiplies two 0..255 values as though they were fractions of one,         */
/* rounding correctly, without a divide.                                      */
/*                                                                            */
/* Transcoded from stbi__blinn_8x8, whose comment calls it a fast             */
/* rounded multiplication and does not explain its name.  The naive           */
/* form is (x * y) / 255, and the divide is both slow and, as a shift,        */
/* wrong: (x * y) >> 8 divides by 256 and can bias a product                  */
/* slightly toward zero -- 255 times 255 comes out 254 instead of             */
/* 255, so an un-inked CMYK white would turn very faintly grey.               */
/* Adding the high byte back in corrects that, and the + 128 rounds           */
/* instead of truncating.                                                     */
/*                                                                            */
/* Not a Try function: every input is a byte and every output is a            */
/* byte, so there is nothing that can fail.                                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     iX  : One factor, 0 to 255.                                            */
/*     iY  : The other, 0 to 255.                                             */
/*                                                                            */
/* Returns:                                                                   */
/*     uint8_t : The rounded product, 0 to 255.                               */
/*----------------------------------------------------------------------------*/
static uint8_t Jpeg_Blinn8x8(int iX, int iY)
{
    int iProduct;

    /* The product with its rounding half already in it. */
    iProduct = (iX * iY) + 128;

    /* The high byte added back is what makes this a divide by 255   */
    /* rather than by 256.                                           */
    return((uint8_t)((iProduct + (iProduct >> 8)) >> 8));
}

/*----------------------------------------------------------------------------*/
/* Jpeg_IsRawRgb:                                                             */
/*                                                                            */
/* Says whether a three-component frame carries RGB samples directly          */
/* rather than YCbCr.                                                         */
/*                                                                            */
/* TWO INDEPENDENT SIGNALS, EITHER OF WHICH IS ENOUGH, transcoded             */
/* from stb's is_rgb test.  The first is explicit: the components are         */
/* named 'R', 'G' and 'B' rather than 1, 2 and 3.  The second is              */
/* circumstantial and is the one worth explaining -- an Adobe APP14           */
/* saying "transform 0" means no color transform was applied, but             */
/* ONLY when the file is not also a JFIF: stb resolves a file                 */
/* claiming both in favour of JFIF and YCbCr, and this follows it.            */
/*                                                                            */
/* GETTING THIS WRONG IS INVISIBLE TO EVERY GEOMETRY CHECK.  Applying         */
/* the YCbCr transform to RGB data, or failing to apply it to YCbCr           */
/* data, yields a sharp, correctly sized, entirely plausible picture          */
/* in the wrong colors -- which only an oracle notices.                       */
/*                                                                            */
/* Arguments:                                                                 */
/*     hdrIn : The frame header, already parsed.                              */
/*                                                                            */
/* Returns:                                                                   */
/*     int   : TRUE when the three planes are already R, G and B; FALSE when  */
/*             they are to be read as YCbCr.                                  */
/*----------------------------------------------------------------------------*/
static int Jpeg_IsRawRgb(JPEGH_strctHeader *hdrIn)
{
    if (hdrIn->JPEGH_iComponentCount != JPEG_RGB_COMPONENT_COUNT)
    {   /* Only a three-component frame can be raw RGB. */
        return(FALSE);
    }

    if (hdrIn->JPEGH_iRgbComponentIds == JPEG_RGB_COMPONENT_COUNT)
    {   /* All three components are named for their color. */
        return(TRUE);
    }

    if (hdrIn->JPEGH_iAdobeTransform == JPEG_ADOBE_TRANSFORM_NONE &&
        !hdrIn->JPEGH_bHasJfif)
    {   /* Adobe says no transform was applied and no JFIF contradicts   */
        /* it.                                                           */
        return(TRUE);
    }

    /* Nothing says otherwise, so the ordinary YCbCr reading stands. */
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_YCbCrToRgbRowAt:                                                      */
/*                                                                            */
/* Converts one row of Y, Cb and Cr samples into RGB, writing three           */
/* bytes per pixel into a caller's buffer.                                    */
/*                                                                            */
/* THE ODD-LOOKING MASK ON THE GREEN TERM IS DELIBERATE AND IS COPIED         */
/* FROM THE SOURCE.  stb writes                                               */
/*                                                                            */
/*     ((cb * -stbi__float2fixed(0.34414f)) & 0xffff0000)                     */
/*                                                                            */
/* which throws away the low sixteen bits of that one product.  stb's         */
/* comment calls its form "a reduced-precision calculation" that              */
/* gives the same results in SIMD and scalar code.  This file has no          */
/* SIMD path, and the mask is kept so it agrees with stb on every             */
/* pixel; it is flagged here so the next reader does not take it for          */
/* a typo.                                                                    */
/*                                                                            */
/* EACH PLANE GETS ITS OWN OFFSET, and that is not over-generality.           */
/* After resampling the three rows may sit in three different                 */
/* buffers at three different places: a component that needed no              */
/* expansion hands back a row of its own PLANE, while one that was            */
/* upsampled hands back its scratch line buffer.  A single shared             */
/* base would silently read the wrong bytes for two of the three.             */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrY        : Buffer holding the luma row.                             */
/*     iYBase      : Where that row starts.                                   */
/*     arrCb       : Buffer holding the blue-difference row.                  */
/*     iCbBase     : Where that row starts.                                   */
/*     arrCr       : Buffer holding the red-difference row.                   */
/*     iCrBase     : Where that row starts.                                   */
/*     arrOutIo    : Destination, three bytes per pixel.                      */
/*     iOutBase    : Index of the row's first output byte.                    */
/*     iCount      : How many pixels to convert.  This is the IMAGE's         */
/*                   width, which is how the surplus the expansion            */
/*                   produced gets cropped away here rather than in           */
/*                   a separate pass.                                         */
/*                                                                            */
/* Returns:                                                                   */
/*     void        : iCount * 3 bytes are written.                            */
/*----------------------------------------------------------------------------*/
static void Jpeg_YCbCrToRgbRowAt(const uint8_t arrY[], int iYBase, const uint8_t arrCb[],
    int iCbBase, const uint8_t arrCr[], int iCrBase, uint8_t arrOutIo[], int iOutBase, int iCount)
{
    int iYFixed;
    int iCb;
    int iCr;
    int iRed;
    int iGreen;
    int iBlue;
    int i;

    for (i = 0; i < iCount; i++)
    {   /* One pixel per iteration. */

        /* The half added here is the rounding bit for the shift at   */
        /* the end, folded in once rather than three times.           */
        iYFixed = ((int)arrY[iYBase + i] << JPEG_YCBCR_FRACTION_BITS) +
                  (1 << (JPEG_YCBCR_FRACTION_BITS - 1));

        /* The chroma differences, centred back on zero. */
        iCb = (int)arrCb[iCbBase + i] - JPEG_CHROMA_CENTRE;
        iCr = (int)arrCr[iCrBase + i] - JPEG_CHROMA_CENTRE;

        /* The transform in fixed point; the mask is the header's. */
        iRed   = iYFixed + (iCr * JPEG_YCBCR_C_1_40200);
        iGreen = iYFixed + (iCr * -JPEG_YCBCR_C_0_71414) +
                 Jpeg_Signed32((uint32_t)(iCb * -JPEG_YCBCR_C_0_34414) & ~UINT32_C(0xFFFF));
        iBlue  = iYFixed + (iCb * JPEG_YCBCR_C_1_77200);

        /* Back to whole samples, clamped as the transform can overshoot. */
        arrOutIo[iOutBase + (i * 3)]     =
            Jpeg_Clamp(Jpeg_ArithmeticShift32(iRed, JPEG_YCBCR_FRACTION_BITS));
        arrOutIo[iOutBase + (i * 3) + 1] =
            Jpeg_Clamp(Jpeg_ArithmeticShift32(iGreen, JPEG_YCBCR_FRACTION_BITS));
        arrOutIo[iOutBase + (i * 3) + 2] =
            Jpeg_Clamp(Jpeg_ArithmeticShift32(iBlue, JPEG_YCBCR_FRACTION_BITS));
    }
}

/*----------------------------------------------------------------------------*/
/* Jpeg_CopyRgbRowAt:                                                         */
/*                                                                            */
/* Interleaves three already-RGB planes into the output row, applying         */
/* no color transform at all.                                                 */
/*                                                                            */
/* THE WHOLE POINT IS THAT IT DOES NOTHING CLEVER.  A raw-RGB JPEG's          */
/* three planes already hold red, green and blue, so the only work is         */
/* interleaving them and cropping to the image width.  Running the            */
/* YCbCr transform over them instead is the failure this exists to            */
/* prevent, and it produces a plausible picture in wrong colors.              */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrR      : Expanded red plane row.                                    */
/*     iRBase    : Offset of the red row's first sample.                      */
/*     arrG      : Expanded green plane row.                                  */
/*     iGBase    : Offset of the green row's first sample.                    */
/*     arrB      : Expanded blue plane row.                                   */
/*     iBBase    : Offset of the blue row's first sample.                     */
/*     arrOutIo  : Interleaved destination.                                   */
/*     iOutBase  : Offset of this row within it.                              */
/*     iWidth    : Pixels to write, the IMAGE's width, which crops.           */
/*                                                                            */
/* Returns:                                                                   */
/*     void      : iWidth pixels are written.                                 */
/*----------------------------------------------------------------------------*/
static void Jpeg_CopyRgbRowAt(const uint8_t arrR[], int iRBase, const uint8_t arrG[], int iGBase,
    const uint8_t arrB[], int iBBase, uint8_t arrOutIo[], int iOutBase, int iWidth)
{
    int i;

    for (i = 0; i < iWidth; i++)
    {   /* One pixel per iteration. */
        arrOutIo[iOutBase + (i * 3)]     = arrR[iRBase + i];
        arrOutIo[iOutBase + (i * 3) + 1] = arrG[iGBase + i];
        arrOutIo[iOutBase + (i * 3) + 2] = arrB[iBBase + i];
    }
}

/*----------------------------------------------------------------------------*/
/* Jpeg_CmykToRgbRowAt:                                                       */
/*                                                                            */
/* Converts a row of four-component CMYK samples to RGB.                      */
/*                                                                            */
/* THE CHANNELS ARE TAKEN AS INVERTED, as stb takes them, and that is         */
/* why this looks like a multiply rather than the subtraction the             */
/* CMYK model describes: 255 for "no ink" and 0 for "full ink", so            */
/* the stored value is already (255 - ink) -- which IS the light that         */
/* survives that channel.  Red is therefore the surviving cyan light          */
/* scaled by the surviving black, and so on, which is exactly one Blinn       */
/* multiply per channel. Writing the textbook 255-(c+k) form instead          */
/* treats these inverted samples as ink amounts and can produce badly         */
/* wrong colors.                                                              */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrC      : Expanded cyan plane row.                                   */
/*     iCBase    : Offset of the cyan row's first sample.                     */
/*     arrM      : Expanded magenta plane row.                                */
/*     iMBase    : Offset of the magenta row's first sample.                  */
/*     arrY      : Expanded yellow plane row.                                 */
/*     iYBase    : Offset of the yellow row's first sample.                   */
/*     arrK      : Expanded black plane row.                                  */
/*     iKBase    : Offset of the black row's first sample.                    */
/*     arrOutIo  : Interleaved RGB destination.                               */
/*     iOutBase  : Offset of this row within it.                              */
/*     iWidth    : Pixels to write, which crops.                              */
/*                                                                            */
/* Returns:                                                                   */
/*     void      : iWidth RGB pixels are written.                             */
/*----------------------------------------------------------------------------*/
static void Jpeg_CmykToRgbRowAt(const uint8_t arrC[], int iCBase, const uint8_t arrM[], int iMBase,
    const uint8_t arrY[], int iYBase, const uint8_t arrK[], int iKBase, uint8_t arrOutIo[],
    int iOutBase, int iWidth)
{
    int iBlack;
    int i;

    for (i = 0; i < iWidth; i++)
    {   /* One pixel per iteration. */

        /* The black sample, which scales all three channels. */
        iBlack = arrK[iKBase + i];

        /* One Blinn multiply per channel; there is no fourth output. */
        arrOutIo[iOutBase + (i * 3)]     =
            Jpeg_Blinn8x8(arrC[iCBase + i], iBlack);
        arrOutIo[iOutBase + (i * 3) + 1] =
            Jpeg_Blinn8x8(arrM[iMBase + i], iBlack);
        arrOutIo[iOutBase + (i * 3) + 2] =
            Jpeg_Blinn8x8(arrY[iYBase + i], iBlack);
    }
}

/*----------------------------------------------------------------------------*/
/* Jpeg_YcckToRgbRowAt:                                                       */
/*                                                                            */
/* Converts a row of four-component YCCK samples to RGB.                      */
/*                                                                            */
/* YCCK IS CMYK WITH ITS FIRST THREE CHANNELS PUT THROUGH THE YCbCr           */
/* TRANSFORM, so undoing it is two steps in order: run the ordinary           */
/* YCbCr-to-RGB conversion to recover the CMY channels, then invert           */
/* each and apply the black exactly as the CMYK path does.  The               */
/* inversion is what distinguishes it -- the YCbCr step hands back            */
/* ink amounts where the CMYK path expects surviving light.                   */
/*                                                                            */
/* IT WRITES THE OUTPUT TWICE ON PURPOSE, transcoding stb's                   */
/* shape rather than fusing the two steps.  The first pass leaves             */
/* intermediate values in the destination and the second corrects             */
/* them in place, which keeps the shared YCbCr conversion a single            */
/* function used by both color paths instead of a second copy that            */
/* could drift from the first.                                                */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrY      : Expanded luma plane row.                                   */
/*     iYBase    : Offset of the luma row's first sample.                     */
/*     arrCb     : Expanded blue-difference (Cb) plane row.                   */
/*     iCbBase   : Offset of the blue-difference row's first sample.          */
/*     arrCr     : Expanded red-difference (Cr) plane row.                    */
/*     iCrBase   : Offset of the red-difference row's first sample.           */
/*     arrK      : Expanded black plane row.                                  */
/*     iKBase    : Offset of the black row's first sample.                    */
/*     arrOutIo  : Interleaved RGB destination.                               */
/*     iOutBase  : Offset of this row within it.                              */
/*     iWidth    : Pixels to write, which crops.                              */
/*                                                                            */
/* Returns:                                                                   */
/*     void      : iWidth RGB pixels are written.                             */
/*----------------------------------------------------------------------------*/
static void Jpeg_YcckToRgbRowAt(const uint8_t arrY[], int iYBase, const uint8_t arrCb[],
    int iCbBase, const uint8_t arrCr[], int iCrBase, const uint8_t arrK[], int iKBase,
    uint8_t arrOutIo[], int iOutBase, int iWidth)
{
    int iBlack;
    int i;

    /* Step one: recover the CMY channels through the shared   */
    /* transform, leaving them in the destination.             */
    Jpeg_YCbCrToRgbRowAt(arrY, iYBase, arrCb, iCbBase, arrCr, iCrBase,
                         arrOutIo, iOutBase, iWidth);

    for (i = 0; i < iWidth; i++)
    {   /* Step two, one pixel per iteration: invert, apply the black. */

        /* The black sample, which scales all three channels. */
        iBlack = arrK[iKBase + i];

        /* Each channel inverted in place, then scaled by the black. */
        arrOutIo[iOutBase + (i * 3)]     =
            Jpeg_Blinn8x8(255 - arrOutIo[iOutBase + (i * 3)], iBlack);
        arrOutIo[iOutBase + (i * 3) + 1] =
            Jpeg_Blinn8x8(255 - arrOutIo[iOutBase + (i * 3) + 1], iBlack);
        arrOutIo[iOutBase + (i * 3) + 2] =
            Jpeg_Blinn8x8(255 - arrOutIo[iOutBase + (i * 3) + 2], iBlack);
    }
}

/*----------------------------------------------------------------------------*/
/* Jpeg_BuildComponentPlane:                                                  */
/*                                                                            */
/* Runs the inverse transform over every block of one component and           */
/* assembles them into a block-aligned sample plane.                          */
/*                                                                            */
/* THE PLANE IS BLOCK-ALIGNED AND THE IMAGE IS NOT, which is the              */
/* whole reason this is a separate step.  A block is eight samples            */
/* square whatever the image's size, and an interleaved scan is               */
/* decoded in whole MCUs, so the plane can overhang the image on two          */
/* sides.  Building it oversized and cropping later means the transform       */
/* never has to bounds-check its 64 writes: the plane's length is checked     */
/* once, below, before the first block.                                       */
/*                                                                            */
/* A BLOCK THAT WAS NEVER DECODED IS SKIPPED, leaving its rectangle at the    */
/* zero the decode cleared the plane to -- zero samples, not mid-level ones,  */
/* because no level shift has been applied (an all-zero coefficient block     */
/* would transform to mid-level, which is not what an uncoded block means).   */
/* In grayscale that is black; a missing color component does not             */
/* necessarily give black RGB pixels.  That case arises only when a scan      */
/* ended early; a component no scan carried at all is refused by the          */
/* decode.  The store's decoded byte is what says which blocks those are.     */
/*                                                                            */
/* A plane shorter than the blocks need is refused before any write.          */
/*                                                                            */
/* Arguments:                                                                 */
/*     storeIn       : The component's store: its blocks in raster order at   */
/*                     its grid's stride, and which of them were decoded.     */
/*     mbufPlaneOut  : Receives iBlocksX*8 by iBlocksY*8 samples, zero where  */
/*                     no block was decoded.  A null pointer is refused.      */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when filled; FALSE when the plane is null or shorter than   */
/*           the blocks need, or the grid is negative (checked once, before   */
/*           any write).                                                      */
/*----------------------------------------------------------------------------*/
static int Jpeg_BuildComponentPlane(const JPEGCS_strctCoefficientStore *storeIn,
    IMG_strctBytes mbufPlaneOut)
{
    uint8_t *pPlaneOut;
    int iPlaneOutLength;
    int iPlaneWidth;
    int iBlocksX;
    int iBlocksY;
    int x;
    int y;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pPlaneOut = mbufPlaneOut.IMGBY_pData;
    iPlaneOutLength = mbufPlaneOut.IMGBY_iCount;

    /* The store's grid: the supplying scan's blocks across and down. */
    iBlocksX = storeIn->JPEGCS_iBlocksX;
    iBlocksY = storeIn->JPEGCS_iBlocksY;

    /* A plane row holds eight samples per block across. */
    iPlaneWidth = iBlocksX * 8;

    /* THE PLANE IS CHECKED ONCE, HERE, not per block: every block's span   */
    /* lies inside iBlocksX*8 by iBlocksY*8 samples, so a plane that long   */
    /* holds them all and the transform below needs no test of its own.     */
    if (pPlaneOut == 0 || iBlocksX < 0 || iBlocksY < 0 ||
        (int64_t)iPlaneWidth * (int64_t)iBlocksY * 8 > (int64_t)iPlaneOutLength)
    {   /* A plane shorter than the blocks need: refused, nothing written. */
        return(FALSE);
    }

    for (y = 0; y < iBlocksY; y++)
    {   /* One row of blocks per iteration. */
        for (x = 0; x < iBlocksX; x++)
        {   /* One block per iteration. */
            if (storeIn->JPEGCS_pDecoded[(y * iBlocksX) + x] == 0)
            {   /* Never decoded: skipped, its rectangle left as it is. */
                continue;
            }

            /* Written at the block's top-left in the plane, from the   */
            /* block's 64 samples at its place in the store.            */
            Jpeg_IdctBlockAt(&storeIn->JPEGCS_pCoefficients[((y * iBlocksX) + x) * JPEG_BLOCK_SAMPLES],
                             pPlaneOut, (y * 8 * iPlaneWidth) + (x * 8), iPlaneWidth);
        }
    }

    /* Every decoded block transformed into its rectangle of the plane. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* JPEG_TryMeasureDecode:                                                     */
/*                                                                            */
/* The decode's buffer form, first half: what the picture and the decode's    */
/* working buffers must hold for this file, read from its frame header        */
/* alone, so a caller can make them once and reuse them.                      */
/*                                                                            */
/* EVERY SIZE IS THE MOST A SCAN CAN NEED, NOT WHAT ONE WILL USE.  A          */
/* component's coefficients are sized at its MCU-aligned blocks (the larger   */
/* of the two grids a scan can give it), and its plane at those blocks'       */
/* samples, because which scan supplies a component -- interleaved or not     */
/* -- is known only once its data is read.  The sums are of every frame       */
/* component, in frame order, which is how JPEG_TryDecodeInto lays them out.  */
/*                                                                            */
/* Its refusals are the decode's own up to the frame header, in its words:    */
/* a bad window, a malformed or unsupported frame, a component count other    */
/* than 1, 3 or 4.  A total past INT_MAX, the longest buffer an int can size, */
/* is refused here, so every size it names fits an int.                       */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData           : The file's bytes; a null buffer is refused.       */
/*     iOffset            : Where the file starts in them.                    */
/*     iLength            : How many bytes it has.                            */
/*     piWidthOut         : Receives the picture's width.  A null pointer is  */
/*                          refused, as for each output below.                */
/*     piHeightOut        : Receives the picture's height.                    */
/*     piChannelsOut      : Receives its channels: 1 for grayscale, 3 for     */
/*                          every color layout (the picture is 8-bit).        */
/*     piCoefficientsOut  : Receives the coefficient samples (int16_t) of     */
/*                          every component's store together.                 */
/*     piDecodedOut       : Receives the stores' decoded bytes together, one  */
/*                          per block slot.                                   */
/*     piPlaneBytesOut    : Receives the bytes of every component's plane     */
/*                          together.                                         */
/*     piLineBytesOut     : Receives the bytes of every component's expanded  */
/*                          row together (the width plus the filter's slack   */
/*                          each).                                            */
/*     sReason            : Receives the cause on a false return.             */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when every size is set; FALSE when a pointer or the buffer  */
/*           is refused, the file is refused before its first scan, or a      */
/*           total would pass INT_MAX.                                        */
/*----------------------------------------------------------------------------*/
int JPEG_TryMeasureDecode(IMG_strctBytes mbufData, int iOffset, int iLength,
    int *piWidthOut, int *piHeightOut, int *piChannelsOut, int *piCoefficientsOut,
    int *piDecodedOut, int *piPlaneBytesOut, int *piLineBytesOut, char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    JPEGH_strctHeader *hdrFrame;
    JPEGH_strctHeader hdrRecord;
    JPEGC_strctComponent arrComponentRecords[JPEG_DECODE_COMPONENTS];
    JPEGC_strctComponent *arrComponentPointers[JPEG_DECODE_COMPONENTS];
    JPEGTS_strctTableStore tsHeader;
    BYTER_strctReader brIn;
    JPEGC_strctComponent *cmpUse;
    int64_t lBlocks;
    int64_t lCoefficients;
    int64_t lDecoded;
    int64_t lLines;
    int bResult;
    int i;

    if (piWidthOut == 0 || piHeightOut == 0 || piChannelsOut == 0 || piCoefficientsOut == 0 ||
        piDecodedOut == 0 || piPlaneBytesOut == 0 || piLineBytesOut == 0)
    {   /* A size with nowhere to go: the caller's own mistake, refused first. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: missing measure output");
        return(FALSE);
    }

    /* Nothing measured until the header below is read. */
    (*piWidthOut)        = 0;
    (*piHeightOut)       = 0;
    (*piChannelsOut)     = 0;
    (*piCoefficientsOut) = 0;
    (*piDecodedOut)      = 0;
    (*piPlaneBytesOut)   = 0;
    (*piLineBytesOut)    = 0;
    hdrFrame = 0;
    bResult  = FALSE;

    /* The memory buffer unpacked into the pointer and length the body uses. */
    pData       = mbufData.IMGBY_pData;
    iDataLength = mbufData.IMGBY_iCount;

    /* The frame header, by the walk JPEG_TryReadHeader makes and in its     */
    /* words -- the source and window checked, the segments read up to       */
    /* SOF, no table kept -- but into a record on this stack: a store with   */
    /* only its frame room set, so the header and its components are never   */
    /* allocated.  (A DHT met on the way is still checked by building it     */
    /* in an allocated record, freed at once: no table room is given.)       */
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    if (pData == 0)
    {   /* Missing argument, not bad data. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: null source data");
        goto JPEG_TryMeasureDecode_cleanup;
    }

    if (!IMGDEC_TryValidateWindow(IMG_Bytes(pData, iDataLength), iOffset, iLength, sReason))
    {   /* A window that does not lie inside the buffer. */
        goto JPEG_TryMeasureDecode_cleanup;
    }

    /* The store: its frame room on this stack, everything else null. */
    memset(&tsHeader, 0, sizeof(tsHeader));
    tsHeader.JPEGTS_pFrame       = &hdrRecord;
    tsHeader.JPEGTS_pComponents  = arrComponentRecords;
    tsHeader.JPEGTS_ppComponents = arrComponentPointers;

    /* A reader over the window, offsets counting from the file's start. */
    BYTER_Init(&brIn, IMG_Bytes(pData, iDataLength), iOffset, iLength);

    if (!JPEG_TryWalkToFrameHeader(&brIn, 0, 0, &tsHeader, &hdrFrame, sReason))
    {   /* A frame the decoder refuses: its own words. */
        goto JPEG_TryMeasureDecode_cleanup;
    }

    if (hdrFrame->JPEGH_iComponentCount != 1 &&
        hdrFrame->JPEGH_iComponentCount != JPEG_CMYK_COMPONENT_COUNT &&
        hdrFrame->JPEGH_iComponentCount != 3)
    {   /* A guard only, in the decode's words: Jpeg_TryParseSof has   */
        /* refused every other count already.                          */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: this file has %d components; only 1 (grayscale), 3 (color) and 4 (CMYK or YCCK) describe an image", hdrFrame->JPEGH_iComponentCount);
        goto JPEG_TryMeasureDecode_cleanup;
    }

    /* Every component's MCU-aligned blocks, summed: the coefficients at    */
    /* 64 samples a block, the decoded bytes at one, and the planes at 64   */
    /* samples (bytes) a block.  int64_t, so no sum can wrap.               */
    lCoefficients = 0;
    lDecoded      = 0;

    for (i = 0; i < hdrFrame->JPEGH_iComponentCount; i++)
    {   /* One frame component per iteration. */
        cmpUse  = hdrFrame->JPEGH_ppComponents[i];
        lBlocks = (int64_t)(hdrFrame->JPEGH_iMcuCountX * cmpUse->JPEGC_iHorizontalFactor) *
                  (int64_t)(hdrFrame->JPEGH_iMcuCountY * cmpUse->JPEGC_iVerticalFactor);
        lCoefficients = lCoefficients + (lBlocks * JPEG_BLOCK_SAMPLES);
        lDecoded      = lDecoded + lBlocks;
    }

    /* One expanded row per component: the width plus the filter's slack. */
    lLines = (int64_t)hdrFrame->JPEGH_iComponentCount *
             (int64_t)(hdrFrame->JPEGH_iWidth + JPEG_LINE_BUFFER_SLACK);

    if (lCoefficients > (int64_t)INT_MAX)
    {   /* The stores, or the planes of the same sample count, would pass   */
        /* INT_MAX, the longest buffer an int can size.                     */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: a frame of %dx%d needs %lld coefficients, which exceeds the maximum array length", hdrFrame->JPEGH_iWidth, hdrFrame->JPEGH_iHeight, (long long)lCoefficients);
        goto JPEG_TryMeasureDecode_cleanup;
    }

    /* The picture's shape and every working size. */
    (*piWidthOut)  = hdrFrame->JPEGH_iWidth;
    (*piHeightOut) = hdrFrame->JPEGH_iHeight;

    if (hdrFrame->JPEGH_iComponentCount == 1)
    {   /* Grayscale: one channel out. */
        (*piChannelsOut) = 1;
    }
    else
    {   /* Every color layout comes out as RGB. */
        (*piChannelsOut) = 3;
    }

    (*piCoefficientsOut) = (int)lCoefficients;
    (*piDecodedOut)      = (int)lDecoded;
    (*piPlaneBytesOut)   = (int)lCoefficients;
    (*piLineBytesOut)    = (int)lLines;
    bResult = TRUE;

JPEG_TryMeasureDecode_cleanup:
    /* The header is the stack record and owns nothing; the release only   */
    /* clears the view.                                                    */
    JPEGH_Release(&hdrFrame);

    /* Every size set, or a refusal with its reason. */
    return(bResult);
}

/*----------------------------------------------------------------------------*/
/* JPEG_TryDecodeInto:                                                        */
/*                                                                            */
/* The decode's buffer form, second half: decodes a JPEG file into the        */
/* caller's picture, with the caller's buffers for every image-sized piece    */
/* of the work -- the coefficient stores, their decoded bytes, the            */
/* component planes and the expanded rows -- so a caller that made them       */
/* once, from JPEG_TryMeasureDecode's sizes, decodes file after file with     */
/* no allocation that grows with the picture.                                 */
/*                                                                            */
/* NOTHING IS ALLOCATED HERE.  The tables and headers are built over storage  */
/* that is never allocated: the Huffman tables' five large arrays are the     */
/* caller's table buffers, each one fixed size whatever the file (a           */
/* JPEG_DECODE_* constant: every table a file can define has its own run),    */
/* and the quantisation rows, the Huffman records and their two small         */
/* per-length arrays, the frame header with its components and the one scan   */
/* header every SOS rebuilds sit on this function's stack, about 3.5 KB.  A   */
/* buffer may be longer than its constant; stale contents are harmless, each  */
/* table's arrays cleared or rewritten as it is built.                        */
/*                                                                            */
/* THE BUFFERS ARE LAID OUT AS THE MEASURE SUMS THEM: each frame component,   */
/* in frame order, takes its MCU-aligned blocks' share of the coefficients    */
/* (64 samples a block), of the decoded bytes (one a block) and of the        */
/* planes (64 bytes a block), and its width plus the filter's slack of the    */
/* rows.  A buffer may be longer than the measure said; its slack is never    */
/* touched.  The picture's shape is exact -- the file's width and height,     */
/* 8-bit, one channel for grayscale, three for every color layout -- and its  */
/* array may be longer.  Stale contents are harmless: a store's decoded       */
/* bytes are cleared when its scan readies it, a plane before its blocks      */
/* go in, and every picture sample is written.                                */
/*                                                                            */
/* On a false return the picture may hold part of a decode.                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData          : The file's bytes.  A null pointer is refused, as   */
/*                         for imgIo and every buffer below.                  */
/*     iOffset           : Where the file starts in them.                     */
/*     iLength           : How many bytes it has.                             */
/*     imgIo             : The picture to fill, its shape exact.              */
/*     mbufCoefficients  : The stores' coefficients, every component's        */
/*                         together (JPEG_TryMeasureDecode's count or more).  */
/*     mbufDecoded       : The stores' decoded bytes, likewise.               */
/*     mbufPlanes        : The component planes, likewise.                    */
/*     mbufLines         : The expanded rows, likewise.                       */
/*     mbufFast          : The Huffman tables' fast lookups,                  */
/*                         JPEG_DECODE_FAST_ENTRIES or more.                  */
/*     mbufFastAc        : The AC tables' fast-AC lookups,                    */
/*                         JPEG_DECODE_FAST_ENTRIES or more.                  */
/*     mbufCodes         : The tables' canonical codes,                       */
/*                         JPEG_DECODE_CODE_INTS or more.                     */
/*     mbufValues        : The tables' symbol values,                         */
/*                         JPEG_DECODE_VALUE_BYTES or more.                   */
/*     mbufSizes         : The tables' code lengths,                          */
/*                         JPEG_DECODE_SIZE_BYTES or more.                    */
/*     sReason           : Receives the cause on a false return.              */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the picture holds the decoded image; FALSE when the    */
/*           file is refused, or the picture or a buffer is not what the      */
/*           file needs.                                                      */
/*----------------------------------------------------------------------------*/
int JPEG_TryDecodeInto(IMG_strctBytes mbufData, int iOffset, int iLength,
    IMG_strctBuffer *imgIo, IMG_strctShorts mbufCoefficients, IMG_strctBytes mbufDecoded,
    IMG_strctBytes mbufPlanes, IMG_strctBytes mbufLines, IMG_strctUShorts mbufFast,
    IMG_strctShorts mbufFastAc, IMG_strctInts mbufCodes, IMG_strctBytes mbufValues,
    IMG_strctBytes mbufSizes, char sReason[])
{
    uint8_t *pData;
    int iDataLength;
    int16_t *pCoefficients;
    int iCoefficientsLength;
    uint8_t *pDecoded;
    int iDecodedLength;
    uint8_t *pPlanes;
    int iPlanesLength;
    uint8_t *pLines;
    int iLinesLength;
    uint16_t *pFast;
    int iFastLength;
    int16_t *pFastAc;
    int iFastAcLength;
    int *pCodes;
    int iCodesLength;
    uint8_t *pValues;
    int iValuesLength;
    uint8_t *pSizes;
    int iSizesLength;
    JPEGH_strctHeader *hdrFrame;
    JPEGS_strctScanHeader *schScan;
    JPEGHT_strctHuffmanTable *arrHuff[JPEG_MAX_HUFF_TABLES * 2];
    JPEGHT_strctHuffmanTable arrHuffRecords[JPEG_DECODE_HUFF_TABLES];
    JPEGTS_strctTableStore tsTables;
    uint32_t auMaxCodes[JPEG_DECODE_MAXCODE_WORDS];
    int aiDeltas[JPEG_DECODE_DELTA_INTS];
    int aiQuantRows[JPEG_DECODE_QUANT_INTS];
    JPEGH_strctHeader hdrRecord;
    JPEGC_strctComponent arrComponentRecords[JPEG_DECODE_COMPONENTS];
    JPEGC_strctComponent *arrComponentPointers[JPEG_DECODE_COMPONENTS];
    JPEGS_strctScanHeader schRecord;
    int aiScanVectors[JPEG_DECODE_SCAN_INTS];
    JPEGRS_strctResamplerState arrResamplerRecords[JPEG_MAX_COMPONENTS];
    JPEGRS_strctResamplerState *arrResamplers[JPEG_MAX_COMPONENTS];
    JPEGRS_strctResamplerState *rsNew;
    JPEGCS_strctCoefficientStore arrStores[JPEG_MAX_COMPONENTS];
    JPEGC_strctComponent *cmpUse;
    BYTER_strctReader brIn;
    int *arrQuant[JPEG_MAX_QUANT_TABLES];
    uint8_t *arrPlanes[JPEG_MAX_COMPONENTS];
    const uint8_t *arrRows[JPEG_MAX_COMPONENTS];
    int aiRowOffsets[JPEG_MAX_COMPONENTS];
    int aiPlaneRoom[JPEG_MAX_COMPONENTS];
    int64_t lPlane;
    int64_t lBlocks;
    int64_t lCoefficientsNeed;
    int64_t lDecodedNeed;
    int64_t lLinesNeed;
    int iCoefficientsAt;
    int iDecodedAt;
    int iLineBytes;
    int iChannels;
    int bRawRgb;
    int bResult;
    int iMarker;
    int iSourceIndex;
    int iTargetIndex;
    int x;
    int y;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pData               = mbufData.IMGBY_pData;
    iDataLength         = mbufData.IMGBY_iCount;
    pCoefficients       = mbufCoefficients.IMGSH_pData;
    iCoefficientsLength = mbufCoefficients.IMGSH_iCount;
    pDecoded            = mbufDecoded.IMGBY_pData;
    iDecodedLength      = mbufDecoded.IMGBY_iCount;
    pPlanes             = mbufPlanes.IMGBY_pData;
    iPlanesLength       = mbufPlanes.IMGBY_iCount;
    pLines              = mbufLines.IMGBY_pData;
    iLinesLength        = mbufLines.IMGBY_iCount;
    pFast               = mbufFast.IMGUS_pData;
    iFastLength         = mbufFast.IMGUS_iCount;
    pFastAc             = mbufFastAc.IMGSH_pData;
    iFastAcLength       = mbufFastAc.IMGSH_iCount;
    pCodes              = mbufCodes.IMGIN_pData;
    iCodesLength        = mbufCodes.IMGIN_iCount;
    pValues             = mbufValues.IMGBY_pData;
    iValuesLength       = mbufValues.IMGBY_iCount;
    pSizes              = mbufSizes.IMGBY_pData;
    iSizesLength        = mbufSizes.IMGBY_iCount;

    /* Every local owner and view starts empty, so any refusal below has     */
    /* one cleanup: the stores and resamplers borrow the caller's buffers    */
    /* and own nothing, the headers start null, and every table slot stays   */
    /* null until its segment defines it.                                    */
    hdrFrame = 0;
    schScan  = 0;
    bResult  = FALSE;
    memset(arrQuant, 0, sizeof(arrQuant));
    memset(arrHuff, 0, sizeof(arrHuff));
    memset(arrPlanes, 0, sizeof(arrPlanes));
    memset(arrResamplers, 0, sizeof(arrResamplers));
    memset(arrRows, 0, sizeof(arrRows));
    memset(aiRowOffsets, 0, sizeof(aiRowOffsets));
    memset(aiPlaneRoom, 0, sizeof(aiPlaneRoom));

    for (i = 0; i < JPEG_MAX_COMPONENTS; i++)
    {   /* One store and one resampler record per slot, empty. */
        JPEGCS_Init(&arrStores[i]);
        JPEGRS_Init(&arrResamplerRecords[i]);
    }

    /* No reason yet. */
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    if (imgIo == 0)
    {   /* No picture to decode into: the cover's words for a missing output. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: missing image output");
        goto JPEG_TryDecodeInto_cleanup;
    }

    if (pData == 0)
    {   /* No source bytes: refused. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: null source data");
        goto JPEG_TryDecodeInto_cleanup;
    }

    if (!IMGDEC_TryValidateWindow(IMG_Bytes(pData, iDataLength), iOffset, iLength, sReason))
    {   /* An offset or length that does not describe a real window. */
        goto JPEG_TryDecodeInto_cleanup;
    }

    if (pFast == 0 || iFastLength < JPEG_DECODE_FAST_ENTRIES ||
        pFastAc == 0 || iFastAcLength < JPEG_DECODE_FAST_ENTRIES ||
        pCodes == 0 || iCodesLength < JPEG_DECODE_CODE_INTS ||
        pValues == 0 || iValuesLength < JPEG_DECODE_VALUE_BYTES ||
        pSizes == 0 || iSizesLength < JPEG_DECODE_SIZE_BYTES)
    {   /* A table buffer missing or shorter than its fixed size: checked   */
        /* before the walk, since the first DHT builds over them.           */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES,
                       "JPEG: the table buffers need %d fast entries, %d fast-AC entries, %d codes, %d value bytes and %d size bytes",
                       JPEG_DECODE_FAST_ENTRIES, JPEG_DECODE_FAST_ENTRIES,
                       JPEG_DECODE_CODE_INTS, JPEG_DECODE_VALUE_BYTES, JPEG_DECODE_SIZE_BYTES);
        goto JPEG_TryDecodeInto_cleanup;
    }

    /* The table store the parsers build over: the caller's five buffers    */
    /* for the large arrays, this function's stack for the quantisation     */
    /* rows, the eight records and their two small per-length arrays, and   */
    /* for the frame header (its record, components and pointer array)      */
    /* and the scan header every SOS rebuilds (its record and vectors).     */
    memset(&tsTables, 0, sizeof(tsTables));
    tsTables.JPEGTS_piQuant       = aiQuantRows;
    tsTables.JPEGTS_pHuffman      = arrHuffRecords;
    tsTables.JPEGTS_pFast         = pFast;
    tsTables.JPEGTS_pFastAc       = pFastAc;
    tsTables.JPEGTS_piCode        = pCodes;
    tsTables.JPEGTS_pValues       = pValues;
    tsTables.JPEGTS_pSize         = pSizes;
    tsTables.JPEGTS_puMaxCode     = auMaxCodes;
    tsTables.JPEGTS_piDelta       = aiDeltas;
    tsTables.JPEGTS_pFrame        = &hdrRecord;
    tsTables.JPEGTS_pComponents   = arrComponentRecords;
    tsTables.JPEGTS_ppComponents  = arrComponentPointers;
    tsTables.JPEGTS_pScan         = &schRecord;
    tsTables.JPEGTS_piScanVectors = aiScanVectors;

    for (i = 0; i < JPEG_DECODE_HUFF_TABLES; i++)
    {   /* One Huffman record per slot, empty until its DHT builds it. */
        JPEGHT_Init(&arrHuffRecords[i]);
    }

    /* A reader over the window, for both walks and the entropy data; the   */
    /* parsers fill the four DQT and eight Huffman slots as they read,      */
    /* each over its run of the table store.                                */
    BYTER_Init(&brIn, IMG_Bytes(pData, iDataLength), iOffset, iLength);

    if (!JPEG_TryWalkToFrameHeader(&brIn, arrQuant, arrHuff, &tsTables, &hdrFrame, sReason))
    {   /* The file refused before its first scan, in the walk's words. */
        goto JPEG_TryDecodeInto_cleanup;
    }

    if (hdrFrame->JPEGH_iComponentCount != 1 &&
        hdrFrame->JPEGH_iComponentCount != JPEG_CMYK_COMPONENT_COUNT &&
        hdrFrame->JPEGH_iComponentCount != 3)
    {   /* A guard only: Jpeg_TryParseSof has refused every other count   */
        /* already.  One, three and four are grayscale, color, and CMYK   */
        /* or YCCK.                                                       */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: this file has %d components; only 1 (grayscale), 3 (color) and 4 (CMYK or YCCK) describe an image", hdrFrame->JPEGH_iComponentCount);
        goto JPEG_TryDecodeInto_cleanup;
    }

    /* The picture this file makes: one channel for grayscale, three for   */
    /* every color layout, 8-bit, the frame's own size.                    */
    if (hdrFrame->JPEGH_iComponentCount == 1)
    {   /* Grayscale. */
        iChannels = 1;
    }
    else
    {   /* Color, CMYK and YCCK all come out as RGB. */
        iChannels = 3;
    }

    if (!IMG_TryValidate(imgIo, sReason))
    {   /* Not a usable picture: its own validator's words. */
        goto JPEG_TryDecodeInto_cleanup;
    }

    if (imgIo->IMG_iWidth != hdrFrame->JPEGH_iWidth ||
        imgIo->IMG_iHeight != hdrFrame->JPEGH_iHeight ||
        imgIo->IMG_iChannels != iChannels || imgIo->IMG_iBitsPerSample != IMG_BITS_8)
    {   /* Not the file's shape: refused rather than decoded into a picture   */
        /* that would describe the pixels wrongly.                            */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES,
                       "JPEG: the output picture is %dx%d, %d channels, %d-bit; the file needs %dx%d, %d channels, 8-bit",
                       imgIo->IMG_iWidth, imgIo->IMG_iHeight, imgIo->IMG_iChannels,
                       imgIo->IMG_iBitsPerSample, hdrFrame->JPEGH_iWidth,
                       hdrFrame->JPEGH_iHeight, iChannels);
        goto JPEG_TryDecodeInto_cleanup;
    }

    /* What the buffers must hold, summed as JPEG_TryMeasureDecode sums   */
    /* it: every component's MCU-aligned blocks, and one expanded row     */
    /* each.  int64_t, so no sum can wrap before it is compared.          */
    lCoefficientsNeed = 0;
    lDecodedNeed      = 0;

    for (i = 0; i < hdrFrame->JPEGH_iComponentCount; i++)
    {   /* One frame component per iteration. */
        cmpUse  = hdrFrame->JPEGH_ppComponents[i];
        lBlocks = (int64_t)(hdrFrame->JPEGH_iMcuCountX * cmpUse->JPEGC_iHorizontalFactor) *
                  (int64_t)(hdrFrame->JPEGH_iMcuCountY * cmpUse->JPEGC_iVerticalFactor);
        lCoefficientsNeed = lCoefficientsNeed + (lBlocks * JPEG_BLOCK_SAMPLES);
        lDecodedNeed      = lDecodedNeed + lBlocks;
    }

    /* Each component's expanded row: the width plus the filter's slack. */
    iLineBytes = hdrFrame->JPEGH_iWidth + JPEG_LINE_BUFFER_SLACK;
    lLinesNeed = (int64_t)hdrFrame->JPEGH_iComponentCount * (int64_t)iLineBytes;

    if (pCoefficients == 0 || (int64_t)iCoefficientsLength < lCoefficientsNeed ||
        pDecoded == 0 || (int64_t)iDecodedLength < lDecodedNeed ||
        pPlanes == 0 || (int64_t)iPlanesLength < lCoefficientsNeed ||
        pLines == 0 || (int64_t)iLinesLength < lLinesNeed)
    {   /* A working buffer missing or shorter than the file needs; the   */
        /* planes hold one byte per coefficient sample.                   */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES,
                       "JPEG: the working buffers need %lld coefficients, %lld decoded bytes, %lld plane bytes and %lld row bytes",
                       (long long)lCoefficientsNeed, (long long)lDecodedNeed,
                       (long long)lCoefficientsNeed, (long long)lLinesNeed);
        goto JPEG_TryDecodeInto_cleanup;
    }

    /* Each component's share of the buffers, in frame order: its store      */
    /* borrows its run of coefficients and decoded bytes (owning nothing),   */
    /* and its plane its run of plane bytes.                                 */
    iCoefficientsAt = 0;
    iDecodedAt      = 0;

    for (i = 0; i < hdrFrame->JPEGH_iComponentCount; i++)
    {   /* One frame component per iteration. */
        cmpUse  = hdrFrame->JPEGH_ppComponents[i];
        lBlocks = (int64_t)(hdrFrame->JPEGH_iMcuCountX * cmpUse->JPEGC_iHorizontalFactor) *
                  (int64_t)(hdrFrame->JPEGH_iMcuCountY * cmpUse->JPEGC_iVerticalFactor);

        /* The store over the caller's runs, lent, not owned. */
        arrStores[i].JPEGCS_pCoefficients       = &pCoefficients[iCoefficientsAt];
        arrStores[i].JPEGCS_iCoefficientsLength = (int)(lBlocks * JPEG_BLOCK_SAMPLES);
        arrStores[i].JPEGCS_pDecoded            = &pDecoded[iDecodedAt];
        arrStores[i].JPEGCS_iDecodedLength      = (int)lBlocks;
        arrStores[i].JPEGCS_bOwnStorage         = FALSE;

        /* The plane's run: one byte per coefficient sample of the store. */
        arrPlanes[i]   = &pPlanes[iCoefficientsAt];
        aiPlaneRoom[i] = (int)(lBlocks * JPEG_BLOCK_SAMPLES);

        /* The next component's runs start after this one's. */
        iCoefficientsAt = iCoefficientsAt + (int)(lBlocks * JPEG_BLOCK_SAMPLES);
        iDecodedAt      = iDecodedAt + (int)lBlocks;
    }

    if (!JPEG_TryWalkToScan(&brIn, hdrFrame, arrQuant, arrHuff, &tsTables, &schScan, sReason))
    {   /* No usable scan header. */
        goto JPEG_TryDecodeInto_cleanup;
    }

    if (hdrFrame->JPEGH_bProgressive)
    {   /* PROGRESSIVE: several scans refine the same stores, and            */
        /* dequantisation waits until the last of them has been read; the    */
        /* stores then end as the baseline walk leaves them, so everything   */
        /* below is shared between the two.                                  */
        if (!JPEG_TryDecodeProgressiveFrame(&brIn, hdrFrame, schScan, arrQuant,
                                            arrHuff, &tsTables, arrStores, sReason))
        {   /* The scans were refused. */
            goto JPEG_TryDecodeInto_cleanup;
        }
    }
    else
    {   /* BASELINE: each scan dequantised as it is decoded -- the first   */
        /* here, then any later ones a component still needs.              */
        if (!JPEG_TryDecodeScanBlocks(&brIn, hdrFrame, schScan, arrQuant, arrHuff,
                                      arrStores, &iMarker, sReason))
        {   /* The entropy-coded data was refused. */
            goto JPEG_TryDecodeInto_cleanup;
        }

        if (!JPEG_TryReadLaterScans(&brIn, hdrFrame, arrQuant, arrHuff, &tsTables, iMarker,
                                    arrStores, sReason))
        {   /* A later scan, or a segment between scans, was refused. */
            goto JPEG_TryDecodeInto_cleanup;
        }
    }

    /* One block-aligned sample plane per component, each sized from its   */
    /* store's OWN grid -- with subsampling the grids differ.              */
    for (i = 0; i < hdrFrame->JPEGH_iComponentCount; i++)
    {   /* One component per iteration. */
        if (!arrStores[i].JPEGCS_bHave)
        {   /* A component no scan of the file carried. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: component %d was never coded by any scan", i);
            goto JPEG_TryDecodeInto_cleanup;
        }

        /* The plane's samples for the supplying scan's grid, which never   */
        /* passes the component's MCU-aligned room the plane run holds.     */
        lPlane = (int64_t)(arrStores[i].JPEGCS_iBlocksX * 8) *
                 (int64_t)(arrStores[i].JPEGCS_iBlocksY * 8);

        if (lPlane > (int64_t)aiPlaneRoom[i])
        {   /* A guard only: a scan's grid is never wider than the room. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not build component plane %d", i);
            goto JPEG_TryDecodeInto_cleanup;
        }

        /* Cleared first: a block no scan decoded leaves its rectangle at   */
        /* zero, and the caller's run may hold an earlier picture.          */
        memset(arrPlanes[i], 0, (size_t)lPlane);

        /* The inverse transform of every decoded block, into that plane. */
        if (!Jpeg_BuildComponentPlane(&arrStores[i], IMG_Bytes(arrPlanes[i], (int)lPlane)))
        {   /* A guard only: the plane was sized and checked just above. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not build component plane %d", i);
            goto JPEG_TryDecodeInto_cleanup;
        }
    }

    /* ONE RESAMPLER WALK PER COMPONENT, at every layout -- at 4:4:4 every   */
    /* factor is one and every resampler a no-op, but one code path for      */
    /* every layout is worth more than the instructions a special case       */
    /* would save.  The records are this function's own, on its stack,       */
    /* and each expanded row borrows its run of the caller's row buffer.     */
    for (i = 0; i < hdrFrame->JPEGH_iComponentCount; i++)
    {   /* One component per iteration. */
        cmpUse = hdrFrame->JPEGH_ppComponents[i];
        rsNew  = &arrResamplerRecords[i];

        /* The expansion factors; Jpeg_TryParseSof proved they divide. */
        rsNew->JPEGRS_iHs = hdrFrame->JPEGH_iMaxHorizontalFactor / cmpUse->JPEGC_iHorizontalFactor;
        rsNew->JPEGRS_iVs = hdrFrame->JPEGH_iMaxVerticalFactor / cmpUse->JPEGC_iVerticalFactor;

        /* The component's OWN size, the image's scaled down by the        */
        /* expansion and rounded UP -- a half-resolution plane of an odd   */
        /* width still needs the odd sample.                               */
        rsNew->JPEGRS_iWidthLores  = (hdrFrame->JPEGH_iWidth + rsNew->JPEGRS_iHs - 1) / rsNew->JPEGRS_iHs;
        rsNew->JPEGRS_iHeightLores = (hdrFrame->JPEGH_iHeight + rsNew->JPEGRS_iVs - 1) / rsNew->JPEGRS_iVs;

        /* The plane's own row width, and the filter for the ratios. */
        rsNew->JPEGRS_iStride = arrStores[i].JPEGCS_iBlocksX * 8;
        rsNew->JPEGRS_iKind   = Jpeg_ResamplerKindFor(rsNew->JPEGRS_iHs, rsNew->JPEGRS_iVs);

        /* The phase starts HALFWAY, not at zero -- see the note on   */
        /* JPEGRS_strctResamplerState for why.                        */
        rsNew->JPEGRS_iYStep = rsNew->JPEGRS_iVs >> 1;
        rsNew->JPEGRS_iYPos  = 0;
        rsNew->JPEGRS_iLine0 = 0;
        rsNew->JPEGRS_iLine1 = 0;

        /* The expanded row, the width plus slack because a factor-four    */
        /* filter writes up to three samples past the visible width: the   */
        /* caller's run, lent.                                             */
        rsNew->JPEGRS_pLineBuffer       = &pLines[i * iLineBytes];
        rsNew->JPEGRS_iLineBufferLength = iLineBytes;
        rsNew->JPEGRS_bOwnLineBuffer    = FALSE;

        /* This component's walk is ready. */
        arrResamplers[i] = rsNew;
    }

    /* Settled once, before the row loop, because it depends only on the   */
    /* frame header.                                                       */
    bRawRgb = Jpeg_IsRawRgb(hdrFrame);

    for (y = 0; y < hdrFrame->JPEGH_iHeight; y++)
    {   /* One OUTPUT row per iteration. */
        for (i = 0; i < hdrFrame->JPEGH_iComponentCount; i++)
        {   /* Expand each component's contribution to this row. */
            arrRows[i] = Jpeg_ResampleOneRow(arrResamplers[i], arrPlanes[i], &aiRowOffsets[i]);

            if (arrRows[i] == 0)
            {   /* A row the resampler refused stops the decode before the   */
                /* color conversion reads it.                                */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: invalid expanded row for component %d", i);
                goto JPEG_TryDecodeInto_cleanup;
            }
        }

        if (hdrFrame->JPEGH_iComponentCount == 1)
        {   /* Copy the expanded luma row, cropped to the image's width --   */
            /* the surplus the block alignment and the expansion added       */
            /* both stop here.                                               */
            iSourceIndex = aiRowOffsets[0];
            iTargetIndex = y * hdrFrame->JPEGH_iWidth;

            for (x = 0; x < hdrFrame->JPEGH_iWidth; x++)
            {   /* One sample per iteration. */
                imgIo->IMG_pSamples8[iTargetIndex + x] = arrRows[0][iSourceIndex + x];
            }
        }
        else if (hdrFrame->JPEGH_iComponentCount == JPEG_CMYK_COMPONENT_COUNT)
        {   /* FOUR COMPONENTS: CMYK or YCCK, told apart by the Adobe APP14   */
            /* transform; both come out as three-channel RGB.                 */
            if (hdrFrame->JPEGH_iAdobeTransform == JPEG_ADOBE_TRANSFORM_YCCK)
            {   /* YCCK: undo the YCbCr step, then the ink. */
                Jpeg_YcckToRgbRowAt(arrRows[0], aiRowOffsets[0], arrRows[1], aiRowOffsets[1],
                                    arrRows[2], aiRowOffsets[2], arrRows[3], aiRowOffsets[3],
                                    imgIo->IMG_pSamples8, y * hdrFrame->JPEGH_iWidth * 3,
                                    hdrFrame->JPEGH_iWidth);
            }
            else
            {   /* CMYK: transform 0, an absent APP14, and any other code,   */
                /* this codec applying no YCCK transform except for 2 (the   */
                /* file header's third deviation).                           */
                Jpeg_CmykToRgbRowAt(arrRows[0], aiRowOffsets[0], arrRows[1], aiRowOffsets[1],
                                    arrRows[2], aiRowOffsets[2], arrRows[3], aiRowOffsets[3],
                                    imgIo->IMG_pSamples8, y * hdrFrame->JPEGH_iWidth * 3,
                                    hdrFrame->JPEGH_iWidth);
            }
        }
        else if (bRawRgb)
        {   /* THREE COMPONENTS THAT ARE ALREADY RGB: interleave and crop,   */
            /* with no transform whatever.                                   */
            Jpeg_CopyRgbRowAt(arrRows[0], aiRowOffsets[0], arrRows[1], aiRowOffsets[1],
                              arrRows[2], aiRowOffsets[2], imgIo->IMG_pSamples8,
                              y * hdrFrame->JPEGH_iWidth * 3, hdrFrame->JPEGH_iWidth);
        }
        else
        {   /* YCbCr to RGB, cropping in the same pass: the conversion is   */
            /* told the IMAGE's width, not the planes'.                     */
            Jpeg_YCbCrToRgbRowAt(arrRows[0], aiRowOffsets[0], arrRows[1], aiRowOffsets[1],
                                 arrRows[2], aiRowOffsets[2], imgIo->IMG_pSamples8,
                                 y * hdrFrame->JPEGH_iWidth * 3, hdrFrame->JPEGH_iWidth);
        }
    }

    /* Every row of the picture written. */
    bResult = TRUE;

JPEG_TryDecodeInto_cleanup:
    /* The resampler records and the stores borrow the caller's buffers and   */
    /* own nothing; releasing them only clears the views.                     */
    for (i = 0; i < JPEG_MAX_COMPONENTS; i++)
    {   /* One resampler view per slot, including untouched ones. */
        JPEGRS_Release(&arrResamplers[i]);
    }

    /* The stores, then the two headers -- the store's records on this   */
    /* stack, so their releases only clear the views.                    */
    JPEG_ReleaseScanBlocks(arrStores, JPEG_MAX_COMPONENTS);
    JPEGS_Release(&schScan);
    JPEGH_Release(&hdrFrame);

    /* The quantisation slots point at rows on this stack, so there is      */
    /* nothing to free; each Huffman slot is a store record over the        */
    /* caller's buffers, its arrays not its own, so a release only clears   */
    /* the view.                                                            */
    for (i = 0; i < (JPEG_MAX_HUFF_TABLES * 2); i++)
    {   /* One optional DC/AC table supplied by DHT. */
        JPEGHT_Release(&arrHuff[i]);
    }

    /* The picture holds the image, or the refusal's reason is set. */
    return(bResult);
}

/*----------------------------------------------------------------------------*/
/* JPEG_TryDecode:                                                            */
/*                                                                            */
/* THE PUBLIC DECODE ENTRY POINT.                                             */
/* Decodes a JPEG into an IMG_strctBuffer: baseline or progressive,           */
/* grayscale or color, 4:4:4, 4:2:2, 4:2:0 and 4:1:1, plus the                */
/* four-component corners -- CMYK and YCCK behind an Adobe APP14, and         */
/* the raw-RGB case whose component ids are 'R', 'G' and 'B'.                 */
/*                                                                            */
/* A FILE IT CANNOT HANDLE IS REFUSED with a reason saying so, never          */
/* decoded approximately -- a half-supported color transform produces a       */
/* plausible picture in the wrong colors, which is worse than an honest       */
/* refusal.  A file it can handle that simply stops early -- a progressive    */
/* one short of its last scans, or a scan cut short at a marker -- decodes    */
/* as far as it goes, so its picture can hold zero or unrefined samples.      */
/* A baseline file's components may come in several scans, which are read     */
/* until every component has its blocks; the rest of the file is not          */
/* inspected.  Four components are read as CMYK unless the Adobe marker       */
/* says transform 2 (YCCK), as Adobe's note has them, where stb reads an      */
/* absent marker and any code but 0 and 2 as YCbCr (the file header's third   */
/* deviation).                                                                */
/*                                                                            */
/* THE ALLOCATING FORM of JPEG_TryMeasureDecode and JPEG_TryDecodeInto: it    */
/* measures the file, makes the picture and the working buffers the Into      */
/* needs, decodes into them and hands back the picture, the buffers freed     */
/* before the return.  A caller decoding many files makes the buffers once    */
/* and calls the two directly.                                                */
/*                                                                            */
/* Arguments:                                                                 */
/*     mbufData  : The file's bytes; a null buffer is refused.                */
/*     iOffset   : Index of the first byte of the JPEG.                       */
/*     iLength   : How many bytes the JPEG occupies.                          */
/*     ppImgOut  : Receives the decoded image, 0 on failure.  A null pointer  */
/*                 is refused.                                                */
/*     sReason   : "" on success, else why the decode was refused.            */
/*                                                                            */
/* Returns:                                                                   */
/*     int       : TRUE when an image was produced.                           */
/*----------------------------------------------------------------------------*/
int JPEG_TryDecode(IMG_strctBytes mbufData, int iOffset, int iLength,
    IMG_strctBuffer **ppImgOut, char sReason[])
{
    IMG_strctBuffer *imgNew;
    int16_t *pCoefficients;
    uint8_t *pDecoded;
    uint8_t *pPlanes;
    uint8_t *pLines;
    uint16_t *pFast;
    int16_t *pFastAc;
    int *pCodes;
    uint8_t *pValues;
    uint8_t *pSizes;
    int iWidth;
    int iHeight;
    int iChannels;
    int iCoefficients;
    int iDecoded;
    int iPlaneBytes;
    int iLineBytes;
    int bResult;

    /* All local owners start empty, so even an early refusal has one cleanup. */
    imgNew        = 0;
    pCoefficients = 0;
    pDecoded      = 0;
    pPlanes       = 0;
    pLines        = 0;
    pFast         = 0;
    pFastAc       = 0;
    pCodes        = 0;
    pValues       = 0;
    pSizes        = 0;
    bResult       = FALSE;

    if (ppImgOut == 0)
    {   /* Nowhere to put the picture: refused. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: missing image output");
        goto JPEG_TryDecode_error_cleanup;
    }

    /* Fail closed: no image unless the decode below reaches its end. */
    (*ppImgOut)  = 0;
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    /* The picture's shape and every working size, from the frame header;   */
    /* its refusals are the decode's own up to there, in its words -- a     */
    /* null source, a bad window, a refused frame or component count.       */
    if (!JPEG_TryMeasureDecode(mbufData, iOffset, iLength, &iWidth, &iHeight, &iChannels,
                               &iCoefficients, &iDecoded, &iPlaneBytes, &iLineBytes, sReason))
    {   /* Refused before the first scan. */
        goto JPEG_TryDecode_error_cleanup;
    }

    /* The working buffers, each made once for this call at the size the   */
    /* measure gave and each refused in its own words: the coefficients    */
    /* (the coefficient blocks), their decoded bytes (the block grid),     */
    /* the planes and the expanded rows.                                   */
    pCoefficients = calloc((size_t)iCoefficients, sizeof(*pCoefficients));

    if (pCoefficients == 0)
    {   /* No memory for the coefficient blocks. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not allocate coefficient block");
        goto JPEG_TryDecode_error_cleanup;
    }

    /* The decoded bytes, one per block slot. */
    pDecoded = calloc((size_t)iDecoded, sizeof(*pDecoded));

    if (pDecoded == 0)
    {   /* No memory for the block grid. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not allocate component block grid");
        goto JPEG_TryDecode_error_cleanup;
    }

    /* The planes, every component's in one buffer. */
    pPlanes = malloc((size_t)iPlaneBytes);

    if (pPlanes == 0)
    {   /* No memory for the planes: the plane sentence, naming the first   */
        /* component and every plane's samples together.                    */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: component %d's plane needs %lld samples, more memory than is available", 0, (long long)iPlaneBytes);
        goto JPEG_TryDecode_error_cleanup;
    }

    /* The expanded rows, one per component. */
    pLines = malloc((size_t)iLineBytes);

    if (pLines == 0)
    {   /* No memory for the expanded rows. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not allocate expanded row scratch");
        goto JPEG_TryDecode_error_cleanup;
    }

    /* The Huffman tables' arrays, each at its fixed size whatever the      */
    /* file: the four a table's build makes, refused in the build's own     */
    /* words, then the AC accelerator in its.  (The quantisation rows and   */
    /* the records are on the Into's stack.)                                */
    pFast   = malloc((size_t)JPEG_DECODE_FAST_ENTRIES * sizeof(*pFast));
    pCodes  = malloc((size_t)JPEG_DECODE_CODE_INTS * sizeof(*pCodes));
    pValues = malloc((size_t)JPEG_DECODE_VALUE_BYTES);
    pSizes  = malloc((size_t)JPEG_DECODE_SIZE_BYTES);

    if (pFast == 0 || pCodes == 0 || pValues == 0 || pSizes == 0)
    {   /* No memory for the tables' arrays. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not allocate Huffman table arrays");
        goto JPEG_TryDecode_error_cleanup;
    }

    /* The AC tables' fast-AC lookups. */
    pFastAc = malloc((size_t)JPEG_DECODE_FAST_ENTRIES * sizeof(*pFastAc));

    if (pFastAc == 0)
    {   /* No memory for the accelerator. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not allocate DHT AC accelerator");
        goto JPEG_TryDecode_error_cleanup;
    }

    /* The picture, in IMG_TryAllocate's own refusal words. */
    if (!IMG_TryAllocate(iWidth, iHeight, iChannels, 8, &imgNew, sReason))
    {   /* A picture that cannot be made: IMG_TryAllocate's reason stands. */
        goto JPEG_TryDecode_error_cleanup;
    }

    /* The decode itself, into the picture with the buffers just made. */
    if (!JPEG_TryDecodeInto(mbufData, iOffset, iLength, imgNew,
                            IMG_Shorts(pCoefficients, iCoefficients),
                            IMG_Bytes(pDecoded, iDecoded), IMG_Bytes(pPlanes, iPlaneBytes),
                            IMG_Bytes(pLines, iLineBytes),
                            IMG_UShorts(pFast, JPEG_DECODE_FAST_ENTRIES),
                            IMG_Shorts(pFastAc, JPEG_DECODE_FAST_ENTRIES),
                            IMG_Ints(pCodes, JPEG_DECODE_CODE_INTS),
                            IMG_Bytes(pValues, JPEG_DECODE_VALUE_BYTES),
                            IMG_Bytes(pSizes, JPEG_DECODE_SIZE_BYTES), sReason))
    {   /* The file was refused: the Into's reason stands. */
        goto JPEG_TryDecode_error_cleanup;
    }

    /* Handed to the caller only now that every row is written. */
    (*ppImgOut) = imgNew;
    imgNew = 0;

    /* An image cropped to the size the frame header declared: one   */
    /* channel for grayscale, three for color, at supported          */
    /* subsampling.                                                  */
    bResult = TRUE;

JPEG_TryDecode_error_cleanup:
    /* The working buffers were this call's alone; a picture not handed   */
    /* over goes too.                                                     */
    free(pCoefficients);
    free(pDecoded);
    free(pPlanes);
    free(pLines);
    free(pFast);
    free(pFastAc);
    free(pCodes);
    free(pValues);
    free(pSizes);
    IMG_Release(&imgNew);

    /* TRUE with the picture handed over, or FALSE with the output 0. */
    return(bResult);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_TryParseDri:                                                          */
/*                                                                            */
/* Parses a DRI segment: how many MCUs pass between restart markers.          */
/*                                                                            */
/* A restart interval gives a decoder a place to resynchronise, at            */
/* the cost of a two-byte marker every N MCUs.  Zero means the                */
/* mechanism is off, which is also what a file with no DRI at all             */
/* means.                                                                     */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo     : Reader positioned at the payload.                           */
/*     iLength  : Payload length in bytes; must be exactly 2.                 */
/*     hdrIo    : Header to record the interval in.                           */
/*     sReason  : Receives "" or what was malformed.                          */
/*                                                                            */
/* Returns:                                                                   */
/*     int      : TRUE when the interval was read; FALSE when the payload is  */
/*                not exactly 2 bytes or ends early.                          */
/*----------------------------------------------------------------------------*/
static int Jpeg_TryParseDri(BYTER_strctReader *brIo, int iLength, JPEGH_strctHeader *hdrIo,
    char sReason[])
{
    int iInterval;

    /* Stays "" unless a refusal below replaces it. */
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    if (iLength != 2)
    {   /* DRI's payload is one 16-bit count and nothing else. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: DRI has a %d byte payload, but the restart interval is exactly 2 bytes", iLength);
        return(FALSE);
    }

    if (!BYTER_TryReadU16BE(brIo, &iInterval))
    {   /* The length said it was there. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: DRI ended before its interval");
        return(FALSE);
    }

    /* A later DRI simply replaces an earlier one. */
    hdrIo->JPEGH_iRestartInterval = iInterval;

    /* Recorded; the entropy decoder is what acts on it. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_TryParseApp:                                                          */
/*                                                                            */
/* Handles one application segment: notes the two this library cares          */
/* about and skips the rest whole.                                            */
/*                                                                            */
/* APP0 "JFIF" AND APP14 "Adobe" ARE THE TWO USED FOR COLOR SELECTION, and    */
/* between them they answer one question: what do the three                   */
/* components MEAN?  A JFIF file is read as YCbCr unless its                  */
/* components are named R, G and B, as stb reads it.  An Adobe file           */
/* says so explicitly in its transform byte, and Jpeg_IsRawRgb acts           */
/* on the two together.  The color paths act on this; the header              */
/* reader only records it.                                                    */
/*                                                                            */
/* THE TAG IS CHECKED, NOT ASSUMED, as treating any APP0 as JFIF              */
/* would mislabel the color space of a file using it for something            */
/* else.                                                                      */
/*                                                                            */
/* Arguments:                                                                 */
/*     brIo     : Reader positioned at the payload.                           */
/*     iMarker  : Which APPn this is.                                         */
/*     iLength  : Payload length in bytes.                                    */
/*     hdrIo    : Header to record the findings in.                           */
/*     sReason  : Receives "" or what was malformed.                          */
/*                                                                            */
/* Returns:                                                                   */
/*     int      : TRUE when the segment was consumed; FALSE when it ends      */
/*                early or its identifier cannot be copied.                   */
/*----------------------------------------------------------------------------*/
static int Jpeg_TryParseApp(BYTER_strctReader *brIo, int iMarker, int iLength,
    JPEGH_strctHeader *hdrIo, char sReason[])
{
    uint8_t *pTag;
    int bResult;
    int iLeft;
    int iValue;

    /* No identifier copied yet; the cleanup frees one made below. */
    pTag = 0;
    bResult = FALSE;

    /* The whole payload is still to read. */
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");
    iLeft   = iLength;

    if (iMarker == JPEG_MARKER_APP0 && iLeft >= 5)
    {   /* Possibly JFIF. Five bytes: 'J' 'F' 'I' 'F' and a NUL. */
        if (!BYTER_TryReadBytes(brIo, 5, &pTag))
        {   /* The length said they were there. */
            if (BYTER_Remaining(brIo) >= 5)
            {   /* Enough bytes remain, so the copy failed for memory. */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not allocate APP0 identifier");
            }
            else
            {   /* Too few bytes left: the segment ends in its identifier. */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: APP0 ended inside its identifier");
            }
            goto Jpeg_TryParseApp_error_cleanup;
        }

        /* Those five are spent whatever they turn out to say. */
        iLeft = iLeft - 5;

        if (pTag[0] == (uint8_t)'J' && pTag[1] == (uint8_t)'F' &&
            pTag[2] == (uint8_t)'I' && pTag[3] == (uint8_t)'F' && pTag[4] == 0)
        {   /* A real JFIF header, which makes a three-component file   */
            /* YCbCr unless its components are literally named 'R',     */
            /* 'G' and 'B' (the color section says which wins).         */
            hdrIo->JPEGH_bHasJfif = TRUE;
        }
    }
    else if (iMarker == JPEG_MARKER_APP14 && iLeft >= 12)
    {   /* Possibly Adobe, twelve bytes: the five-byte identifier and the   */
        /* version's high byte, which must be zero here (stb reads those    */
        /* six as one tag ending in a zero); then the version's low byte,   */
        /* the two flag words and the transform.                            */
        if (!BYTER_TryReadBytes(brIo, 6, &pTag))
        {   /* The length said they were there. */
            if (BYTER_Remaining(brIo) >= 6)
            {   /* Enough bytes remain, so the copy failed for memory. */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not allocate APP14 identifier");
            }
            else
            {   /* Too few bytes left: the segment ends in its identifier. */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: APP14 ended inside its identifier");
            }
            goto Jpeg_TryParseApp_error_cleanup;
        }

        /* Those six are spent whatever they turn out to say. */
        iLeft = iLeft - 6;

        if (pTag[0] == (uint8_t)'A' && pTag[1] == (uint8_t)'d' &&
            pTag[2] == (uint8_t)'o' && pTag[3] == (uint8_t)'b' &&
            pTag[4] == (uint8_t)'e' && pTag[5] == 0)
        {   /* A real Adobe marker. Step over the remaining version byte and   */
            /* the two flag words to reach the transform byte.                 */
            if (!BYTER_TrySkip(brIo, 5) || !BYTER_TryReadU8(brIo, &iValue))
            {   /* The length said they were there. */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: APP14 ended inside its Adobe payload");
                goto Jpeg_TryParseApp_error_cleanup;
            }

            /* The five skipped and the transform byte, which is kept. */
            iLeft = iLeft - 6;
            hdrIo->JPEGH_iAdobeTransform = iValue;
        }
    }

    /* Whatever the segment still holds is of no interest. */
    bResult = Jpeg_TrySkipSegmentBody(brIo, iLeft, iMarker, sReason);

Jpeg_TryParseApp_error_cleanup:
    /* The identifier copy, if one was made, is freed: the header keeps   */
    /* only what was recorded from it.                                    */
    free(pTag);

    /* TRUE with the segment consumed, or FALSE with the reason set. */
    return(bResult);
}

/*----------------------------------------------------------------------------*/
/* JPEG_IsStartOfFrame:                                                       */
/*                                                                            */
/* Whether a marker opens a frame this library can decode.                    */
/*                                                                            */
/* Arguments:                                                                 */
/*     iMarker  : A marker's second byte.                                     */
/*                                                                            */
/* Returns:                                                                   */
/*     int     : TRUE for SOF0, SOF1 and SOF2; FALSE for any other marker.    */
/*----------------------------------------------------------------------------*/
int JPEG_IsStartOfFrame(int iMarker)
{
    /* The three Huffman-coded DCT frames: baseline, extended           */
    /* sequential and progressive.  stb treats extended sequential as   */
    /* it treats baseline, and so does this; Jpeg_TryParseSof refuses   */
    /* any precision but 8.                                             */
    return(iMarker == JPEG_MARKER_SOF0 || iMarker == JPEG_MARKER_SOF1 ||
           iMarker == JPEG_MARKER_SOF2);
}

/*----------------------------------------------------------------------------*/
/* JPEG_IsUnsupportedFrame:                                                   */
/*                                                                            */
/* Whether a marker opens a frame this library will NOT decode.               */
/*                                                                            */
/* THE RANGE IS THE POINT.  Markers 0xC0 to 0xCF are frame markers            */
/* except for three carve-outs -- DHT at 0xC4, a reserved value at            */
/* 0xC8, and DAC at 0xCC -- so anything else in that range that is            */
/* not one of the three supported frames is a frame using lossless,           */
/* differential or arithmetic coding.  Testing the range rather than          */
/* listing ten values means a frame type nobody here has heard of             */
/* is still refused as a frame rather than skipped as an unknown              */
/* segment, which is the safe direction to be wrong in.                       */
/*                                                                            */
/* Arguments:                                                                 */
/*     iMarker  : A marker's second byte.                                     */
/*                                                                            */
/* Returns:                                                                   */
/*     int     : TRUE for a frame marker this library refuses; FALSE          */
/*               otherwise.                                                   */
/*----------------------------------------------------------------------------*/
int JPEG_IsUnsupportedFrame(int iMarker)
{
    if (iMarker < 0xC0 || iMarker > 0xCF)
    {   /* Outside the frame-marker range entirely. */
        return(FALSE);
    }

    if (JPEG_IsStartOfFrame(iMarker))
    {   /* One of the three this library reads. */
        return(FALSE);
    }

    if (iMarker == JPEG_MARKER_DHT || iMarker == JPEG_MARKER_DAC || iMarker == 0xC8)
    {   /* The three carve-outs in the range. DAC is refused, but by   */
        /* its own branch and with its own reason, because "an         */
        /* unsupported frame" would be a lie about what it is.         */
        return(FALSE);
    }

    /* A lossless, differential or arithmetic frame. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* JPEG_IsRestart:                                                            */
/*                                                                            */
/* Whether a marker is one of the eight restart markers.                      */
/*                                                                            */
/* Arguments:                                                                 */
/*     iMarker  : A marker's second byte.                                     */
/*                                                                            */
/* Returns:                                                                   */
/*     int     : TRUE for RST0 through RST7; FALSE for any other marker.      */
/*----------------------------------------------------------------------------*/
int JPEG_IsRestart(int iMarker)
{
    /* Eight consecutive values, and the low three bits are the   */
    /* restart's sequence number modulo eight.                    */
    return(iMarker >= JPEG_MARKER_RST0 && iMarker <= JPEG_MARKER_RST7);
}

/*------------------------------------------------------------------------------*/
/* JPEG_MarkerToText:                                                           */
/*                                                                              */
/* A marker's conventional name, for a reason string.                           */
/*                                                                              */
/* A REFUSAL NAMING A MARKER GOES THROUGH HERE, because "marker 0xC3            */
/* is not supported" sends the reader to a table and "SOF3 (lossless)           */
/* frames are not supported" does not.  The hex is what a value with            */
/* no name gets.  The name is written into the caller's storage.                */
/*                                                                              */
/* Arguments:                                                                   */
/*     iMarker   : A marker's second byte, or JPEG_MARKER_NONE.                 */
/*     sTextOut  : Caller storage that receives the name, always terminated     */
/*                 (cut short if it does not fit).                              */
/*     iTextSize : Bytes sTextOut can hold, the terminator included.            */
/*                                                                              */
/* Returns:                                                                     */
/*     char *    : sTextOut, holding the name; null when sTextOut is null or    */
/*                 iTextSize is below one (a size of one holds only the         */
/*                 terminator).                                                 */
/*------------------------------------------------------------------------------*/
char * JPEG_MarkerToText(int iMarker, char sTextOut[], int iTextSize)
{
    if (sTextOut == 0 || iTextSize < 1)
    {   /* Nowhere to write the name: null. */
        return(0);
    }

    if (iMarker == JPEG_MARKER_NONE)
    {   /* Not a marker at all. */
        Jpeg_SetReason(sTextOut, iTextSize, "no marker");
        return(sTextOut);
    }

    if (iMarker == JPEG_MARKER_SOI)
    {   /* Start of image. */
        Jpeg_SetReason(sTextOut, iTextSize, "SOI");
        return(sTextOut);
    }

    if (iMarker == JPEG_MARKER_EOI)
    {   /* End of image. */
        Jpeg_SetReason(sTextOut, iTextSize, "EOI");
        return(sTextOut);
    }

    if (iMarker == JPEG_MARKER_SOS)
    {   /* Start of scan. */
        Jpeg_SetReason(sTextOut, iTextSize, "SOS");
        return(sTextOut);
    }

    if (iMarker == JPEG_MARKER_DQT)
    {   /* Quantisation tables. */
        Jpeg_SetReason(sTextOut, iTextSize, "DQT");
        return(sTextOut);
    }

    if (iMarker == JPEG_MARKER_DHT)
    {   /* Huffman tables. */
        Jpeg_SetReason(sTextOut, iTextSize, "DHT");
        return(sTextOut);
    }

    if (iMarker == JPEG_MARKER_DRI)
    {   /* Restart interval. */
        Jpeg_SetReason(sTextOut, iTextSize, "DRI");
        return(sTextOut);
    }

    if (iMarker == JPEG_MARKER_DNL)
    {   /* Deferred height. */
        Jpeg_SetReason(sTextOut, iTextSize, "DNL");
        return(sTextOut);
    }

    if (iMarker == JPEG_MARKER_DAC)
    {   /* Arithmetic conditioning, which is why the name says so. */
        Jpeg_SetReason(sTextOut, iTextSize, "DAC (arithmetic coding)");
        return(sTextOut);
    }

    if (iMarker == JPEG_MARKER_COM)
    {   /* Comment. */
        Jpeg_SetReason(sTextOut, iTextSize, "COM");
        return(sTextOut);
    }

    if (iMarker == JPEG_MARKER_TEM)
    {   /* Temporary private use. */
        Jpeg_SetReason(sTextOut, iTextSize, "TEM");
        return(sTextOut);
    }

    if (iMarker == JPEG_MARKER_SOF0)
    {   /* A frame this library reads. */
        Jpeg_SetReason(sTextOut, iTextSize, "SOF0 (baseline)");
        return(sTextOut);
    }

    if (iMarker == JPEG_MARKER_SOF1)
    {   /* A frame this library reads. */
        Jpeg_SetReason(sTextOut, iTextSize, "SOF1 (extended sequential)");
        return(sTextOut);
    }

    if (iMarker == JPEG_MARKER_SOF2)
    {   /* A frame this library reads. */
        Jpeg_SetReason(sTextOut, iTextSize, "SOF2 (progressive)");
        return(sTextOut);
    }

    if (JPEG_IsRestart(iMarker))
    {   /* One of eight; the low bits give which. */
        Jpeg_SetReason(sTextOut, iTextSize, "RST%d", iMarker - JPEG_MARKER_RST0);
        return(sTextOut);
    }

    if (iMarker >= JPEG_MARKER_APP0 && iMarker <= JPEG_MARKER_APP15)
    {   /* One of sixteen. */
        Jpeg_SetReason(sTextOut, iTextSize, "APP%d", iMarker - JPEG_MARKER_APP0);
        return(sTextOut);
    }

    if (iMarker == 0xC3)
    {   /* A frame JPEG_IsUnsupportedFrame refuses, as all ten here are. */
        Jpeg_SetReason(sTextOut, iTextSize, "SOF3 (lossless)");
        return(sTextOut);
    }

    if (iMarker == 0xC5)
    {   /* Differential, sequential. */
        Jpeg_SetReason(sTextOut, iTextSize, "SOF5 (differential sequential)");
        return(sTextOut);
    }

    if (iMarker == 0xC6)
    {   /* Differential, progressive. */
        Jpeg_SetReason(sTextOut, iTextSize, "SOF6 (differential progressive)");
        return(sTextOut);
    }

    if (iMarker == 0xC7)
    {   /* Differential, lossless. */
        Jpeg_SetReason(sTextOut, iTextSize, "SOF7 (differential lossless)");
        return(sTextOut);
    }

    if (iMarker == 0xC9)
    {   /* Arithmetic, sequential. */
        Jpeg_SetReason(sTextOut, iTextSize, "SOF9 (arithmetic sequential)");
        return(sTextOut);
    }

    if (iMarker == 0xCA)
    {   /* Arithmetic, progressive. */
        Jpeg_SetReason(sTextOut, iTextSize, "SOF10 (arithmetic progressive)");
        return(sTextOut);
    }

    if (iMarker == 0xCB)
    {   /* Arithmetic, lossless. */
        Jpeg_SetReason(sTextOut, iTextSize, "SOF11 (arithmetic lossless)");
        return(sTextOut);
    }

    if (iMarker == 0xCD)
    {   /* Differential arithmetic, sequential. */
        Jpeg_SetReason(sTextOut, iTextSize, "SOF13 (differential arithmetic sequential)");
        return(sTextOut);
    }

    if (iMarker == 0xCE)
    {   /* Differential arithmetic, progressive. */
        Jpeg_SetReason(sTextOut, iTextSize, "SOF14 (differential arithmetic progressive)");
        return(sTextOut);
    }

    if (iMarker == 0xCF)
    {   /* Differential arithmetic, lossless. */
        Jpeg_SetReason(sTextOut, iTextSize, "SOF15 (differential arithmetic lossless)");
        return(sTextOut);
    }

    /* Anything else: the number is all there is to say. */
    Jpeg_SetReason(sTextOut, iTextSize, "marker 0x%02X", (unsigned int)iMarker);

    /* sTextOut, holding the name, terminated even when cut short. */
    return(sTextOut);
}

/*----------------------------------------------------------------------------*/
/* THE ENCODER, FROM HERE DOWN.                                               */
/*                                                                            */
/* LINEAGE IS DIFFERENT ON THIS HALF OF THE FILE and it is stated             */
/* here rather than only in the file header.  The decoder above is            */
/* transcoded from stb_image.h; the encoder below is adapted from a           */
/* 1034-line baseline JPEG encoder written from ITU-T T.81 by this            */
/* library's own author -- Annexes A, B, C, F and K, one component            */
/* and no subsampling -- and extended here with color, chroma                 */
/* subsampling and this library's naming.  Both halves are therefore          */
/* covered by this file's own licence.  The record, arithmetic and reason     */
/* helpers follow the encoder.                                                */
/*                                                                            */
/* WHAT WAS RECONCILED RATHER THAN DUPLICATED.  The source carries its own    */
/* zig-zag table, and the decoder above already has one; a second copy        */
/* would be a second thing to keep right, so the encoder uses                 */
/* JPEG_arrDezigzag -- which maps a zig-zag POSITION to a natural INDEX,      */
/* exactly what the encoder's gather needs, read in the same direction.       */
/* The canonical-Huffman construction is NOT shared: the decoder builds       */
/* lookup tables at run time, while the encoder's codes per symbol are the    */
/* same assignment over the Annex K tables, written out as data.  The Annex   */
/* K quantisation and Huffman specification tables ARE new here, because      */
/* the decoder never needs them: a decoder reads whatever tables the file     */
/* carries.                                                                   */
/*----------------------------------------------------------------------------*/

/*------------------------------------------------------------------------------*/
/* Jpeg_ScaleQuantTable:                                                        */
/*                                                                              */
/* Derives a quantisation table for a given quality from the Annex K            */
/* table, used unchanged at quality 50 on libjpeg's scale.                      */
/*                                                                              */
/* THE TWO-BRANCH SCALE IS libjpeg's (jcparam.c, jpeg_quality_scaling           */
/* and jpeg_add_quant_table), and it is not linear.  Below 50 the scale         */
/* grows as 5000/q, so quality 1 multiplies the table by fifty; above           */
/* 50 it shrinks as 200 - 2q, reaching zero at 100 and so clamping              */
/* every entry to one, removing quantisation scaling beyond rounding.           */
/* Color conversion, transform rounding and optional subsampling can            */
/* still lose information.                                                      */
/*                                                                              */
/* EVERY ENTRY IS CLAMPED TO 1..255.  A zero would be a divide by               */
/* zero at quantise time; above 255 will not fit the 8-bit DQT the              */
/* baseline format defines, and writing a truncated value there would           */
/* make the decoder dequantise by a different number than the encoder           */
/* quantised by -- silently, and only on the coarsest tables.                   */
/*                                                                              */
/* Not a Try function: the quality is clamped rather than rejected,             */
/* because a caller asking for 0 or 200 has expressed an intent the             */
/* endpoints serve perfectly well.                                              */
/*                                                                              */
/* IT TAKES THE BASE TABLE AS AN ARGUMENT rather than reading the               */
/* luma one directly, because luma and chroma are scaled by the SAME            */
/* rule from DIFFERENT tables.  Two copies of this arithmetic would             */
/* be two places for the 5000/q branch to drift.                                */
/*                                                                              */
/* THE TABLE IS THE CALLER's, 64 ints on its stack: a fixed size known at       */
/* compile time, so nothing is allocated and nothing can fail.                  */
/*                                                                              */
/* Arguments:                                                                   */
/*     arrBaseIn   : the Annex K table to scale, NATURAL order.                 */
/*     iQuality    : 1 to 100; anything outside is clamped.                     */
/*     arrTableOut : the caller's JPEG_BLOCK_SAMPLES ints, filled in NATURAL    */
/*                   order, every entry 1 to 255.                               */
/*                                                                              */
/* Returns:                                                                     */
/*     void : the caller's table is filled.                                     */
/*------------------------------------------------------------------------------*/
static void Jpeg_ScaleQuantTable(const int arrBaseIn[], int iQuality, int arrTableOut[])
{
    int iScale;
    int iValue;
    int i;

    if (iQuality < JPEG_QUALITY_MIN)
    {   /* Below the range: the heaviest quantisation on offer. */
        iQuality = JPEG_QUALITY_MIN;
    }

    if (iQuality > JPEG_QUALITY_MAX)
    {   /* Above it: the lightest. */
        iQuality = JPEG_QUALITY_MAX;
    }

    if (iQuality < JPEG_QUALITY_PIVOT)
    {   /* Coarser than the base table. */
        iScale = 5000 / iQuality;
    }
    else
    {   /* Finer than it; 100 gives a scale of zero, so every entry   */
        /* clamps to one.                                             */
        iScale = 200 - (2 * iQuality);
    }

    /* Into the caller's table, as the base is shared and stays at quality 50. */
    for (i = 0; i < JPEG_BLOCK_SAMPLES; i++)
    {   /* One entry per iteration.                             */
        /* The + 50 rounds to nearest rather than truncating.   */
        iValue = ((arrBaseIn[i] * iScale) + 50) / 100;

        if (iValue < 1)
        {   /* A divisor of zero is meaningless. */
            iValue = 1;
        }

        if (iValue > JPEG_QUANT_ENTRY_MAX)
        {   /* An 8-bit DQT entry cannot hold more. */
            iValue = JPEG_QUANT_ENTRY_MAX;
        }

        /* Inside 1 to 255 now: a table the DQT segment can carry and the   */
        /* quantiser can use.                                               */
        arrTableOut[i] = iValue;
    }
}

/*----------------------------------------------------------------------------*/
/* Jpeg_LoadBlockForEncode:                                                   */
/*                                                                            */
/* Copies one 8x8 block out of a sample plane, level-shifted, with            */
/* the edges replicated where the block hangs off the image.                  */
/*                                                                            */
/* THE EDGE IS REPLICATED, NOT ZERO-FILLED, and the difference is             */
/* visible in the output.  An image whose width is not a multiple of          */
/* eight still has to be coded in whole blocks, and the samples past          */
/* the edge are the encoder's free choice because the decoder crops           */
/* them away.  Filling with zero can put a hard black edge inside the last    */
/* block, and the DCT would spend real coefficients coding that edge --       */
/* potentially enlarging the file and ringing the visible pixels next to      */
/* it.  Repeating the last row and column costs nothing to compute and adds   */
/* no edge of its own where the picture ends.                                 */
/*                                                                            */
/* THE LEVEL SHIFT IS PART OF LOADING, matching the encoder this half is      */
/* adapted from and mirroring the decoder, which folds the inverse shift      */
/* into its own final pass.  Samples are centred on zero for the transform.   */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrPlane    : the sample plane, row-major, one byte per sample.        */
/*     iWidth      : the plane's width in samples.                            */
/*     iHeight     : its height.                                              */
/*     iBlockX     : block column, so samples start at iBlockX * 8.           */
/*     iBlockY     : block row.                                               */
/*     arrBlockOut : receives 64 level-shifted samples, natural order.        */
/*                                                                            */
/* Returns:                                                                   */
/*     void        : the block is filled.                                     */
/*----------------------------------------------------------------------------*/
static void Jpeg_LoadBlockForEncode(const uint8_t arrPlane[], int iWidth, int iHeight, int iBlockX,
    int iBlockY, int arrBlockOut[])
{
    int iSourceX;
    int iSourceY;
    int x;
    int y;

    for (y = 0; y < 8; y++)
    {   /* One block row per iteration. */
        iSourceY = (iBlockY * 8) + y;

        if (iSourceY >= iHeight)
        {   /* Below the picture: repeat its last row. */
            iSourceY = iHeight - 1;
        }

        for (x = 0; x < 8; x++)
        {   /* One sample per iteration. */
            iSourceX = (iBlockX * 8) + x;

            if (iSourceX >= iWidth)
            {   /* Right of the picture: repeat its last column. */
                iSourceX = iWidth - 1;
            }

            /* The sample, centred on zero for the integer transform. */
            arrBlockOut[(y * 8) + x] = (int)arrPlane[(iSourceY * iWidth) + iSourceX] - JPEG_LEVEL_SHIFT;
        }
    }
}

/* The scalar DCT is built where the NEON DCT is not, or for the DEBUG         */
/* self-check that compares the two: a NEON release build has no use for it.   */
#if !JPEGN_NEON_DCT || (defined(DEBUG) && DEBUG)

/*----------------------------------------------------------------------------*/
/* Jpeg_ForwardDct:                                                           */
/*                                                                            */
/* The two-dimensional forward DCT of Annex A.3.3 in INTEGER arithmetic: the  */
/* Independent JPEG Group's accurate integer transform (jfdctint.c, the       */
/* Loeffler-Ligtenberg-Moschytz factorisation), done separably, rows then     */
/* columns, in place.  Its output is the true DCT scaled up by 8              */
/* (JPEG_FDCT_SCALE_OUT), which Jpeg_QuantizeToZigzag divides back out.  The  */
/* even outputs are scaled by multiplying by the power of two, not by a left  */
/* shift, a left shift of a negative int being undefined in C.                */
/*                                                                            */
/* WHY INTEGER: the textbook product it replaces made 1024 double             */
/* multiply-adds per block, which on a small ARM core without double SIMD     */
/* cost about a tenth of a second per screen-sized frame; this needs 12       */
/* integer multiplies per row or column.  The "accurate" variant is chosen    */
/* over the faster AAN one so the coefficients stay within a count or so of   */
/* the exact transform.  A right shift of a negative int is arithmetic in     */
/* every compiler this builds with (gcc defines it so), as the rounding here  */
/* assumes.                                                                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrBlockIo : 64 level-shifted samples in, 64 coefficients out (scaled  */
/*                  by 8), natural order, transformed IN PLACE.               */
/*                                                                            */
/* Returns:                                                                   */
/*     void       : the block is transformed.                                 */
/*----------------------------------------------------------------------------*/
static void Jpeg_ForwardDct(int arrBlockIo[])
{
    int iTmp0;
    int iTmp1;
    int iTmp2;
    int iTmp3;
    int iTmp4;
    int iTmp5;
    int iTmp6;
    int iTmp7;
    int iTmp10;
    int iTmp11;
    int iTmp12;
    int iTmp13;
    int iZ1;
    int iZ2;
    int iZ3;
    int iZ4;
    int iZ5;
    int iBase;
    int iOddShift;
    int iOddHalf;
    int iEvenHalf;
    int i;

    /* PASS ONE, the rows.  Results keep JPEG_FDCT_PASS1_BITS extra bits for   */
    /* the column pass: the even outputs shifted up by them, the odd ones      */
    /* rounded down from the multipliers' scale to them.                       */
    iOddShift = JPEG_FDCT_CONST_BITS - JPEG_FDCT_PASS1_BITS;
    iOddHalf = 1 << (iOddShift - 1);

    for (i = 0; i < 8; i++)
    {   /* One row per iteration, its eight samples at iBase onward. */
        iBase = i * 8;

        /* The butterfly's first stage: sums and differences of the mirrored   */
        /* pairs, the sums feeding the even outputs and the differences the    */
        /* odd ones.                                                           */
        iTmp0 = arrBlockIo[iBase] + arrBlockIo[iBase + 7];
        iTmp7 = arrBlockIo[iBase] - arrBlockIo[iBase + 7];
        iTmp1 = arrBlockIo[iBase + 1] + arrBlockIo[iBase + 6];
        iTmp6 = arrBlockIo[iBase + 1] - arrBlockIo[iBase + 6];
        iTmp2 = arrBlockIo[iBase + 2] + arrBlockIo[iBase + 5];
        iTmp5 = arrBlockIo[iBase + 2] - arrBlockIo[iBase + 5];
        iTmp3 = arrBlockIo[iBase + 3] + arrBlockIo[iBase + 4];
        iTmp4 = arrBlockIo[iBase + 3] - arrBlockIo[iBase + 4];

        /* The even part: outputs 0 and 4 exactly, 2 and 6 through a shared   */
        /* rotation, rounded to the pass's scale.                             */
        iTmp10 = iTmp0 + iTmp3;
        iTmp13 = iTmp0 - iTmp3;
        iTmp11 = iTmp1 + iTmp2;
        iTmp12 = iTmp1 - iTmp2;
        arrBlockIo[iBase] = (iTmp10 + iTmp11) * (1 << JPEG_FDCT_PASS1_BITS);
        arrBlockIo[iBase + 4] = (iTmp10 - iTmp11) * (1 << JPEG_FDCT_PASS1_BITS);
        iZ1 = (iTmp12 + iTmp13) * JPEG_FDCT_0_541196100;
        arrBlockIo[iBase + 2] = (iZ1 + (iTmp13 * JPEG_FDCT_0_765366865) + iOddHalf) >> iOddShift;
        arrBlockIo[iBase + 6] = (iZ1 - (iTmp12 * JPEG_FDCT_1_847759065) + iOddHalf) >> iOddShift;

        /* The odd part: outputs 1, 3, 5 and 7 from the differences, through   */
        /* the factorisation's shared products.                                */
        iZ1 = iTmp4 + iTmp7;
        iZ2 = iTmp5 + iTmp6;
        iZ3 = iTmp4 + iTmp6;
        iZ4 = iTmp5 + iTmp7;
        iZ5 = (iZ3 + iZ4) * JPEG_FDCT_1_175875602;
        iTmp4 = iTmp4 * JPEG_FDCT_0_298631336;
        iTmp5 = iTmp5 * JPEG_FDCT_2_053119869;
        iTmp6 = iTmp6 * JPEG_FDCT_3_072711026;
        iTmp7 = iTmp7 * JPEG_FDCT_1_501321110;
        iZ1 = -iZ1 * JPEG_FDCT_0_899976223;
        iZ2 = -iZ2 * JPEG_FDCT_2_562915447;
        iZ3 = (-iZ3 * JPEG_FDCT_1_961570560) + iZ5;
        iZ4 = (-iZ4 * JPEG_FDCT_0_390180644) + iZ5;
        arrBlockIo[iBase + 7] = (iTmp4 + iZ1 + iZ3 + iOddHalf) >> iOddShift;
        arrBlockIo[iBase + 5] = (iTmp5 + iZ2 + iZ4 + iOddHalf) >> iOddShift;
        arrBlockIo[iBase + 3] = (iTmp6 + iZ2 + iZ3 + iOddHalf) >> iOddShift;
        arrBlockIo[iBase + 1] = (iTmp7 + iZ1 + iZ4 + iOddHalf) >> iOddShift;
    }

    /* PASS TWO, the columns.  The extra bits come off now: the even outputs   */
    /* round them away, the odd ones the multipliers' scale and them           */
    /* together, leaving the DCT scaled by 8.                                  */
    iEvenHalf = 1 << (JPEG_FDCT_PASS1_BITS - 1);
    iOddShift = JPEG_FDCT_CONST_BITS + JPEG_FDCT_PASS1_BITS;
    iOddHalf = 1 << (iOddShift - 1);

    for (i = 0; i < 8; i++)
    {   /* One column per iteration, its eight values 8 apart from i. */
        iBase = i;

        /* The same first stage, down the column. */
        iTmp0 = arrBlockIo[iBase] + arrBlockIo[iBase + 56];
        iTmp7 = arrBlockIo[iBase] - arrBlockIo[iBase + 56];
        iTmp1 = arrBlockIo[iBase + 8] + arrBlockIo[iBase + 48];
        iTmp6 = arrBlockIo[iBase + 8] - arrBlockIo[iBase + 48];
        iTmp2 = arrBlockIo[iBase + 16] + arrBlockIo[iBase + 40];
        iTmp5 = arrBlockIo[iBase + 16] - arrBlockIo[iBase + 40];
        iTmp3 = arrBlockIo[iBase + 24] + arrBlockIo[iBase + 32];
        iTmp4 = arrBlockIo[iBase + 24] - arrBlockIo[iBase + 32];

        /* The even part, rounded off the pass-one bits. */
        iTmp10 = iTmp0 + iTmp3;
        iTmp13 = iTmp0 - iTmp3;
        iTmp11 = iTmp1 + iTmp2;
        iTmp12 = iTmp1 - iTmp2;
        arrBlockIo[iBase] = (iTmp10 + iTmp11 + iEvenHalf) >> JPEG_FDCT_PASS1_BITS;
        arrBlockIo[iBase + 32] = (iTmp10 - iTmp11 + iEvenHalf) >> JPEG_FDCT_PASS1_BITS;
        iZ1 = (iTmp12 + iTmp13) * JPEG_FDCT_0_541196100;
        arrBlockIo[iBase + 16] = (iZ1 + (iTmp13 * JPEG_FDCT_0_765366865) + iOddHalf) >> iOddShift;
        arrBlockIo[iBase + 48] = (iZ1 - (iTmp12 * JPEG_FDCT_1_847759065) + iOddHalf) >> iOddShift;

        /* The odd part, as in the rows, rounded to the final scale. */
        iZ1 = iTmp4 + iTmp7;
        iZ2 = iTmp5 + iTmp6;
        iZ3 = iTmp4 + iTmp6;
        iZ4 = iTmp5 + iTmp7;
        iZ5 = (iZ3 + iZ4) * JPEG_FDCT_1_175875602;
        iTmp4 = iTmp4 * JPEG_FDCT_0_298631336;
        iTmp5 = iTmp5 * JPEG_FDCT_2_053119869;
        iTmp6 = iTmp6 * JPEG_FDCT_3_072711026;
        iTmp7 = iTmp7 * JPEG_FDCT_1_501321110;
        iZ1 = -iZ1 * JPEG_FDCT_0_899976223;
        iZ2 = -iZ2 * JPEG_FDCT_2_562915447;
        iZ3 = (-iZ3 * JPEG_FDCT_1_961570560) + iZ5;
        iZ4 = (-iZ4 * JPEG_FDCT_0_390180644) + iZ5;
        arrBlockIo[iBase + 56] = (iTmp4 + iZ1 + iZ3 + iOddHalf) >> iOddShift;
        arrBlockIo[iBase + 40] = (iTmp5 + iZ2 + iZ4 + iOddHalf) >> iOddShift;
        arrBlockIo[iBase + 24] = (iTmp6 + iZ2 + iZ3 + iOddHalf) >> iOddShift;
        arrBlockIo[iBase + 8] = (iTmp7 + iZ1 + iZ4 + iOddHalf) >> iOddShift;
    }
}

#endif

/* THE NEON SELF-CHECKS ARE DEBUG-ONLY.  They exist only to prove a NEON    */
/* build's vector stages against the scalar code on the device -- a test,   */
/* run by a program's test mode -- so a release build compiles none of      */
/* them; JpegCodec.h declares them under the same test.                     */
#if defined(DEBUG) && DEBUG

/*-----------------------------------------------------------------------------*/
/* JPEG_CheckNeon:                                                             */
/*                                                                             */
/* Proves on the machine itself that the NEON forward DCT (JpegNeon.c) gives   */
/* the scalar code's results: iBlocks blocks are made -- the four extremes     */
/* first (all darkest, all brightest, a checkerboard of the two, a ramp), then */
/* samples from a fixed pseudo-random sequence -- and each is transformed by   */
/* both paths, the 64 results compared.  A build with no NEON stage has        */
/* nothing to compare and says so.  Kept out of the encode: NOTHING IN THIS    */
/* LIBRARY CALLS THIS -- a program calls it to have the machine it runs on     */
/* report its own answer.                                                      */
/*                                                                             */
/* Arguments:                                                                  */
/*     iBlocks : how many blocks to compare; fewer than the four extremes      */
/*               still compares the extremes.                                  */
/*                                                                             */
/* Returns:                                                                    */
/*     int : the number of blocks whose results differed (0 is the pass), or   */
/*         -1 when this build has no NEON stage to check.                      */
/*-----------------------------------------------------------------------------*/
int JPEG_CheckNeon(int iBlocks)
{
#if JPEGN_NEON_DCT
    int arrScalar[JPEG_BLOCK_SAMPLES];
    int arrNeon[JPEG_BLOCK_SAMPLES];
    uint32_t uSeed;
    int iMismatches;
    int iSample;
    int b;
    int k;

    /* A fixed seed, so a mismatch can be reproduced. */
    uSeed = UINT32_C(20261128);
    iMismatches = 0;

    for (b = 0; b < iBlocks || b < 4; b++)
    {   /* One block per iteration: its samples, both transforms, the compare. */
        for (k = 0; k < JPEG_BLOCK_SAMPLES; k++)
        {   /* One level-shifted sample (-128 to 127) per iteration. */
            if (b == 0)
            {   /* All darkest. */
                iSample = -128;
            }
            else if (b == 1)
            {   /* All brightest. */
                iSample = 127;
            }
            else if (b == 2)
            {   /* A checkerboard of the two: the highest frequencies at their largest. */
                iSample = -128;

                if ((((k >> 3) + k) & 1) != 0)
                {   /* The board's light squares. */
                    iSample = 127;
                }
            }
            else if (b == 3)
            {   /* A ramp along the block. */
                iSample = (k * 4) - 128;
            }
            else
            {   /* The pseudo-random sequence's next sample. */
                uSeed = (uSeed * UINT32_C(1103515245)) + UINT32_C(12345);
                iSample = (int)((uSeed >> 16) & UINT32_C(0xFF)) - 128;
            }

            arrScalar[k] = iSample;
            arrNeon[k] = iSample;
        }

        /* Both transforms of the same samples, and the 64 results compared. */
        Jpeg_ForwardDct(arrScalar);
        JPEGN_ForwardDct(arrNeon);

        if (memcmp(arrScalar, arrNeon, sizeof(arrScalar)) != 0)
        {   /* The paths disagree on this block. */
            iMismatches++;
        }
    }

    /* The blocks that differed; 0 means the NEON path is the scalar one's. */
    return(iMismatches);
#else
    /* No NEON stage in this build: nothing to compare, at any count.  The   */
    /* count is still read, so the build's unused-argument warning has       */
    /* nothing to say and no void cast is needed.                            */
    int iResult;

    iResult = -1;

    if (iBlocks < 0)
    {   /* A count below zero changes nothing: still nothing to compare. */
        iResult = -1;
    }

    /* No NEON stage: -1. */
    return(iResult);
#endif
}

/*----------------------------------------------------------------------------*/
/* JPEG_CheckNeonColor:                                                       */
/*                                                                            */
/* Proves on the machine itself that the NEON color conversion gives the      */
/* scalar values for EVERY possible pixel: the 16 777 216 RGB triples, a      */
/* red value at a time (65 536 pixels, every green and blue), each chunk      */
/* converted by both paths and the three planes compared; then a run of 13    */
/* pixels, so the NEON path's one-at-a-time tail is compared too.  The        */
/* chunks are made here and freed before the return.  NOTHING IN THIS         */
/* LIBRARY CALLS THIS, as for JPEG_CheckNeon.                                 */
/*                                                                            */
/* Arguments:                                                                 */
/*     None.                                                                  */
/*                                                                            */
/* Returns:                                                                   */
/*     int : the pixels whose Y, Cb or Cr differed (0 is the pass); -1 when   */
/*         this build has no NEON color stage, -2 when the chunks could not   */
/*         be allocated.                                                      */
/*----------------------------------------------------------------------------*/
int JPEG_CheckNeonColor(void)
{
#if JPEGN_NEON_COLOR
    IMG_strctBuffer imgChunk;
    uint8_t *pRgb;
    uint8_t *pPlanes;
    int iChunk;
    int iMismatches;
    int iRed;
    int iCount;
    int i;

    /* One chunk's pixels and its six planes (three a path), allocated once. */
    iChunk = 256 * 256;
    pRgb = (uint8_t *)malloc((size_t)iChunk * 3);
    pPlanes = (uint8_t *)malloc((size_t)iChunk * 6);

    if (pRgb == 0 || pPlanes == 0)
    {   /* No room for the check: said as its own answer. */
        free(pRgb);
        free(pPlanes);
        return(-2);
    }

    /* A borrowed picture record over the chunk, for the scalar loop. */
    memset(&imgChunk, 0, sizeof(imgChunk));
    imgChunk.IMG_iChannels = 3;
    imgChunk.IMG_pSamples8 = pRgb;

    /* No pixel has differed yet. */
    iMismatches = 0;

    for (iRed = 0; iRed <= 256; iRed++)
    {   /* One red value's chunk per iteration -- every green and blue --   */
        /* and, as the last iteration, the 13-pixel tail run.               */
        iCount = iChunk;

        if (iRed == 256)
        {   /* The tail run: thirteen pixels of the chunk just made. */
            iCount = 13;
        }
        else
        {   /* A full chunk: this red, every green, every blue. */
            for (i = 0; i < iChunk; i++)
            {   /* One pixel per iteration. */
                pRgb[i * 3] = (uint8_t)iRed;
                pRgb[(i * 3) + 1] = (uint8_t)(i >> 8);
                pRgb[(i * 3) + 2] = (uint8_t)(i & 0xFF);
            }
        }

        /* Both conversions: the scalar planes first, the NEON ones after. */
        imgChunk.IMG_iWidth = iCount;
        imgChunk.IMG_iHeight = 1;
        Jpeg_BuildYCbCrPlanes(&imgChunk, pPlanes, pPlanes + iChunk, pPlanes + (2 * iChunk));
        JPEGN_BuildYCbCrPlanes(IMG_Bytes(pRgb, iCount), pPlanes + (3 * iChunk), pPlanes + (4 * iChunk),
                               pPlanes + (5 * iChunk));

        for (i = 0; i < iCount; i++)
        {   /* One pixel's three values compared per iteration. */
            if (pPlanes[i] != pPlanes[(3 * iChunk) + i]
                || pPlanes[iChunk + i] != pPlanes[(4 * iChunk) + i]
                || pPlanes[(2 * iChunk) + i] != pPlanes[(5 * iChunk) + i])
            {   /* The paths disagree on this pixel. */
                iMismatches++;
            }
        }
    }

    /* The chunks given back; the pixels that differed returned. */
    free(pRgb);
    free(pPlanes);
    return(iMismatches);
#else
    /* No NEON color stage in this build: nothing to compare. */
    return(-1);
#endif
}

/*----------------------------------------------------------------------------*/
/* JPEG_CheckNeonQuant:                                                       */
/*                                                                            */
/* Proves on the machine itself that the NEON quantiser gives the scalar      */
/* quotients for EVERY divisor and every coefficient the DCT can produce:     */
/* for each quantisation value 1 to 255 (a table of 64 alike), the values     */
/* -66 000 to 66 000 -- past the DCT's largest output, 65 536 -- go through   */
/* both quantisers 64 at a time, the NEON quotients put into zig-zag order    */
/* as the encode does, and the two results compared.  NOTHING IN THIS         */
/* LIBRARY CALLS THIS, as for JPEG_CheckNeon.                                 */
/*                                                                            */
/* Arguments:                                                                 */
/*     None.                                                                  */
/*                                                                            */
/* Returns:                                                                   */
/*     int : the blocks whose quotients differed (0 is the pass), or -1 when  */
/*         this build has no NEON quantiser.                                  */
/*----------------------------------------------------------------------------*/
int JPEG_CheckNeonQuant(void)
{
#if JPEGN_NEON_QUANT
    int arrQuant[JPEG_BLOCK_SAMPLES];
    int arrDivisor[JPEG_BLOCK_SAMPLES];
    float arrRecip[JPEG_BLOCK_SAMPLES];
    int arrBlock[JPEG_BLOCK_SAMPLES];
    int arrScalar[JPEG_BLOCK_SAMPLES];
    int arrNatural[JPEG_BLOCK_SAMPLES];
    int arrNeon[JPEG_BLOCK_SAMPLES];
    int iQuant;
    int iValue;
    int iMismatches;
    int k;

    /* No block has differed yet. */
    iMismatches = 0;

    for (iQuant = 1; iQuant <= 255; iQuant++)
    {   /* One quantisation value per iteration: a table of it, prepared. */
        for (k = 0; k < JPEG_BLOCK_SAMPLES; k++)
        {   /* One table entry per iteration. */
            arrQuant[k] = iQuant;
        }

        /* The NEON quantiser's divisors and reciprocals for that table. */
        JPEGN_PrepareQuant(arrQuant, arrDivisor, arrRecip);

        for (iValue = -66000; iValue <= 66000; iValue = iValue + JPEG_BLOCK_SAMPLES)
        {   /* One block of 64 consecutive values per iteration. */
            for (k = 0; k < JPEG_BLOCK_SAMPLES; k++)
            {   /* One coefficient per iteration. */
                arrBlock[k] = iValue + k;
            }

            /* Both quantisers, the NEON quotients reordered as the encode   */
            /* reorders them, and the 64 results compared.                   */
            Jpeg_QuantizeToZigzag(arrBlock, arrQuant, arrScalar);
            JPEGN_QuantizeNatural(arrBlock, arrDivisor, arrRecip, arrNatural);

            for (k = 0; k < JPEG_BLOCK_SAMPLES; k++)
            {   /* One zig-zag position per iteration. */
                arrNeon[k] = arrNatural[(int)JPEG_arrDezigzag[k]];
            }

            if (memcmp(arrScalar, arrNeon, sizeof(arrScalar)) != 0)
            {   /* The quantisers disagree on this block. */
                iMismatches++;
            }
        }
    }

    /* The blocks that differed; 0 means the NEON quantiser is the scalar one's. */
    return(iMismatches);
#else
    /* No NEON quantiser in this build: nothing to compare. */
    return(-1);
#endif
}

/*----------------------------------------------------------------------------*/
/* JPEG_CheckNeonLoad:                                                        */
/*                                                                            */
/* Proves on the machine itself that the NEON block loader gives the scalar   */
/* loader's values: a 67 x 37 plane of pseudo-random samples (an odd size, so */
/* it has edge blocks too), every block wholly inside it loaded both ways and */
/* the 64 values compared.  Each sample value 0 to 255 occurs, so the level   */
/* shift is compared across its whole range.  NOTHING IN THIS LIBRARY CALLS   */
/* THIS, as for JPEG_CheckNeon.                                               */
/*                                                                            */
/* Arguments:                                                                 */
/*     None.                                                                  */
/*                                                                            */
/* Returns:                                                                   */
/*     int : the blocks that differed (0 is the pass), or -1 when this build  */
/*         has no NEON loader.                                                */
/*----------------------------------------------------------------------------*/
int JPEG_CheckNeonLoad(void)
{
#if JPEGN_NEON_LOAD
    uint8_t arrPlane[67 * 37];
    int arrScalar[JPEG_BLOCK_SAMPLES];
    int arrNeon[JPEG_BLOCK_SAMPLES];
    uint32_t uSeed;
    int iMismatches;
    int iBlockX;
    int iBlockY;
    int i;

    /* The plane: its first 256 samples every value in turn, the rest from   */
    /* a fixed pseudo-random sequence.                                       */
    uSeed = UINT32_C(1128);

    for (i = 0; i < 67 * 37; i++)
    {   /* One sample per iteration. */
        uSeed = (uSeed * UINT32_C(1103515245)) + UINT32_C(12345);
        arrPlane[i] = (uint8_t)(uSeed >> 16);

        if (i < 256)
        {   /* The first 256: every value once. */
            arrPlane[i] = (uint8_t)i;
        }
    }

    /* No block has differed yet. */
    iMismatches = 0;

    for (iBlockY = 0; ((iBlockY + 1) * 8) <= 37; iBlockY++)
    {   /* One row of interior blocks per iteration. */
        for (iBlockX = 0; ((iBlockX + 1) * 8) <= 67; iBlockX++)
        {   /* One interior block per iteration: both loaders, compared. */
            Jpeg_LoadBlockForEncode(arrPlane, 67, 37, iBlockX, iBlockY, arrScalar);
            JPEGN_LoadInteriorBlock(arrPlane, 67, iBlockX, iBlockY, arrNeon);

            if (memcmp(arrScalar, arrNeon, sizeof(arrScalar)) != 0)
            {   /* The loaders disagree on this block. */
                iMismatches++;
            }
        }
    }

    /* The blocks that differed; 0 means the NEON loader is the scalar one's. */
    return(iMismatches);
#else
    /* No NEON loader in this build: nothing to compare. */
    return(-1);
#endif
}

/*----------------------------------------------------------------------------*/
/* JPEG_CheckNeonDown:                                                        */
/*                                                                            */
/* Proves on the machine itself that the NEON 2 x 2 reduction gives the       */
/* scalar values: planes of each width 1 to 40 and each height 1 to 9 (odd    */
/* and even, narrower and wider than one NEON step, so the edges and the      */
/* steps are both compared), filled from a fixed pseudo-random sequence,      */
/* each reduced both ways and the outputs compared.  NOTHING IN THIS LIBRARY  */
/* CALLS THIS, as for JPEG_CheckNeon.                                         */
/*                                                                            */
/* Arguments:                                                                 */
/*     None.                                                                  */
/*                                                                            */
/* Returns:                                                                   */
/*     int : the planes whose reductions differed (0 is the pass), or -1 when */
/*         this build has no NEON reduction.                                  */
/*----------------------------------------------------------------------------*/
int JPEG_CheckNeonDown(void)
{
#if JPEGN_NEON_DOWN
    uint8_t arrFull[40 * 9];
    uint8_t arrScalar[20 * 5];
    uint8_t arrNeon[20 * 5];
    uint32_t uSeed;
    int iMismatches;
    int iWidth;
    int iHeight;
    int iOutW;
    int iOutH;
    int i;

    /* A fixed seed, so a mismatch can be reproduced; no plane differs yet. */
    uSeed = UINT32_C(2028);
    iMismatches = 0;

    for (iWidth = 1; iWidth <= 40; iWidth++)
    {   /* One plane width per iteration. */
        for (iHeight = 1; iHeight <= 9; iHeight++)
        {   /* One plane height per iteration: filled, reduced both ways, compared. */
            for (i = 0; i < iWidth * iHeight; i++)
            {   /* One sample per iteration. */
                uSeed = (uSeed * UINT32_C(1103515245)) + UINT32_C(12345);
                arrFull[i] = (uint8_t)(uSeed >> 16);
            }

            /* The reduced size, halved and rounded up as the encoder rounds it. */
            iOutW = (iWidth + 1) / 2;
            iOutH = (iHeight + 1) / 2;

            /* Both reductions of the same plane. */
            Jpeg_DownsamplePlane(arrFull, iWidth, iHeight, 2, 2, arrScalar, iOutW, iOutH);
            JPEGN_Downsample2x2(arrFull, iWidth, iHeight, arrNeon, iOutW, iOutH);

            if (memcmp(arrScalar, arrNeon, (size_t)(iOutW * iOutH)) != 0)
            {   /* The reductions disagree on this plane. */
                iMismatches++;
            }
        }
    }

    /* The planes that differed; 0 means the NEON reduction is the scalar one's. */
    return(iMismatches);
#else
    /* No NEON reduction in this build: nothing to compare. */
    return(-1);
#endif
}

#endif

/* The scalar quantiser is built where the NEON quantiser is not, or for   */
/* the DEBUG self-check that compares the two.                             */
#if !JPEGN_NEON_QUANT || (defined(DEBUG) && DEBUG)

/*----------------------------------------------------------------------------*/
/* Jpeg_QuantizeToZigzag:                                                     */
/*                                                                            */
/* Divides each coefficient by its quantisation entry, rounds to              */
/* nearest, and writes the result out in ZIG-ZAG order.                       */
/*                                                                            */
/* THE TWO STEPS ARE FUSED ON PURPOSE, a small departure from the separate    */
/* Quantize and ToZigzag of the encoder this half is adapted from.  Both      */
/* walk all 64 positions and the intermediate natural-order array is used by  */
/* nothing else, so fusing them removes a buffer and, more usefully,          */
/* removes the chance of quantising in one order and reordering in            */
/* the other -- which produces a valid file of a scrambled picture.           */
/*                                                                            */
/* THE ROUNDING IS AWAY FROM ZERO AT THE HALFWAY POINT.  Which way a          */
/* midpoint goes shifts individual coefficients by one and changes no         */
/* structure, but it must be STATED, because a decoder comparison that        */
/* expected banker's rounding would see a scatter of one-count differences    */
/* and read them as a transform fault.                                        */
/*                                                                            */
/* INTEGER, like the transform before it: each coefficient arrives scaled by  */
/* 8 (JPEG_FDCT_SCALE_OUT), so the divisor is the table's entry scaled the    */
/* same, and the rounding is done on the magnitude -- half the divisor        */
/* added, then the division -- with the sign put back after, which is the     */
/* same half-away-from-zero rule.                                             */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrBlockIn  : 64 coefficients (scaled by 8), natural order.            */
/*     arrQuantIn  : 64 divisors, natural order.                              */
/*     arrZigzagOut: receives 64 quantised coefficients, zig-zag.             */
/*                                                                            */
/* Returns:                                                                   */
/*     void        : the output is filled.                                    */
/*----------------------------------------------------------------------------*/
static void Jpeg_QuantizeToZigzag(const int arrBlockIn[], const int arrQuantIn[],
    int arrZigzagOut[])
{
    int iNatural;
    int iDivisor;
    int iValue;
    int i;

    for (i = 0; i < JPEG_BLOCK_SAMPLES; i++)
    {   /* One zig-zag position per iteration.                          */
        /* JPEG_arrDezigzag maps a zig-zag POSITION to the NATURAL      */
        /* index, which is the direction this needs: the decoder uses   */
        /* the same table to scatter, and this gathers through it.      */
        iNatural = (int)JPEG_arrDezigzag[i];

        /* Coefficient and divisor both taken at the natural index,   */
        /* the divisor scaled to the coefficient's scale.             */
        iDivisor = arrQuantIn[iNatural] << JPEG_FDCT_SCALE_OUT;
        iValue = arrBlockIn[iNatural];

        if (iValue < 0)
        {   /* Negative: rounded on the magnitude, the sign put back. */
            arrZigzagOut[i] = -((-iValue + (iDivisor >> 1)) / iDivisor);
        }
        else
        {   /* Zero or positive: half the divisor added, then divided. */
            arrZigzagOut[i] = (iValue + (iDivisor >> 1)) / iDivisor;
        }
    }
}

#endif

/*----------------------------------------------------------------------------*/
/* Jpeg_MagnitudeCategory:                                                    */
/*                                                                            */
/* The number of bits a value's magnitude needs, which Annex F.1.2.1          */
/* calls its category: 0 for zero, 1 for plus or minus one, 2 for 2           */
/* to 3, 3 for 4 to 7, and so on.                                             */
/*                                                                            */
/* THIS IS THE ENCODER'S HALF OF THE RULE THE DECODER'S EXTEND                */
/* IMPLEMENTS, and the two must agree exactly or every coefficient            */
/* comes back a different number.                                             */
/*                                                                            */
/* Arguments:                                                                 */
/*     iValue : a coefficient or a DC difference, either sign.                */
/*                                                                            */
/* Returns:                                                                   */
/*     int    : the category; Jpeg_TryEncodeBlockEntropy refuses one          */
/*              its table cannot code.                                        */
/*----------------------------------------------------------------------------*/
static int Jpeg_MagnitudeCategory(int iValue)
{
    int iMagnitude;
    int iBits;

    if (iValue < 0)
    {   /* Only the magnitude decides the category.  Negated in unsigned    */
        /* arithmetic, as a signed negation of INT_MIN is undefined in C.   */
        iMagnitude = Jpeg_Signed32(UINT32_C(0) - (uint32_t)iValue);
    }
    else
    {   /* Already non-negative. */
        iMagnitude = iValue;
    }

    /* Zero has no significant bits, which is category zero. */
    iBits = 0;

    while (iMagnitude > 0)
    {   /* One significant bit per iteration. */
        iBits      = iBits + 1;
        iMagnitude = iMagnitude >> 1;
    }

    /* The count of significant bits IS the category. */
    return(iBits);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_MagnitudeBitsFor:                                                     */
/*                                                                            */
/* The bits that follow a category symbol, for a value of that                */
/* category.                                                                  */
/*                                                                            */
/* THE NEGATIVE CASE IS THE WHOLE OF THIS FUNCTION.  A positive value         */
/* is sent as itself; a negative one is sent as value - 1 in the low          */
/* bits, which is what makes the top bit distinguish the two signs            */
/* and is exactly the rule the decoder's EXTEND undoes.  stb's                */
/* comment on that rule is inverted against its own code, as the note         */
/* on JPEGBR_arrSignBias says.                                                */
/*                                                                            */
/* Arguments:                                                                 */
/*     iValue    : the value being coded; must not be zero.                   */
/*     iCategory : its category, from Jpeg_MagnitudeCategory.                 */
/*                                                                            */
/* Returns:                                                                   */
/*     int       : the iCategory low bits to append.                          */
/*----------------------------------------------------------------------------*/
static int Jpeg_MagnitudeBitsFor(int iValue, int iCategory)
{
    if (iValue < 0)
    {   /* Negative: one less than the value, so the leading bit is   */
        /* clear and the decoder can tell the sign from it alone      */
        /* (in unsigned arithmetic, so value - 1 cannot overflow).    */
        return((int)(((uint32_t)iValue - UINT32_C(1)) &
                     ((UINT32_C(1) << iCategory) - UINT32_C(1))));
    }

    /* Positive: the value itself, whose leading bit is set. */
    return((int)((uint32_t)iValue &
                 ((UINT32_C(1) << iCategory) - UINT32_C(1))));
}

/*----------------------------------------------------------------------------*/
/* Jpeg_TryEncodeBlockEntropy:                                                */
/*                                                                            */
/* Entropy-codes one zig-zag block: the DC as a difference from the           */
/* previous block's, then the non-zero ACs as (run, category) pairs.          */
/*                                                                            */
/* Annex F.1.2: the entropy-coding counterpart of JPEG_TryDecodeBlock;        */
/* the decoder also dequantises after recovering these coded values.          */
/*                                                                            */
/* THE DC IS A DIFFERENCE AND THE PREDICTOR IS CARRIED BY REFERENCE.          */
/* Every block's DC is coded relative to the previous block of the            */
/* SAME COMPONENT, which is why the predictor is a caller's variable          */
/* rather than a local: in a color file there is one per component            */
/* and they interleave. A shared predictor can go wrong on the first          */
/* change of component, even within the first MCU.                            */
/*                                                                            */
/* A RUN OF MORE THAN FIFTEEN ZEROES NEEDS ZRL, because the run               */
/* nibble only reaches fifteen.  Emitting a longer run without                */
/* breaking it up writes a symbol the table does not define, and the          */
/* stream desynchronises from that block onward.                              */
/*                                                                            */
/* IT IS A Try FUNCTION, unlike the encoder this half is adapted from, and    */
/* the reason is the table lookup.  A symbol with no code in the Annex K      */
/* table would be written as zero bits of nothing, which can leave the        */
/* stream wrong from that block on, seen by no check of the file's            */
/* structure; refusing names the symbol instead.  The case is unreachable     */
/* with the standard tables and a correct quantiser, which is precisely why   */
/* it is worth a check rather than an assumption.                             */
/*                                                                            */
/* Arguments:                                                                 */
/*     bwIo        : the bit sink.                                            */
/*     arrZigzagIn : 64 quantised coefficients in zig-zag order.              */
/*     arrDcPredIo : the caller's DC predictor array.                         */
/*     iComponent  : which predictor this block uses.                         */
/*     tblIn       : the DC and AC codes for this component's class.          */
/*     sReason     : receives the cause when the return is false.             */
/*                                                                            */
/* Returns:                                                                   */
/*     int         : TRUE when the block was coded; FALSE when a symbol has   */
/*                   no code or the writer refuses its bits.                  */
/*----------------------------------------------------------------------------*/
static int Jpeg_TryEncodeBlockEntropy(JPEGBW_strctBitWriter *bwIo, const int arrZigzagIn[],
    int arrDcPredIo[], int iComponent, JPEGET_strctEncoderTables *tblIn, char sReason[])
{
    int iDiff;
    int iCategory;
    int iRun;
    int iSymbol;
    int iLast;
    int k;

    /* Stays "" unless a refusal below replaces it. */
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    /* The DC, as a difference from this component's previous. */
    iDiff                   = arrZigzagIn[0] - arrDcPredIo[iComponent];
    arrDcPredIo[iComponent] = arrZigzagIn[0];

    /* The symbol the DC table codes is the difference's bit count. */
    iCategory = Jpeg_MagnitudeCategory(iDiff);

    if (iCategory > JPEG_DC_CATEGORY_MAX)
    {   /* Beyond what Annex K's DC table defines.  Not reachable       */
        /* from 8-bit samples: their DC values run -1024 to 1016, so    */
        /* two differ by at most 2040, category 11, even at a divisor   */
        /* of 1.  A guard, kept because a silent bad symbol is worse    */
        /* than a named refusal.                                        */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: a DC difference of %d needs category %d, beyond the %d the standard table defines", iDiff, iCategory, JPEG_DC_CATEGORY_MAX);
        return(FALSE);
    }

    if (tblIn->JPEGET_piDcSize[iCategory] == 0)
    {   /* The table defines no code for that category. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the DC Huffman table has no code for category %d", iCategory);
        return(FALSE);
    }

    /* The category's code, ahead of any magnitude bits. */
    if (!JPEGBW_WriteBits(bwIo, tblIn->JPEGET_piDcCode[iCategory], tblIn->JPEGET_piDcSize[iCategory]))
    {   /* The writer refused the bits: the block is refused. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not append entropy bits");
        return(FALSE);
    }

    if (iCategory > 0)
    {   /* Category zero means the DC is unchanged and carries no    */
        /* magnitude bits at all, which is a real and common case.   */
        if (!JPEGBW_WriteBits(bwIo, Jpeg_MagnitudeBitsFor(iDiff, iCategory), iCategory))
        {   /* The writer refused the bits: the block is refused. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not append entropy bits");
            return(FALSE);
        }
    }

    /* The ACs.  Find the last non-zero first, so the loop knows where   */
    /* end-of-block belongs without looking ahead each step.             */
    iLast = 0;

    for (k = 1; k < JPEG_BLOCK_SAMPLES; k++)
    {   /* One coefficient per iteration. */
        if (arrZigzagIn[k] != 0)
        {   /* A live coefficient, so the block runs at least here. */
            iLast = k;
        }
    }

    /* No zeroes are waiting to be counted yet. */
    iRun = 0;

    for (k = 1; k <= iLast; k++)
    {   /* One coefficient per iteration, up to the last live one. */
        if (arrZigzagIn[k] == 0)
        {   /* A zero: it joins the run rather than being coded. */
            iRun = iRun + 1;
            continue;
        }

        while (iRun >= JPEG_MAX_ZERO_RUN)
        {   /* A run longer than the nibble can name is emitted as   */
            /* one or more ZRLs first.                               */
            if (tblIn->JPEGET_piAcSize[JPEG_AC_SYMBOL_ZRL] == 0)
            {   /* No ZRL in the table. */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the AC Huffman table has no ZRL symbol");
                return(FALSE);
            }

            /* One ZRL pays off sixteen of the run's zeroes. */
            if (!JPEGBW_WriteBits(bwIo, tblIn->JPEGET_piAcCode[JPEG_AC_SYMBOL_ZRL], tblIn->JPEGET_piAcSize[JPEG_AC_SYMBOL_ZRL]))
            {   /* The writer refused the bits: the block is refused. */
                Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not append entropy bits");
                return(FALSE);
            }

            iRun = iRun - JPEG_MAX_ZERO_RUN;
        }

        /* The symbol: the zeroes before this value, and its width. */
        iCategory = Jpeg_MagnitudeCategory(arrZigzagIn[k]);
        iSymbol   = (iRun << 4) | iCategory;

        if (iCategory > 15 || tblIn->JPEGET_piAcSize[iSymbol] == 0)
        {   /* A symbol the standard table does not define. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the AC Huffman table has no code for run %d category %d", iRun, iCategory);
            return(FALSE);
        }

        /* The symbol's code, then the value's own bits. */
        if (!JPEGBW_WriteBits(bwIo, tblIn->JPEGET_piAcCode[iSymbol], tblIn->JPEGET_piAcSize[iSymbol]))
        {   /* The writer refused the bits: the block is refused. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not append entropy bits");
            return(FALSE);
        }

        if (!JPEGBW_WriteBits(bwIo, Jpeg_MagnitudeBitsFor(arrZigzagIn[k], iCategory), iCategory))
        {   /* The writer refused the bits: the block is refused. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not append entropy bits");
            return(FALSE);
        }

        /* The value ended the run. */
        iRun = 0;
    }

    if (iLast < JPEG_BLOCK_SAMPLES - 1)
    {   /* Everything past the last live coefficient is zero, and    */
        /* end-of-block says so in one symbol.  A block whose LAST   */
        /* zig-zag position is live needs no EOB, because there is   */
        /* nothing left for it to cover.                             */
        if (tblIn->JPEGET_piAcSize[JPEG_AC_SYMBOL_EOB] == 0)
        {   /* No EOB in the table. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the AC Huffman table has no EOB symbol");
            return(FALSE);
        }

        if (!JPEGBW_WriteBits(bwIo, tblIn->JPEGET_piAcCode[JPEG_AC_SYMBOL_EOB], tblIn->JPEGET_piAcSize[JPEG_AC_SYMBOL_EOB]))
        {   /* The writer refused the bits: the block is refused. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not append entropy bits");
            return(FALSE);
        }
    }

    /* The block is on the wire. */
    return(TRUE);
}

/* The scalar color conversion is built where the NEON conversion is not,   */
/* or for the DEBUG self-check that compares the two.                       */
#if !JPEGN_NEON_COLOR || (defined(DEBUG) && DEBUG)

/*----------------------------------------------------------------------------*/
/* Jpeg_BuildYCbCrPlanes:                                                     */
/*                                                                            */
/* Converts an RGB image into three separate sample planes: luma,             */
/* then the two chroma differences.                                           */
/*                                                                            */
/* SEPARATE PLANES RATHER THAN INTERLEAVED SAMPLES, because that is           */
/* what the rest of the encoder wants.  Blocks are gathered one               */
/* component at a time, and Jpeg_LoadBlockForEncode already reads a           */
/* plane -- so producing planes here means the grayscale path's block         */
/* loader, transform, quantiser and entropy coder are all reused              */
/* unchanged for color.  Interleaving would have forced a second              */
/* loader that strides by three.                                              */
/*                                                                            */
/* CHROMA IS STORED OFFSET BY 128, NOT CENTRED ON ZERO.  The maths            */
/* produces a difference around zero, and the format stores it with           */
/* 128 added so it fits an unsigned byte like every other sample.             */
/* That matters because Jpeg_LoadBlockForEncode then subtracts 128            */
/* from EVERY plane as its level shift -- so chroma arrives at the            */
/* transform centred on zero again, which is where it belongs.                */
/* Storing it centred here would double-shift it and turn a neutral           */
/* grey into a strong color cast.                                             */
/*                                                                            */
/* NOTHING IS CLAMPED: the fixed-point arithmetic keeps every result inside   */
/* 0..255 (the chroma's centre is added with a half less one, so a            */
/* full-scale blue gives exactly 255).  A result past 255 would wrap to 0 --  */
/* a severe color error in the most saturated part of the picture -- which    */
/* is why that bias is exact rather than a round 128.5.                       */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn      : an RGB image, three channels, 8-bit.                      */
/*     arrYOut    : receives width * height luma samples.                     */
/*     arrCbOut   : receives the same count of Cb samples.                    */
/*     arrCrOut   : and of Cr.                                                */
/*                                                                            */
/* Returns:                                                                   */
/*     void       : the three planes are filled.                              */
/*----------------------------------------------------------------------------*/
static void Jpeg_BuildYCbCrPlanes(const IMG_strctBuffer *imgIn, uint8_t arrYOut[],
    uint8_t arrCbOut[], uint8_t arrCrOut[])
{
    int iRed;
    int iGreen;
    int iBlue;
    int iChromaBias;
    int iCount;
    int iBase;
    int i;

    /* The buffer is tightly packed, so one index walks all of it. */
    iCount = imgIn->IMG_iWidth * imgIn->IMG_iHeight;

    /* FIXED POINT, as the IJG's jccolor.c: each share scaled by 1 <<           */
    /* JPEG_RGB_FIX_BITS, the sum shifted back.  The chroma's centre is added   */
    /* at the same scale with a half less one, which rounds and keeps every     */
    /* result inside 0..255 (a full-scale blue gives exactly 255), so no        */
    /* clamp is needed -- integer arithmetic in place of three double sums a    */
    /* pixel.                                                                   */
    iChromaBias = (JPEG_CHROMA_CENTRE << JPEG_RGB_FIX_BITS) + JPEG_RGB_FIX_HALF - 1;

    for (i = 0; i < iCount; i++)
    {   /* One pixel per iteration: its three interleaved samples. */
        iBase = i * 3;
        iRed   = imgIn->IMG_pSamples8[iBase];
        iGreen = imgIn->IMG_pSamples8[iBase + 1];
        iBlue  = imgIn->IMG_pSamples8[iBase + 2];

        /* Luma, which needs no centre added, rounded by a half. */
        arrYOut[i] = (uint8_t)(((JPEG_RGB_FIX_Y_RED * iRed) + (JPEG_RGB_FIX_Y_GREEN * iGreen)
                                + (JPEG_RGB_FIX_Y_BLUE * iBlue) + JPEG_RGB_FIX_HALF) >> JPEG_RGB_FIX_BITS);

        /* The chroma centre is added here and taken away again by   */
        /* the block loader's level shift.                           */
        arrCbOut[i] = (uint8_t)(((JPEG_RGB_FIX_HALF_SHARE * iBlue) - (JPEG_RGB_FIX_CB_RED * iRed)
                                 - (JPEG_RGB_FIX_CB_GREEN * iGreen) + iChromaBias) >> JPEG_RGB_FIX_BITS);

        /* The other difference, centred the same way. */
        arrCrOut[i] = (uint8_t)(((JPEG_RGB_FIX_HALF_SHARE * iRed) - (JPEG_RGB_FIX_CR_GREEN * iGreen)
                                 - (JPEG_RGB_FIX_CR_BLUE * iBlue) + iChromaBias) >> JPEG_RGB_FIX_BITS);
    }
}

#endif

/*----------------------------------------------------------------------------*/
/* JPEG_DefaultEncodeOptions:                                                 */
/*                                                                            */
/* Builds a JPEGOPT_strctEncodeOptions carrying the documented defaults.      */
/*                                                                            */
/* A null options argument already means the defaults, but a caller           */
/* who wants to START from the defaults and change ONE field needs a          */
/* way to ask what they are, rather than hard-coding them at the call         */
/* site.                                                                      */
/*                                                                            */
/* Not a Try function: it cannot fail.                                        */
/*                                                                            */
/* Arguments:                                                                 */
/*     None.                                                                  */
/*                                                                            */
/* Returns:                                                                   */
/*     JPEGOPT_strctEncodeOptions : quality JPEG_QUALITY_DEFAULT, no chroma   */
/*                                  subsampling (JPEG_SUBSAMPLE_444).         */
/*----------------------------------------------------------------------------*/
JPEGOPT_strctEncodeOptions JPEG_DefaultEncodeOptions(void)
{
    JPEGOPT_strctEncodeOptions optNew;

    /* A fresh value each time, so a caller's change stays its own. */
    optNew.JPEGOPT_iQuality     = JPEG_QUALITY_DEFAULT;
    optNew.JPEGOPT_iSubsampling = JPEG_SUBSAMPLE_444;

    /* The same settings a null options argument selects. */
    return(optNew);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_TryResolveSamplingFactors:                                            */
/*                                                                            */
/* Turns a requested subsampling mode into the per-component                  */
/* horizontal and vertical sampling factors the frame header carries.         */
/*                                                                            */
/* THE FACTORS ARE RELATIVE, NOT ABSOLUTE, which is the thing about           */
/* this corner of the format most easily got backwards. For subsampling,      */
/* luma gets the LARGER factor and chroma 1x1; the ratio between them is      */
/* what says the chroma planes are smaller.  4:2:0 is luma 2x2, not           */
/* chroma 0.5 -- there is no way to express a fraction, so the                */
/* reduction is written as luma being sampled more often.  Inverting          */
/* this produces a file whose chroma is claimed to be LARGER than its         */
/* luma. Such relative sampling can be represented; this encoder              */
/* emits only its three named modes.                                          */
/*                                                                            */
/* A GRAYSCALE IMAGE CANNOT BE SUBSAMPLED and asking is refused rather than   */
/* ignored.  There is no chroma to reduce, so honouring the request would     */
/* mean writing a 2x2 luma factor with no second component to be larger       */
/* THAN -- a factor that says nothing, since a lone component's scan is       */
/* walked one block at a time whatever its factor.  Refusing names the        */
/* contradiction instead of silently producing it.                            */
/*                                                                            */
/* The factors go into the caller's two arrays, JPEG_MAX_COMPONENTS ints      */
/* each on its stack: nothing is allocated.                                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     iSubsampling : JPEG_SUBSAMPLE_444, _422 or _420.                       */
/*     iComponents  : 1 or 3.                                                 */
/*     arrHOut      : receives one horizontal factor per component.           */
/*     arrVOut      : and one vertical.                                       */
/*     sReason      : receives the cause when the return is false.            */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when resolved; FALSE for an unknown mode or a grayscale     */
/*           image asked to subsample.                                        */
/*----------------------------------------------------------------------------*/
static int Jpeg_TryResolveSamplingFactors(int iSubsampling, int iComponents, int arrHOut[],
    int arrVOut[], char sReason[])
{
    int iLumaH;
    int iLumaV;
    int c;

    /* No reason yet; the caller's arrays are written only on success. */
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    if (iSubsampling == JPEG_SUBSAMPLE_444)
    {   /* Every component sampled equally. */
        iLumaH = 1;
        iLumaV = 1;
    }
    else if (iSubsampling == JPEG_SUBSAMPLE_422)
    {   /* Chroma halved horizontally only. */
        iLumaH = 2;
        iLumaV = 1;
    }
    else if (iSubsampling == JPEG_SUBSAMPLE_420)
    {   /* Chroma halved on both axes. */
        iLumaH = 2;
        iLumaV = 2;
    }
    else
    {   /* A mode this library does not define. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: subsampling mode %d is not one of JPEG_SUBSAMPLE_444, _422 or _420", iSubsampling);
        return(FALSE);
    }

    if (iComponents == 1 && iSubsampling != JPEG_SUBSAMPLE_444)
    {   /* A grayscale image asked to subsample: refused, as it has no   */
        /* chroma to reduce.                                             */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: a grayscale image has no chroma to subsample, so only JPEG_SUBSAMPLE_444 is meaningful for it");
        return(FALSE);
    }

    /* Component 0 is luma, with the larger factor when subsampling;   */
    /* each chroma component is 1x1 against it.                        */
    arrHOut[0] = iLumaH;
    arrVOut[0] = iLumaV;

    for (c = 1; c < iComponents; c++)
    {   /* One chroma component per iteration. */
        arrHOut[c] = 1;
        arrVOut[c] = 1;
    }

    /* Factors a frame header can carry and an MCU walk can use. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_DownsamplePlane:                                                      */
/*                                                                            */
/* Reduces a full-resolution plane by averaging each iHs by iVs group         */
/* of samples into one.                                                       */
/*                                                                            */
/* AVERAGING, NOT POINT SAMPLING, and that is the whole substance of          */
/* this function.  Taking every other sample is a one-line alternative that   */
/* keeps one sample of each group rather than folding the group in, so        */
/* chroma edges can alias -- a red-to-blue boundary can pick up a staircase   */
/* that was never in the source.  libjpeg-turbo's jcsample.c averages too     */
/* (h2v2_downsample), with an alternating rounding bias where this adds half  */
/* the divisor.                                                               */
/*                                                                            */
/* THE SOURCE COORDINATES ARE CLAMPED, not skipped, for the group             */
/* that hangs off the right or bottom edge.  An odd-width image at            */
/* 4:2:0 has a final chroma column whose group is half outside the            */
/* picture; clamping repeats the last real sample, which is the same          */
/* choice Jpeg_LoadBlockForEncode makes for the same reason.  Averaging in    */
/* a zero instead would pull chroma toward its zero-coded extreme at a        */
/* partial edge -- an effect invisible on the even sizes a casual test uses.  */
/*                                                                            */
/* THE ROUNDING ADDS HALF THE DIVISOR before dividing, so a group averaging   */
/* 127.5 becomes 128 rather than 127.  Truncating instead would bias every    */
/* sample downward, by up to (iDivisor-1)/iDivisor of a count -- three        */
/* quarters for a 2x2 group (a sum of 511 gives 127 where 127.75 was          */
/* wanted) -- which across a plane can be a faint color cast.                 */
/*                                                                            */
/* Not a Try function: every dimension is derived from the frame              */
/* geometry, which was validated before any of this ran.                      */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrFullIn : the full-resolution plane.                                 */
/*     iFullW    : its width in samples.                                      */
/*     iFullH    : its height.                                                */
/*     iHs       : how many source columns make one output column.            */
/*     iVs       : how many source rows make one output row.                  */
/*     arrOut    : receives iOutW by iOutH samples.                           */
/*     iOutW     : the reduced width.                                         */
/*     iOutH     : the reduced height.                                        */
/*                                                                            */
/* Returns:                                                                   */
/*     void      : the reduced plane is filled.                               */
/*----------------------------------------------------------------------------*/
static void Jpeg_DownsamplePlane(const uint8_t arrFullIn[], int iFullW, int iFullH, int iHs,
    int iVs, uint8_t arrOut[], int iOutW, int iOutH)
{
    int iSum;
    int iDivisor;
    int iSourceX;
    int iSourceY;
    int x;
    int y;
    int iDx;
    int iDy;

    /* A group always counts this many samples, clamped ones included. */
    iDivisor = iHs * iVs;

    for (y = 0; y < iOutH; y++)
    {   /* One output row per iteration. */
        for (x = 0; x < iOutW; x++)
        {   /* One output sample per iteration: its group's sum. */
            iSum = 0;

            for (iDy = 0; iDy < iVs; iDy++)
            {   /* One source row of the group. */
                iSourceY = (y * iVs) + iDy;

                if (iSourceY >= iFullH)
                {   /* Past the bottom: repeat the last real row. */
                    iSourceY = iFullH - 1;
                }

                for (iDx = 0; iDx < iHs; iDx++)
                {   /* One source column of the group. */
                    iSourceX = (x * iHs) + iDx;

                    if (iSourceX >= iFullW)
                    {   /* Past the right: repeat the last column. */
                        iSourceX = iFullW - 1;
                    }

                    /* This sample joins the group's sum. */
                    iSum = iSum +
                           (int)arrFullIn[(iSourceY * iFullW) + iSourceX];
                }
            }

            /* Half the divisor rounds to nearest instead of down. */
            arrOut[(y * iOutW) + x] =
                (uint8_t)((iSum + (iDivisor / 2)) / iDivisor);
        }
    }
}

/*----------------------------------------------------------------------------*/
/* Jpeg_WriteMarkerSegments:                                                  */
/*                                                                            */
/* Writes everything before the entropy data: SOI, a JFIF APP0, the           */
/* quantisation tables, the frame header, the Huffman tables and the          */
/* scan header.                                                               */
/*                                                                            */
/* THE DQT IS WRITTEN IN ZIG-ZAG ORDER while the table is HELD in             */
/* natural order, and that conversion happens here and nowhere else.          */
/* The format defines the segment's 64 bytes as the zig-zag sequence;         */
/* the quantiser wants natural indexing.  Getting this backwards              */
/* produces a file whose own decoder undoes the wrong divisor per             */
/* coefficient -- an image that is recognisable and wrong in a way            */
/* that looks like a transform bug. A correctly scattering decoder            */
/* does not cancel a wrong write permutation, so this library's own           */
/* round trip can expose it too.                                              */
/*                                                                            */
/* A SEGMENT'S DECLARED LENGTH INCLUDES ITS OWN TWO BYTES, the same           */
/* trap the decoder above documents from the other side.                      */
/*                                                                            */
/* ONE COMPONENT OR THREE, and the shape follows from that alone.             */
/* A grayscale file carries one DQT, two DHTs and a one-component             */
/* SOF and SOS; a color one carries two DQTs, four DHTs and three             */
/* components, with the sampling factors the caller asked for.                */
/* Everything else is identical, which is why this is one                     */
/* function with a count rather than two that would drift.                    */
/*                                                                            */
/* THE COMPONENT IDS ARE 1, 2, 3.  The decoder treats ids 'R', 'G',           */
/* 'B' as meaning raw RGB (Jpeg_IsRawRgb), so writing those here              */
/* would make our own reader skip the color transform on our own              */
/* file.                                                                      */
/*                                                                            */
/* THE SAMPLING FACTORS ARE PASSED IN rather than assumed to be 1x1.          */
/* They are the ONLY thing in the header that tells a decoder the chroma      */
/* planes are smaller than the image, so a file whose factors say 1x1 while   */
/* its scan carries subsampled data is decoded with the wrong block layout:   */
/* a decoder reads one block per component per MCU where the file wrote       */
/* more.  The result can be scrambled or incomplete; its exact appearance     */
/* is not fixed.                                                              */
/*                                                                            */
/* Arguments:                                                                 */
/*     bwOut          : the file under construction.                          */
/*     iWidth         : image width in pixels.                                */
/*     iHeight        : image height.                                         */
/*     iComponents    : 1 for grayscale, 3 for color.                         */
/*     arrQuantLuma   : the luma quantisation table, NATURAL order.           */
/*     arrQuantChroma : the chroma one, or NULL when grayscale.               */
/*     arrH           : per-component horizontal sampling factor.             */
/*     arrV           : per-component vertical sampling factor.               */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when every segment is written; FALSE when the writer        */
/*           refuses an append, nothing after it written.                     */
/*----------------------------------------------------------------------------*/
static int Jpeg_WriteMarkerSegments(BYTEW_strctWriter *bwOut, int iWidth, int iHeight,
    int iComponents, const int arrQuantLuma[], const int arrQuantChroma[], const int arrH[],
    const int arrV[])
{
    int iTable;
    int c;

    /* SOI. */
    if (!BYTEW_WriteU8(bwOut, 0xFF) ||
        !BYTEW_WriteU8(bwOut, JPEG_MARKER_SOI))
    {   /* An append refused: FALSE, nothing more written. */
        return(FALSE);
    }

    /* APP0, the JFIF identity, so a reader takes the file as YCbCr    */
    /* (Jpeg_IsRawRgb's own test).  Its 16 declared bytes, in order:   */
    /* the length, the tag "JFIF" with its terminator, version 1.1,    */
    /* density units 0 so the 1:1 ratio is all that is meant, and a    */
    /* thumbnail of 0 by 0.                                            */
    if (!BYTEW_WriteU8(bwOut, 0xFF) ||
        !BYTEW_WriteU8(bwOut, JPEG_MARKER_APP0) ||
        !BYTEW_WriteU16BE(bwOut, 16) ||
        !BYTEW_WriteU8(bwOut, 0x4A) ||
        !BYTEW_WriteU8(bwOut, 0x46) ||
        !BYTEW_WriteU8(bwOut, 0x49) ||
        !BYTEW_WriteU8(bwOut, 0x46) ||
        !BYTEW_WriteU8(bwOut, 0x00) ||
        !BYTEW_WriteU8(bwOut, 1) ||
        !BYTEW_WriteU8(bwOut, 1) ||
        !BYTEW_WriteU8(bwOut, 0) ||
        !BYTEW_WriteU16BE(bwOut, 1) ||
        !BYTEW_WriteU16BE(bwOut, 1) ||
        !BYTEW_WriteU8(bwOut, 0) ||
        !BYTEW_WriteU8(bwOut, 0))
    {   /* An append refused: FALSE, nothing more written. */
        return(FALSE);
    }

    /* DQT: one table for grayscale, two for color. */
    if (!Jpeg_WriteDqtSegment(bwOut, 0, arrQuantLuma))
    {   /* An append refused: FALSE, nothing more written. */
        return(FALSE);
    }

    if (iComponents == 3)
    {   /* Chroma gets its own quantisation table. */
        if (!Jpeg_WriteDqtSegment(bwOut, 1, arrQuantChroma))
        {   /* An append refused: FALSE, nothing more written. */
            return(FALSE);
        }
    }

    /* SOF0: baseline, 8-bit, whatever the sampling factors say. */
    if (!BYTEW_WriteU8(bwOut, 0xFF) ||
        !BYTEW_WriteU8(bwOut, JPEG_MARKER_SOF0) ||
        !BYTEW_WriteU16BE(bwOut, 2 + 1 + 2 + 2 + 1 + (3 * iComponents)) ||
        !BYTEW_WriteU8(bwOut, JPEG_SUPPORTED_PRECISION))
    {   /* An append refused: FALSE, nothing more written. */
        return(FALSE);
    }

    /* HEIGHT BEFORE WIDTH.  The only field order in this library    */
    /* that is not width-first, and invisible on a square image.     */
    /* Each fits its 16 bits: every encode entry refuses a side      */
    /* past JPEG_SOF_MAX_SIDE (Jpeg_TryPlanEncode) before anything   */
    /* is written.                                                   */
    if (!BYTEW_WriteU16BE(bwOut, iHeight) ||
        !BYTEW_WriteU16BE(bwOut, iWidth))
    {   /* An append refused: FALSE, nothing more written. */
        return(FALSE);
    }

    /* How many descriptors follow. */
    if (!BYTEW_WriteU8(bwOut, iComponents))
    {   /* An append refused: FALSE, nothing more written. */
        return(FALSE);
    }

    for (c = 0; c < iComponents; c++)
    {   /* One three-byte descriptor per component. */
        if (c == 0)
        {   /* Luma uses quantisation table 0. */
            iTable = 0;
        }
        else
        {   /* Both chroma planes share table 1. */
            iTable = 1;
        }

        /* The id: 1, 2, 3 by position. */
        if (!BYTEW_WriteU8(bwOut, c + 1))
        {   /* An append refused: FALSE, nothing more written. */
            return(FALSE);
        }

        /* Horizontal factor in the high nibble, vertical in the low. */
        if (!BYTEW_WriteU8(bwOut, ((arrH[c] & 0x0F) << 4) | (arrV[c] & 0x0F)))
        {   /* An append refused: FALSE, nothing more written. */
            return(FALSE);
        }

        /* The quantisation table chosen above. */
        if (!BYTEW_WriteU8(bwOut, iTable))
        {   /* An append refused: FALSE, nothing more written. */
            return(FALSE);
        }
    }

    /* The Huffman tables, written from the same arrays the encoder's   */
    /* own codes were expanded from -- so the file and the encoder      */
    /* cannot disagree about them.                                      */
    if (!Jpeg_WriteDhtSegment(bwOut, 0x00, JPEG_arrDcLumaBits,
                              JPEG_arrDcLumaVals, (int)sizeof(JPEG_arrDcLumaVals)) ||
        !Jpeg_WriteDhtSegment(bwOut, 0x10, JPEG_arrAcLumaBits,
                              JPEG_arrAcLumaVals, (int)sizeof(JPEG_arrAcLumaVals)))
    {   /* An append refused: FALSE, nothing more written. */
        return(FALSE);
    }

    if (iComponents == 3)
    {   /* Chroma's own pair, at table id 1 in each class. */
        if (!Jpeg_WriteDhtSegment(bwOut, 0x01, JPEG_arrDcChromaBits,
                                  JPEG_arrDcChromaVals, (int)sizeof(JPEG_arrDcChromaVals)) ||
            !Jpeg_WriteDhtSegment(bwOut, 0x11, JPEG_arrAcChromaBits,
                                  JPEG_arrAcChromaVals, (int)sizeof(JPEG_arrAcChromaVals)))
        {   /* An append refused: FALSE, nothing more written. */
            return(FALSE);
        }
    }

    /* SOS: every component, then the three baseline bytes 0, 63, 0   */
    /* that say "every coefficient, no successive approximation".     */
    if (!BYTEW_WriteU8(bwOut, 0xFF) ||
        !BYTEW_WriteU8(bwOut, JPEG_MARKER_SOS) ||
        !BYTEW_WriteU16BE(bwOut, 2 + 1 + (2 * iComponents) + 3) ||
        !BYTEW_WriteU8(bwOut, iComponents))
    {   /* An append refused: FALSE, nothing more written. */
        return(FALSE);
    }

    for (c = 0; c < iComponents; c++)
    {   /* One two-byte selector pair per component. */
        if (c == 0)
        {   /* Luma selects id 0 in both classes. */
            iTable = 0x00;
        }
        else
        {   /* Chroma selects id 1 in both: DC high nibble, AC low. */
            iTable = 0x11;
        }

        /* The id, matching SOF, and the selector byte. */
        if (!BYTEW_WriteU8(bwOut, c + 1) ||
            !BYTEW_WriteU8(bwOut, iTable))
        {   /* An append refused: FALSE, nothing more written. */
            return(FALSE);
        }
    }

    /* Ss 0, Se 63, and one byte holding Ah and Al, both zero. */
    if (!BYTEW_WriteU8(bwOut, 0) ||
        !BYTEW_WriteU8(bwOut, JPEG_MAX_SPECTRAL) ||
        !BYTEW_WriteU8(bwOut, 0))
    {   /* An append refused: FALSE, nothing more written. */
        return(FALSE);
    }

    /* Every field belonging to this segment sequence was appended successfully. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_WriteDqtSegment:                                                      */
/*                                                                            */
/* Writes one quantisation table, converting it from the natural              */
/* order the encoder holds into the zig-zag order the format defines.         */
/*                                                                            */
/* ONE FUNCTION FOR BOTH TABLES, because a second inline copy of the          */
/* zig-zag conversion is exactly the duplication that eventually              */
/* disagrees with itself.  A copy that drifted would write divisors into      */
/* the wrong slots, and any decoder -- this library's own among them --       */
/* reading them in the format's order would dequantise with divisors the      */
/* encoder never used.                                                        */
/*                                                                            */
/* Arguments:                                                                 */
/*     bwOut      : the file under construction.                              */
/*     iTableId   : 0 for luma, 1 for chroma.                                 */
/*     arrQuantIn : the table, NATURAL order.                                 */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the segment is written; FALSE when the writer          */
/*           refuses an append, nothing after it written.                     */
/*----------------------------------------------------------------------------*/
static int Jpeg_WriteDqtSegment(BYTEW_strctWriter *bwOut, int iTableId, const int arrQuantIn[])
{
    int i;

    /* The marker, and a length of itself, the spec byte and 64 entries. */
    if (!BYTEW_WriteU8(bwOut, 0xFF) ||
        !BYTEW_WriteU8(bwOut, JPEG_MARKER_DQT) ||
        !BYTEW_WriteU16BE(bwOut, 2 + 1 + JPEG_BLOCK_SAMPLES))
    {   /* An append refused: FALSE, nothing more written. */
        return(FALSE);
    }

    /* Precision 0 means 8-bit entries; the id is the low nibble. */
    if (!BYTEW_WriteU8(bwOut, iTableId & 0x0F))
    {   /* An append refused: FALSE, nothing more written. */
        return(FALSE);
    }

    for (i = 0; i < JPEG_BLOCK_SAMPLES; i++)
    {   /* The segment carries the table in ZIG-ZAG order. */
        if (!BYTEW_WriteU8(bwOut, arrQuantIn[(int)JPEG_arrDezigzag[i]]))
        {   /* An append refused: FALSE, nothing more written. */
            return(FALSE);
        }
    }

    /* Every field belonging to this segment sequence was appended successfully. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_WriteDhtSegment:                                                      */
/*                                                                            */
/* Writes one DHT segment from a BITS / VALS specification table.             */
/*                                                                            */
/* THE SEGMENT CARRIES THE SPECIFICATION TABLE, NOT THE EXPANDED              */
/* CODES, and that is the format's design rather than an economy: a           */
/* decoder rebuilds the codes canonically from the counts, which is           */
/* the trap the decoder above documents on the reading side.  So              */
/* the bytes written here are literally the Annex K arrays.                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     bwOut       : the file under construction.                             */
/*     iTcTh       : class in the high nibble, table id in the low.           */
/*     arrBits     : sixteen counts.                                          */
/*     arrVals     : the symbols, in code order.                              */
/*     iValsLength : how many symbols arrVals holds.                          */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the segment is written; FALSE when the writer          */
/*           refuses an append, nothing after it written.                     */
/*----------------------------------------------------------------------------*/
static int Jpeg_WriteDhtSegment(BYTEW_strctWriter *bwOut, int iTcTh, const uint8_t arrBits[],
    const uint8_t arrVals[], int iValsLength)
{
    int i;

    /* The marker, the length counting itself, and the class and id. */
    if (!BYTEW_WriteU8(bwOut, 0xFF) ||
        !BYTEW_WriteU8(bwOut, JPEG_MARKER_DHT) ||
        !BYTEW_WriteU16BE(bwOut, 2 + 1 + JPEG_HUFFMAN_LENGTHS + iValsLength) ||
        !BYTEW_WriteU8(bwOut, iTcTh))
    {   /* An append refused: FALSE, nothing more written. */
        return(FALSE);
    }

    for (i = 0; i < JPEG_HUFFMAN_LENGTHS; i++)
    {   /* The sixteen length counts. */
        if (!BYTEW_WriteU8(bwOut, (int)arrBits[i]))
        {   /* An append refused: FALSE, nothing more written. */
            return(FALSE);
        }
    }

    for (i = 0; i < iValsLength; i++)
    {   /* Then the symbols they name. */
        if (!BYTEW_WriteU8(bwOut, (int)arrVals[i]))
        {   /* An append refused: FALSE, nothing more written. */
            return(FALSE);
        }
    }

    /* Every field belonging to this segment sequence was appended successfully. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Jpeg_TryPlanEncode:                                                        */
/*                                                                            */
/* The checks and the geometry an encode needs, shared by the sizing function */
/* and the buffer form -- and through them by JPEG_TryEncode, their cover --  */
/* so none can disagree: the request validated (each refusal worded for what  */
/* it refuses), the quality and sampling factors resolved, the MCU grid       */
/* counted and a reduced chroma plane's size worked out (0 when there is      */
/* none: grayscale, or 4:4:4, where the full planes are used as they stand).  */
/* The factors go into the caller's two arrays (JPEG_MAX_COMPONENTS ints      */
/* each, on its stack), written only once the request has passed.             */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn             : the image; NULL is refused.                        */
/*     optIn             : encode options, or NULL for the defaults.          */
/*     piQualityOut      : the resolved quality.                              */
/*     arrHOut           : each component's horizontal factor.                */
/*     arrVOut           : each component's vertical factor.                  */
/*     piMcuCountXOut    : MCUs across, the last partial one counted.         */
/*     piMcuCountYOut    : MCUs down, likewise.                               */
/*     piChromaWidthOut  : a reduced chroma plane's width, or 0.              */
/*     piChromaHeightOut : its height, or 0.                                  */
/*     sReason           : receives the cause when the return is FALSE.       */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the request can be encoded; FALSE with the reason      */
/*           set when it cannot.                                              */
/*----------------------------------------------------------------------------*/
static int Jpeg_TryPlanEncode(const IMG_strctBuffer *imgIn, const JPEGOPT_strctEncodeOptions *optIn,
    int *piQualityOut, int arrHOut[], int arrVOut[], int *piMcuCountXOut, int *piMcuCountYOut,
    int *piChromaWidthOut, int *piChromaHeightOut, char sReason[])
{
    int iSubsampling;

    /* Nothing planned until every check passes, and no reason yet. */
    *piQualityOut = JPEG_QUALITY_DEFAULT;
    *piMcuCountXOut = 0;
    *piMcuCountYOut = 0;
    *piChromaWidthOut = 0;
    *piChromaHeightOut = 0;
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");

    if (imgIn == 0)
    {   /* No image: refused with a reason. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: null input image");
        return(FALSE);
    }

    if (!IMG_TryValidate(imgIn, sReason))
    {   /* A buffer whose fields contradict each other. */
        return(FALSE);
    }

    if (imgIn->IMG_iBitsPerSample != 8)
    {   /* Baseline JPEG is an 8-bit format: this encoder writes an 8-bit   */
        /* SOF0, and narrowing 16-bit samples silently would lose the       */
        /* caller's data, so that conversion is theirs to ask for.          */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: encoding needs 8-bit samples, but this buffer holds %d-bit; convert it first", imgIn->IMG_iBitsPerSample);
        return(FALSE);
    }

    if (imgIn->IMG_iChannels != 1 && imgIn->IMG_iChannels != 3)
    {   /* Two channels is grey-plus-alpha and four is RGBA, and this   */
        /* encoder writes no alpha.  Dropping it silently would be a    */
        /* lossy narrowing; a caller who wants it says so with          */
        /* IMG_TryConvertChannels.                                      */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: encoding needs 1 channel (grayscale) or 3 (color), but this buffer has %d; JPEG cannot carry an alpha channel", imgIn->IMG_iChannels);
        return(FALSE);
    }

    if (imgIn->IMG_iWidth > JPEG_SOF_MAX_SIDE || imgIn->IMG_iHeight > JPEG_SOF_MAX_SIDE)
    {   /* A side SOF's 16-bit height and width cannot hold.  The      */
        /* buffer allows far larger, and writing it would keep only    */
        /* the low 16 bits: a header naming another size over data     */
        /* coded for this one, which decodes wrong and says nothing.   */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the image is %d x %d, but a JPEG side can be at most %d pixels", imgIn->IMG_iWidth, imgIn->IMG_iHeight, JPEG_SOF_MAX_SIDE);
        return(FALSE);
    }

    if (optIn != 0 && optIn->JPEGOPT_iQuality != 0)
    {   /* An explicit quality, clamped inside the scaler; null options    */
        /* or an unset field keep the default set above, so a caller can   */
        /* build the options for its other field alone.                    */
        *piQualityOut = optIn->JPEGOPT_iQuality;
    }

    /* The subsampling: none without options -- the one mode that adds no   */
    /* chroma-reduction loss -- else the caller's, validated next.          */
    iSubsampling = JPEG_SUBSAMPLE_444;

    if (optIn != 0)
    {   /* Whatever the caller named. */
        iSubsampling = optIn->JPEGOPT_iSubsampling;
    }

    if (!Jpeg_TryResolveSamplingFactors(iSubsampling, imgIn->IMG_iChannels,
                                        arrHOut, arrVOut, sReason))
    {   /* A subsampling mode that does not exist, or one asked of a   */
        /* grayscale image.                                            */
        return(FALSE);
    }

    /* The MCU grid, sized by the maxima (the first component's factors)   */
    /* and rounded up so the last partial MCU is still coded.              */
    *piMcuCountXOut = (imgIn->IMG_iWidth + (8 * arrHOut[0]) - 1) / (8 * arrHOut[0]);
    *piMcuCountYOut = (imgIn->IMG_iHeight + (8 * arrVOut[0]) - 1) / (8 * arrVOut[0]);

    if (imgIn->IMG_iChannels == 3 && (arrHOut[1] != arrHOut[0] || arrVOut[1] != arrVOut[0]))
    {   /* Reduced chroma: the plane scaled by the factors' ratio, rounded    */
        /* UP, since a half-resolution plane of an odd side still needs the   */
        /* odd sample.                                                        */
        *piChromaWidthOut  = ((imgIn->IMG_iWidth * arrHOut[1]) + arrHOut[0] - 1) / arrHOut[0];
        *piChromaHeightOut = ((imgIn->IMG_iHeight * arrVOut[1]) + arrVOut[0] - 1) / arrVOut[0];
    }

    /* The request can be encoded. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* JPEG_TryEncodeSizes:                                                       */
/*                                                                            */
/* The sizes JPEG_TryEncodeInto's buffers must have for an image and options  */
/* -- allocate at least the plane sizes.  The output's is a PROVABLE bound,   */
/* not an estimate: an 8 x 8 block codes at most 64 symbols of at most 16     */
/* code bits and 11 magnitude bits, 216 bytes, doubled for the zero byte      */
/* stuffed after every 0xFF, so JPEG_ENCODE_BLOCK_BOUND bytes a block, plus   */
/* JPEG_ENCODE_HEADER_BOUND for the markers and tables.  An output buffer     */
/* that size always holds the file; a smaller one may be passed and holds it  */
/* when the file fits (JPEG_TryEncodeInto).  A bound past the largest signed  */
/* length is refused, though a compressible image might fit: no buffer could  */
/* be promised to hold it.                                                    */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn            : the image; NULL is refused.                         */
/*     optIn            : encode options, or NULL for the defaults.           */
/*     piPlaneBytesOut  : each full color plane's size; 0 for grayscale.      */
/*     piChromaBytesOut : each reduced chroma plane's size; 0 for none.       */
/*     piOutputBytesOut : an output buffer size that always suffices.  A      */
/*                        NULL among the three is refused.                    */
/*     sReason          : receives the cause when the return is FALSE.        */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the image can be encoded and the sizes are set;        */
/*           FALSE with the reason set (the sizes 0 when all three output     */
/*           pointers were given).                                            */
/*----------------------------------------------------------------------------*/
int JPEG_TryEncodeSizes(const IMG_strctBuffer *imgIn, const JPEGOPT_strctEncodeOptions *optIn,
    int *piPlaneBytesOut, int *piChromaBytesOut, int *piOutputBytesOut, char sReason[])
{
    int aiH[JPEG_MAX_COMPONENTS];
    int aiV[JPEG_MAX_COMPONENTS];
    int iQuality;
    int iMcuCountX;
    int iMcuCountY;
    int iChromaWidth;
    int iChromaHeight;
    int64_t lBlocks;
    int64_t lOutput;
    int c;
    int bResult;

    if (piPlaneBytesOut == 0 || piChromaBytesOut == 0 || piOutputBytesOut == 0)
    {   /* The three sizes travel together; without somewhere to put them, refused. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: missing size outputs");
        return(FALSE);
    }

    /* Nothing sized until the plan holds; the factors are this stack's. */
    *piPlaneBytesOut = 0;
    *piChromaBytesOut = 0;
    *piOutputBytesOut = 0;
    bResult = FALSE;

    if (!Jpeg_TryPlanEncode(imgIn, optIn, &iQuality, aiH, aiV, &iMcuCountX, &iMcuCountY,
                            &iChromaWidth, &iChromaHeight, sReason))
    {   /* A request the encoder refuses. */
        goto JPEG_TryEncodeSizes_cleanup;
    }

    /* The blocks every MCU carries, over the whole grid, in 64 bits. */
    lBlocks = 0;

    for (c = 0; c < imgIn->IMG_iChannels; c++)
    {   /* One component per iteration: its h x v blocks per MCU. */
        lBlocks = lBlocks + ((int64_t)aiH[c] * (int64_t)aiV[c]);
    }

    lBlocks = lBlocks * (int64_t)iMcuCountX * (int64_t)iMcuCountY;
    lOutput = (int64_t)JPEG_ENCODE_HEADER_BOUND + (lBlocks * (int64_t)JPEG_ENCODE_BLOCK_BOUND);

    if (lOutput > (int64_t)INT_MAX)
    {   /* A bound past any signed length: too large to promise a buffer for. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the encoded data of this image could pass the largest array");
        goto JPEG_TryEncodeSizes_cleanup;
    }

    if (imgIn->IMG_iChannels == 3)
    {   /* Color: three full planes (validated images keep width x height in   */
        /* range); reduced chroma when subsampled.                             */
        *piPlaneBytesOut  = (int)((int64_t)imgIn->IMG_iWidth * (int64_t)imgIn->IMG_iHeight);
        *piChromaBytesOut = iChromaWidth * iChromaHeight;
    }

    /* The output figure, and the sizes are set. */
    *piOutputBytesOut = (int)lOutput;
    bResult = TRUE;

JPEG_TryEncodeSizes_cleanup:
    /* Nothing to release: the factors are on this stack.  The sizes when   */
    /* TRUE; zeros and a reason when FALSE.                                 */
    return(bResult);
}

/*----------------------------------------------------------------------------*/
/* JPEG_TryEncodeInto:                                                        */
/*                                                                            */
/* JPEG_TryEncode's work into the CALLER's buffers, so a hot path (a screen   */
/* camera encoding every changed frame) allocates nothing sized by the image. */
/* Each plane buffer is the size JPEG_TryEncodeSizes states OR LARGER, its    */
/* length passed beside it; a shorter one is refused.  For a grayscale image  */
/* the plane buffers are not used (its samples are its luma plane), and at    */
/* 4:4:4 the reduced chroma buffers are not used; those may be null.  The     */
/* OUTPUT's size cannot be known before the encode, so any output buffer is   */
/* taken: one of the stated bound always holds the file, and a smaller one    */
/* holds it when it fits; when it does not, the encode is refused with        */
/* *pbOverflowOut set, so a caller can retry with a larger buffer (the cover  */
/* does).  The output goes into mbufOut's window -- iOutCapacity bytes from   */
/* iOutOffset -- through a writer that never grows (BYTEW_OverBuffer), so     */
/* nothing outside the window is touched.  The scaled tables and the          */
/* sampling factors are on this function's stack (a few hundred bytes, fixed  */
/* sizes), so the encode allocates nothing.                                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn          : the image to encode; NULL is refused.                 */
/*     optIn          : encode options, or NULL for the defaults.             */
/*     mbufFullY      : the luma plane's buffer (color only).                 */
/*     mbufFullCb     : the full Cb plane's buffer (color only).              */
/*     mbufFullCr     : the full Cr plane's buffer (color only).              */
/*     mbufCb         : the reduced Cb plane's buffer (subsampled only).      */
/*     mbufCr         : the reduced Cr plane's buffer (subsampled only).      */
/*     mbufOut        : the output buffer the window lies in; NULL is         */
/*                      refused.                                              */
/*     iOutOffset     : where in it the JPEG starts.                          */
/*     iOutCapacity   : how many bytes from there it may take, any size; the  */
/*                      window must lie inside mbufOut.                       */
/*     piOutLengthOut : receives the JPEG's length from iOutOffset; 0 on      */
/*                      failure.  NULL is refused, as for the next.           */
/*     pbOverflowOut  : receives TRUE when the refusal is only that the file  */
/*                      did not fit the window.                               */
/*     sReason        : receives the cause when the return is FALSE.          */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when a complete JPEG is in the window; FALSE with the       */
/*           reason, and *pbOverflowOut TRUE when the window was too small.   */
/*----------------------------------------------------------------------------*/
int JPEG_TryEncodeInto(const IMG_strctBuffer *imgIn, const JPEGOPT_strctEncodeOptions *optIn,
    IMG_strctBytes mbufFullY, IMG_strctBytes mbufFullCb, IMG_strctBytes mbufFullCr, IMG_strctBytes mbufCb, IMG_strctBytes mbufCr, IMG_strctBytes mbufOut, int iOutOffset, int iOutCapacity, int *piOutLengthOut, int *pbOverflowOut, char sReason[])
{
    uint8_t *pFullY;
    int iFullYLength;
    uint8_t *pFullCb;
    int iFullCbLength;
    uint8_t *pFullCr;
    int iFullCrLength;
    uint8_t *pCb;
    int iCbLength;
    uint8_t *pCr;
    int iCrLength;
    uint8_t *pOut;
    int iOutLength;
    char sPrefix[sizeof("JPEG: MCU (,) component  block (,): ") + (5 * sizeof(int) * CHAR_BIT)];

    BYTEW_strctWriter bwOut;
    JPEGBW_strctBitWriter bwBits;
    JPEGET_strctEncoderTables *tblUse;
    uint8_t *arrPlanes[JPEG_MAX_COMPONENTS];
    uint8_t *pFullUse;
    uint8_t *pReducedUse;
    int arrBlock[JPEG_BLOCK_SAMPLES];
    int aiZigzag[JPEG_BLOCK_SAMPLES];
    int aiQuant[JPEG_BLOCK_SAMPLES];
    int aiQuantChroma[JPEG_BLOCK_SAMPLES];
    int *piQuantChroma;
#if !JPEGN_NEON_QUANT
    int *piQuantUse;
#endif
    int aiDcPred[JPEG_MAX_COMPONENTS];
    int aiH[JPEG_MAX_COMPONENTS];
    int aiV[JPEG_MAX_COMPONENTS];
    int aiPlaneWidth[JPEG_MAX_COMPONENTS];
    int aiPlaneHeight[JPEG_MAX_COMPONENTS];
    int iPlaneBytes;
    int iChromaBytes;
    int iOutputBytes;
    int iQuality;
    int iMcuCountX;
    int iMcuCountY;
    int iChromaWidth;
    int iChromaHeight;
    int iComponents;
    int iBlockX;
    int iBlockY;
    int c;
    int x;
    int y;
    int bResult;
#if JPEGN_NEON_QUANT
    int aiDivisorLuma[JPEG_BLOCK_SAMPLES];
    int aiDivisorChroma[JPEG_BLOCK_SAMPLES];
    float afRecipLuma[JPEG_BLOCK_SAMPLES];
    float afRecipChroma[JPEG_BLOCK_SAMPLES];
    int aiNatural[JPEG_BLOCK_SAMPLES];
    int *piDivisorUse;
    float *pfRecipUse;
    int k;
#endif

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pFullY = mbufFullY.IMGBY_pData;
    iFullYLength = mbufFullY.IMGBY_iCount;
    pFullCb = mbufFullCb.IMGBY_pData;
    iFullCbLength = mbufFullCb.IMGBY_iCount;
    pFullCr = mbufFullCr.IMGBY_pData;
    iFullCrLength = mbufFullCr.IMGBY_iCount;
    pCb = mbufCb.IMGBY_pData;
    iCbLength = mbufCb.IMGBY_iCount;
    pCr = mbufCr.IMGBY_pData;
    iCrLength = mbufCr.IMGBY_iCount;
    pOut = mbufOut.IMGBY_pData;
    iOutLength = mbufOut.IMGBY_iCount;

    if (piOutLengthOut == 0 || pbOverflowOut == 0)
    {   /* The length and the overflow answer must have somewhere to go. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: missing encoded output storage");
        return(FALSE);
    }

    /* One cleanup for every refusal; fail closed: no length unless the   */
    /* encode reaches its end, no overflow unless the output is what      */
    /* stops it.  The tables and factors are this stack's, not owned.     */
    piQuantChroma = 0;
    iOutputBytes = 0;
    bResult = FALSE;
    memset(&bwOut, 0, sizeof(bwOut));
    memset(arrPlanes, 0, sizeof(arrPlanes));
    memset(aiPlaneWidth, 0, sizeof(aiPlaneWidth));
    memset(aiPlaneHeight, 0, sizeof(aiPlaneHeight));
    *piOutLengthOut = 0;
    *pbOverflowOut = FALSE;

    if (!JPEG_TryEncodeSizes(imgIn, optIn, &iPlaneBytes, &iChromaBytes, &iOutputBytes,
                             sReason))
    {   /* A request the encoder refuses. */
        goto JPEG_TryEncodeInto_cleanup;
    }

    if (pOut == 0)
    {   /* No output buffer at all: a caller bug, refused before any work. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: no output buffer (up to %d bytes may be needed)", iOutputBytes);
        goto JPEG_TryEncodeInto_cleanup;
    }

    if (iOutLength < 0 || iOutOffset < 0 || iOutCapacity < 0 ||
        iOutOffset > iOutLength || iOutCapacity > iOutLength - iOutOffset)
    {   /* The output window is not inside the caller's buffer: refused in   */
        /* the other encoders' words, before any work.                       */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "%s", "JPEG: the output window does not lie inside its buffer");
        goto JPEG_TryEncodeInto_cleanup;
    }

    if (iOutCapacity < 1)
    {   /* No room at all: the file cannot fit, the same overflow answer a   */
        /* buffer one byte short gets, set here as no writer is made.        */
        *pbOverflowOut = TRUE;
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the output buffer of %d bytes was too small (%d always suffice)", iOutCapacity, iOutputBytes);
        goto JPEG_TryEncodeInto_cleanup;
    }

    if ((iPlaneBytes > 0 && (pFullY == 0 || iFullYLength < iPlaneBytes || pFullCb == 0
            || iFullCbLength < iPlaneBytes || pFullCr == 0 || iFullCrLength < iPlaneBytes))
        || (iChromaBytes > 0 && (pCb == 0 || iCbLength < iChromaBytes || pCr == 0
            || iCrLength < iChromaBytes)))
    {   /* A plane buffer shorter than JPEG_TryEncodeSizes says: refused, the sizes named. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: a plane buffer is too small (planes %d, chroma %d bytes needed)", iPlaneBytes, iChromaBytes);
        goto JPEG_TryEncodeInto_cleanup;
    }

    /* The plan again for its geometry and factors.  The sizing passed      */
    /* it, and it allocates nothing, so it cannot refuse here; its result   */
    /* is still tested rather than assumed.                                 */
    if (!Jpeg_TryPlanEncode(imgIn, optIn, &iQuality, aiH, aiV, &iMcuCountX, &iMcuCountY,
                            &iChromaWidth, &iChromaHeight, sReason))
    {   /* Not reachable after the sizing; refused as the plan says. */
        goto JPEG_TryEncodeInto_cleanup;
    }

    /* One channel is grayscale, three are three planes.  The entropy   */
    /* codes are data, so nothing is set up before the tables below.    */
    iComponents = imgIn->IMG_iChannels;

    /* The luma table always; chroma's only if there is chroma, the      */
    /* pointer staying null for grayscale -- the marker writer and the   */
    /* NEON preparation read that null as "no chroma table".             */
    Jpeg_ScaleQuantTable(JPEG_arrQuantLumaBase, iQuality, aiQuant);

    if (iComponents == 3)
    {   /* Color needs the chroma table as well. */
        Jpeg_ScaleQuantTable(JPEG_arrQuantChromaBase, iQuality, aiQuantChroma);
        piQuantChroma = aiQuantChroma;
    }

#if JPEGN_NEON_QUANT
    /* The NEON quantiser's divisors and reciprocals, made once for the   */
    /* whole encode: luma's always, chroma's when there is chroma.        */
    JPEGN_PrepareQuant(aiQuant, aiDivisorLuma, afRecipLuma);

    if (piQuantChroma != 0)
    {   /* Color: the chroma table's too. */
        JPEGN_PrepareQuant(piQuantChroma, aiDivisorChroma, afRecipChroma);
    }
#endif

    /* The planes, each at ITS OWN size, in the caller's buffers.  A      */
    /* subsampled chroma plane is genuinely smaller than the image --     */
    /* that is the point of subsampling -- its sides the image's scaled   */
    /* by the factors' ratio and rounded UP (the plan did it), since a    */
    /* half-resolution plane of an odd-width image still needs the odd    */
    /* sample.  The views below borrow: nothing here owns a plane.        */
    if (iComponents == 1)
    {   /* Grayscale: the image's samples ARE the luma plane, used directly. */
        arrPlanes[0]     = imgIn->IMG_pSamples8;
        aiPlaneWidth[0]  = imgIn->IMG_iWidth;
        aiPlaneHeight[0] = imgIn->IMG_iHeight;
    }
    else
    {   /* Color: the full planes made in the caller's buffers, then the   */
        /* chroma pair reduced if asked.                                   */
        /*                                                                 */
        /* The three full planes from the picture's RGB: by the NEON       */
        /* conversion (JpegNeon.c, the scalar one's exact values) where    */
        /* the build has it, else by the scalar loop.                      */
#if JPEGN_NEON_COLOR
        JPEGN_BuildYCbCrPlanes(IMG_Bytes(imgIn->IMG_pSamples8, imgIn->IMG_iWidth * imgIn->IMG_iHeight),
                               pFullY, pFullCb, pFullCr);
#else
        Jpeg_BuildYCbCrPlanes(imgIn, pFullY, pFullCb, pFullCr);
#endif

        /* The luma plane is the full one, at the picture's size. */
        arrPlanes[0]     = pFullY;
        aiPlaneWidth[0]  = imgIn->IMG_iWidth;
        aiPlaneHeight[0] = imgIn->IMG_iHeight;

        for (c = 1; c < iComponents; c++)
        {   /* One chroma plane per iteration: the full one at 4:4:4, else reduced into the caller's. */
            if (c == 1)
            {   /* Cb: its full plane and its reduced buffer. */
                pFullUse    = pFullCb;
                pReducedUse = pCb;
            }
            else
            {   /* Cr: likewise. */
                pFullUse    = pFullCr;
                pReducedUse = pCr;
            }

            if (iChromaBytes == 0)
            {   /* 4:4:4: nothing to reduce, so the full plane as it stands. */
                aiPlaneWidth[c]  = imgIn->IMG_iWidth;
                aiPlaneHeight[c] = imgIn->IMG_iHeight;
                arrPlanes[c]     = pFullUse;
            }
            else
            {   /* Subsampled: reduced by the factors' ratio into the caller's buffer. */
                aiPlaneWidth[c]  = iChromaWidth;
                aiPlaneHeight[c] = iChromaHeight;
                arrPlanes[c]     = pReducedUse;
#if JPEGN_NEON_DOWN
                if (aiH[0] / aiH[c] == 2 && aiV[0] / aiV[c] == 2)
                {   /* Halved both ways (4:2:0): the NEON reduction, the   */
                    /* scalar one's exact averages (JpegNeon.c).           */
                    JPEGN_Downsample2x2(pFullUse, imgIn->IMG_iWidth, imgIn->IMG_iHeight,
                                        pReducedUse, iChromaWidth, iChromaHeight);
                }
                else
                {   /* Any other factors: the scalar reduction. */
                    Jpeg_DownsamplePlane(pFullUse, imgIn->IMG_iWidth, imgIn->IMG_iHeight,
                                         aiH[0] / aiH[c], aiV[0] / aiV[c],
                                         pReducedUse, iChromaWidth, iChromaHeight);
                }
#else
                Jpeg_DownsamplePlane(pFullUse, imgIn->IMG_iWidth, imgIn->IMG_iHeight,
                                     aiH[0] / aiH[c], aiV[0] / aiV[c],
                                     pReducedUse, iChromaWidth, iChromaHeight);
#endif
            }
        }
    }

    /* The writer over the caller's output, which never grows: a write past   */
    /* its end is refused and marked as an overflow, read at the exit.        */
    if (!BYTEW_OverBuffer(&bwOut, IMG_Bytes(pOut + iOutOffset, iOutCapacity)))
    {   /* Not reached with the buffer and capacity checked above; kept so   */
        /* no write can go to an unset writer.                               */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not set up the output writer");
        goto JPEG_TryEncodeInto_cleanup;
    }

    /* Everything before the entropy data. */
    if (!Jpeg_WriteMarkerSegments(&bwOut, imgIn->IMG_iWidth, imgIn->IMG_iHeight,
                                  iComponents, aiQuant, piQuantChroma, aiH, aiV))
    {   /* A partial header must not be followed by entropy data. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not append marker segments");
        goto JPEG_TryEncodeInto_cleanup;
    }

    /* The bit sink, the block's work buffers, predictors at zero. */
    JPEGBW_Init(&bwBits, &bwOut);
    memset(arrBlock, 0, sizeof(arrBlock));
    memset(aiZigzag, 0, sizeof(aiZigzag));
    memset(aiDcPred, 0, sizeof(aiDcPred));

    /* THE MCU IS SIZED BY THE MAXIMA, not by any one component (the     */
    /* plan counted the grid that way).  At 4:2:0 it is sixteen pixels   */
    /* square and carries four luma blocks against one of each chroma;   */
    /* at 4:4:4 it is eight square and carries one of each.  The loops   */
    /* below are written in terms of each component's factors so all     */
    /* three layouts are one code path.                                  */
    for (y = 0; y < iMcuCountY; y++)
    {   /* One MCU row per iteration. */
        for (x = 0; x < iMcuCountX; x++)
        {   /* One MCU per iteration. */
            for (c = 0; c < iComponents; c++)
            {   /* THE COMPONENTS INTERLEAVE INSIDE THE MCU: all of   */
                /* component 0's blocks do NOT come first.  Writing   */
                /* them plane by plane produces a file whose every    */
                /* geometry check passes and whose colors are         */
                /* scattered.  So one component per iteration: its    */
                /* tables, then its h x v blocks.                     */
                if (c == 0)
                {   /* Luma: its own tables -- the NEON quantiser's prepared   */
                    /* divisors where that stage is built, else the table.     */
#if JPEGN_NEON_QUANT
                    piDivisorUse = aiDivisorLuma;
                    pfRecipUse = afRecipLuma;
#else
                    piQuantUse = aiQuant;
#endif
                    tblUse = &JPEG_tblEncodeLuma;
                }
                else
                {   /* Both chroma planes share the other set. */
#if JPEGN_NEON_QUANT
                    piDivisorUse = aiDivisorChroma;
                    pfRecipUse = afRecipChroma;
#else
                    piQuantUse = piQuantChroma;
#endif
                    tblUse = &JPEG_tblEncodeChroma;
                }

                for (iBlockY = 0; iBlockY < aiV[c]; iBlockY++)
                {   /* This component's block rows within the MCU. */
                    for (iBlockX = 0; iBlockX < aiH[c]; iBlockX++)
                    {   /* AND ITS COLUMNS: one block per iteration.  A      */
                        /* component contributes h by v blocks to every      */
                        /* MCU, one at 4:4:4 and four for luma at 4:2:0;     */
                        /* coding one block per component regardless would   */
                        /* leave three quarters of the luma unwritten.       */

                        /* That block's samples (its position in its own     */
                        /* plane, which a subsampled chroma plane makes      */
                        /* smaller), its frequencies, then those quantised   */
                        /* into zig-zag order.                               */
#if JPEGN_NEON_LOAD
                        if ((((x * aiH[c]) + iBlockX + 1) * 8) <= aiPlaneWidth[c]
                            && (((y * aiV[c]) + iBlockY + 1) * 8) <= aiPlaneHeight[c])
                        {   /* Wholly inside its plane: the NEON loader, which   */
                            /* needs no clamp (JpegNeon.c).                      */
                            JPEGN_LoadInteriorBlock(arrPlanes[c], aiPlaneWidth[c], (x * aiH[c]) + iBlockX,
                                                    (y * aiV[c]) + iBlockY, arrBlock);
                        }
                        else
                        {   /* On the right or bottom edge: the scalar loader,   */
                            /* whose clamp repeats the last column or row.       */
                            Jpeg_LoadBlockForEncode(arrPlanes[c], aiPlaneWidth[c], aiPlaneHeight[c],
                                                    (x * aiH[c]) + iBlockX, (y * aiV[c]) + iBlockY,
                                                    arrBlock);
                        }
#else
                        Jpeg_LoadBlockForEncode(arrPlanes[c], aiPlaneWidth[c], aiPlaneHeight[c],
                                                (x * aiH[c]) + iBlockX, (y * aiV[c]) + iBlockY,
                                                arrBlock);
#endif
#if JPEGN_NEON_DCT
                        /* The NEON transform (JpegNeon.c), the scalar one's   */
                        /* exact result four rows or columns at a time.        */
                        JPEGN_ForwardDct(arrBlock);
#else
                        Jpeg_ForwardDct(arrBlock);
#endif
#if JPEGN_NEON_QUANT
                        /* The NEON quantiser (JpegNeon.c, the scalar one's     */
                        /* exact quotients) in natural order, then put into     */
                        /* zig-zag order as the scalar quantiser writes them.   */
                        JPEGN_QuantizeNatural(arrBlock, piDivisorUse, pfRecipUse, aiNatural);

                        for (k = 0; k < JPEG_BLOCK_SAMPLES; k++)
                        {   /* One zig-zag position per iteration. */
                            aiZigzag[k] = aiNatural[(int)JPEG_arrDezigzag[k]];
                        }
#else
                        Jpeg_QuantizeToZigzag(arrBlock, piQuantUse, aiZigzag);
#endif

                        /* The entropy coding.  THE DC PREDICTOR IS PER      */
                        /* COMPONENT (aiDcPred indexed by c): one shared     */
                        /* predictor would code each block's DC against      */
                        /* another component's -- wrong from the first       */
                        /* chroma block on -- and the image's colors would   */
                        /* come out wrong across it.                         */
                        if (!Jpeg_TryEncodeBlockEntropy(&bwBits, aiZigzag, aiDcPred, c, tblUse,
                                                        sReason))
                        {   /* The block coder refused -- a symbol the tables   */
                            /* cannot express, or the writer full -- and the    */
                            /* block is named in the reason.                    */
                            Jpeg_SetReason(sPrefix, (int)sizeof(sPrefix), "JPEG: MCU (%d,%d) component %d block (%d,%d): ", x, y, c, iBlockX, iBlockY);
                            Jpeg_PrefixReason(sReason, IMG_REASON_BYTES, sPrefix);
                            goto JPEG_TryEncodeInto_cleanup;
                        }
                    }
                }
            }
        }
    }

    /* The last partial byte is real data and has to go out. */
    if (!JPEGBW_Flush(&bwBits))
    {   /* The last byte refused: no EOI is written, the file incomplete. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not flush entropy output");
        goto JPEG_TryEncodeInto_cleanup;
    }

    /* EOI closes the file. */
    if (!BYTEW_WriteU8(&bwOut, 0xFF) || !BYTEW_WriteU8(&bwOut, JPEG_MARKER_EOI))
    {   /* An EOI byte refused: the file is incomplete. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not append EOI");
        goto JPEG_TryEncodeInto_cleanup;
    }

    /* A complete baseline JPEG in the caller's window, its length handed back. */
    *piOutLengthOut = BYTEW_Length(&bwOut);
    bResult = TRUE;

JPEG_TryEncodeInto_cleanup:
    if (!bResult && bwOut.BYTEW_bOverflow)
    {   /* The refusal came from the file outgrowing the caller's buffer --   */
        /* whichever write met the end -- so it is answered as an overflow,   */
        /* the bound named so the retry knows what always suffices.           */
        *pbOverflowOut = TRUE;
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: the output buffer of %d bytes was too small (%d always suffice)", iOutCapacity, iOutputBytes);
    }

    /* The tables and factors are on this stack; the writer is released   */
    /* without freeing the caller's buffer, which a fixed writer never    */
    /* owns.                                                              */
    BYTEW_Release(&bwOut);

    /* TRUE with the file in the window; FALSE with a reason, and the   */
    /* overflow flag when that was the cause.                           */
    return(bResult);
}

/*----------------------------------------------------------------------------*/
/* JPEG_TryEncode:                                                            */
/*                                                                            */
/* Encodes an IMG_strctBuffer as a baseline JPEG, allocating what it needs.   */
/*                                                                            */
/* THE PUBLIC ENCODE ENTRY POINT for a caller that holds no buffers of its    */
/* own, and the COVER of the buffer form: it sizes the job with               */
/* JPEG_TryEncodeSizes, allocates the planes and an output buffer, encodes    */
/* with JPEG_TryEncodeInto and hands back a copy trimmed to the file -- so    */
/* its bytes are always the buffer form's.  A caller on a hot path calls the  */
/* buffer form itself and keeps its buffers.                                  */
/*                                                                            */
/* IT WRITES GRAYSCALE AND COLOR, at 4:4:4, 4:2:2 and 4:2:0.  Each semantic   */
/* refusal is a statement about the request -- an unrepresentable depth, an   */
/* alpha channel JPEG cannot carry, a subsampling mode that does not exist,   */
/* subsampling asked of an image with no chroma, a side SOF's 16-bit fields   */
/* cannot hold (JPEG_SOF_MAX_SIDE), or an image whose output bound passes the */
/* largest signed length.  An out-of-memory, answered FALSE too (below), is   */
/* the machine's, not the request's.                                          */
/*                                                                            */
/* SIXTEEN-BIT INPUT IS REFUSED.  This encoder writes an 8-bit SOF0, and this */
/* library's decoder refuses every other precision too, so accepting a 16-bit */
/* buffer would mean silently narrowing the caller's data; that conversion is */
/* theirs to ask for.                                                         */
/*                                                                            */
/* EVERY ALLOCATION ANSWERS OUT-OF-MEMORY FALSE: the three color planes and   */
/* any reduced chroma pair, the output buffer, and the caller's copy (a       */
/* grayscale image's samples are its luma plane as they stand).  The tables   */
/* and the block's work buffers are on the buffer form's stack.               */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn       : the image to encode; NULL is refused.                    */
/*     optIn       : encode options, or NULL for the defaults.                */
/*     ppOut       : receives the JPEG bytes, the caller's to free(); NULL on */
/*                   failure.  A NULL ppOut is refused, as for the next.      */
/*     piLengthOut : receives the file's length in bytes; 0 on failure.       */
/*     sReason     : receives the cause when the return is FALSE.             */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when a file was produced; FALSE with the reason set.        */
/*----------------------------------------------------------------------------*/
int JPEG_TryEncode(const IMG_strctBuffer *imgIn, const JPEGOPT_strctEncodeOptions *optIn,
    uint8_t **ppOut, int *piLengthOut, char sReason[])
{
    uint8_t *pFullY;
    uint8_t *pFullCb;
    uint8_t *pFullCr;
    uint8_t *pCb;
    uint8_t *pCr;
    uint8_t *pEncoded;
    uint8_t *pExact;
    int64_t lBlocks;
    int iFirstBytes;
    int iPlaneBytes;
    int iChromaBytes;
    int iOutputBytes;
    int iOutLength;
    int bOverflow;
    int bResult;

    /* Every pointer starts empty, so every refusal can use the one     */
    /* cleanup; the figures the sizing and the encode hand back start   */
    /* at zero.                                                         */
    pFullY = 0;
    pFullCb = 0;
    pFullCr = 0;
    pCb = 0;
    pCr = 0;
    pEncoded = 0;
    pExact = 0;
    iPlaneBytes = 0;
    iChromaBytes = 0;
    iOutputBytes = 0;
    iOutLength = 0;
    bOverflow = FALSE;
    bResult = FALSE;

    if (ppOut == 0 || piLengthOut == 0)
    {   /* The bytes and their length travel together; without somewhere   */
        /* to put them, refused.                                           */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: missing encoded output storage");
        goto JPEG_TryEncode_error_cleanup;
    }

    /* Fail closed: no bytes unless the encode below reaches its end. */
    (*ppOut) = 0;
    (*piLengthOut) = 0;

    /* The request checked and sized by the buffer form's own sizing, so   */
    /* every refusal is worded as the buffer form's.                       */
    if (!JPEG_TryEncodeSizes(imgIn, optIn, &iPlaneBytes, &iChromaBytes, &iOutputBytes,
                             sReason))
    {   /* A request the encoder refuses. */
        goto JPEG_TryEncode_error_cleanup;
    }

    if (iPlaneBytes > 0)
    {   /* Color: the three full planes, each owned here. */
        pFullY  = malloc((size_t)iPlaneBytes);
        pFullCb = malloc((size_t)iPlaneBytes);
        pFullCr = malloc((size_t)iPlaneBytes);

        if (pFullY == 0 || pFullCb == 0 || pFullCr == 0)
        {   /* No memory for the planes: refused; the cleanup frees   */
            /* whichever were made.                                   */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not allocate full component planes");
            goto JPEG_TryEncode_error_cleanup;
        }
    }

    if (iChromaBytes > 0)
    {   /* Subsampled: the reduced chroma pair as well. */
        pCb = malloc((size_t)iChromaBytes);
        pCr = malloc((size_t)iChromaBytes);

        if (pCb == 0 || pCr == 0)
        {   /* No memory for the reduced pair: refused; the cleanup   */
            /* frees whichever was made.                              */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not allocate subsampled plane");
            goto JPEG_TryEncode_error_cleanup;
        }
    }

    /* THE OUTPUT IS TRIED SMALL FIRST.  The bound always holds the file     */
    /* but is JPEG_ENCODE_BLOCK_BOUND bytes a block against the few dozen    */
    /* a block usually codes to, so allocating it up front would hold        */
    /* several times the memory a typical encode needs.  The first buffer    */
    /* is the header bound plus JPEG_BLOCK_SAMPLES bytes a block -- a        */
    /* block's raw samples -- and only a file that outgrows it is encoded    */
    /* again into a buffer of the full bound, which cannot overflow.  The    */
    /* block count is recovered from the bound, so the two never disagree.   */
    lBlocks     = ((int64_t)iOutputBytes - (int64_t)JPEG_ENCODE_HEADER_BOUND) / (int64_t)JPEG_ENCODE_BLOCK_BOUND;
    iFirstBytes = (int)((int64_t)JPEG_ENCODE_HEADER_BOUND + (lBlocks * (int64_t)JPEG_BLOCK_SAMPLES));

    /* The first output buffer, owned here until the result is copied out. */
    pEncoded = malloc((size_t)iFirstBytes);

    if (pEncoded == 0)
    {   /* No output storage: refused. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not allocate encoded output");
        goto JPEG_TryEncode_error_cleanup;
    }

    /* The encode itself, into the buffers just made. */
    if (!JPEG_TryEncodeInto(imgIn, optIn, IMG_Bytes(pFullY, iPlaneBytes), IMG_Bytes(pFullCb, iPlaneBytes), IMG_Bytes(pFullCr, iPlaneBytes), IMG_Bytes(pCb, iChromaBytes), IMG_Bytes(pCr, iChromaBytes), IMG_Bytes(pEncoded, iFirstBytes), 0, iFirstBytes, &iOutLength, &bOverflow, sReason))
    {   /* Refused: an overflow is retried at the bound, anything else stands. */
        if (!bOverflow)
        {   /* A refusal that a larger buffer would not change. */
            goto JPEG_TryEncode_error_cleanup;
        }

        /* The first buffer is let go before the larger is made, so the two   */
        /* are never both held.                                               */
        free(pEncoded);
        pEncoded = malloc((size_t)iOutputBytes);

        if (pEncoded == 0)
        {   /* No storage for the full bound: refused. */
            Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not allocate encoded output");
            goto JPEG_TryEncode_error_cleanup;
        }

        if (!JPEG_TryEncodeInto(imgIn, optIn, IMG_Bytes(pFullY, iPlaneBytes), IMG_Bytes(pFullCb, iPlaneBytes), IMG_Bytes(pFullCr, iPlaneBytes), IMG_Bytes(pCb, iChromaBytes), IMG_Bytes(pCr, iChromaBytes), IMG_Bytes(pEncoded, iOutputBytes), 0, iOutputBytes, &iOutLength, &bOverflow, sReason))
        {   /* Refused even at the bound, which cannot overflow: the reason stands. */
            goto JPEG_TryEncode_error_cleanup;
        }
    }

    /* The caller's copy, trimmed to the file (never empty: SOI alone is two   */
    /* bytes), owned locally until it is handed over below.                    */
    pExact = malloc((size_t)iOutLength);

    if (pExact == 0)
    {   /* No memory for the caller's copy: refused, nothing handed back. */
        Jpeg_SetReason(sReason, IMG_REASON_BYTES, "JPEG: could not allocate encoded result");
        goto JPEG_TryEncode_error_cleanup;
    }

    /* The file into the copy, and the copy to the caller. */
    memcpy(pExact, pEncoded, (size_t)iOutLength);
    (*ppOut) = pExact;
    (*piLengthOut) = iOutLength;
    Jpeg_SetReason(sReason, IMG_REASON_BYTES, "");
    bResult = TRUE;

JPEG_TryEncode_error_cleanup:
    /* The planes and the output buffer are local to this encode; the result   */
    /* copy, once handed over, is the caller's and is not freed here.          */
    free(pFullY);
    free(pFullCb);
    free(pFullCr);
    free(pCb);
    free(pCr);
    free(pEncoded);

    /* TRUE with the copy handed over, the caller's to free(); FALSE with   */
    /* the reason.                                                          */
    return(bResult);
}

/*----------------------------------------------------------------------------*/
/* The records' Init and Release, and the arithmetic and reason helpers.      */
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* JPEGH_Init:                                                                */
/*                                                                            */
/* Empties the record: every field zero, so it holds and owns nothing.  It    */
/* frees nothing, so a record that still owns memory is released first, or    */
/* that memory is lost.                                                       */
/*                                                                            */
/* Arguments:                                                                 */
/*     state : the record to empty; NULL does nothing.                        */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the record is empty.                                            */
/*----------------------------------------------------------------------------*/
void JPEGH_Init(JPEGH_strctHeader *state)
{
    if (state == 0)
    {   /* No record: nothing to empty. */
        return;
    }

    /* Every field zero: no pointer, no count, no ownership flag set. */
    memset(state, 0, sizeof(*state));
}

/*----------------------------------------------------------------------------*/
/* JPEGH_Release:                                                             */
/*                                                                            */
/* Frees what the record owns -- the storage its own flags say was made       */
/* here, never what was lent -- then empties it, frees the record itself      */
/* when its record flag says it was made here, and sets the caller's          */
/* pointer to NULL.  A NULL pointer, or one already released, does nothing.   */
/* The record must have been emptied by its Init before anything was          */
/* attached to it.                                                            */
/*                                                                            */
/* Arguments:                                                                 */
/*     ppState : the caller's pointer to the record, set to NULL here.        */
/*                                                                            */
/* Returns:                                                                   */
/*     void : what the record owned is freed, and the pointer is NULL.        */
/*----------------------------------------------------------------------------*/
void JPEGH_Release(JPEGH_strctHeader **ppState)
{
    JPEGH_strctHeader *state;
    int bOwnRecord;
    int i;

    if (ppState == 0 || (*ppState) == 0)
    {   /* No record: nothing to release, so a second release is safe. */
        return;
    }

    /* Whether the record itself was made here, read before Init clears it. */
    state = (*ppState);
    bOwnRecord = state->JPEGH_bOwnRecord;

    if (state->JPEGH_bOwnComponents && state->JPEGH_ppComponents != 0)
    {   /* The descriptors and their array were made here: each   */
        /* descriptor freed, then the array.                      */
        for (i = 0; i < state->JPEGH_iComponentsLength; i++)
        {   /* One descriptor per iteration; free() takes an empty slot. */
            free(state->JPEGH_ppComponents[i]);
        }

        /* The array last: the loop read the descriptors through it. */
        free(state->JPEGH_ppComponents);
    }

    /* The record emptied, borrowed or not, so no freed pointer is left in it. */
    JPEGH_Init(state);

    if (bOwnRecord)
    {   /* The record was made here: freed too. */
        free(state);
    }

    /* The caller's pointer cleared, so a second release does nothing. */
    (*ppState) = 0;
}

/*----------------------------------------------------------------------------*/
/* JPEGS_Init:                                                                */
/*                                                                            */
/* Empties the record: every field zero, so it holds and owns nothing.  It    */
/* frees nothing, so a record that still owns memory is released first, or    */
/* that memory is lost.                                                       */
/*                                                                            */
/* Arguments:                                                                 */
/*     state : the record to empty; NULL does nothing.                        */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the record is empty.                                            */
/*----------------------------------------------------------------------------*/
void JPEGS_Init(JPEGS_strctScanHeader *state)
{
    if (state == 0)
    {   /* No record: nothing to empty. */
        return;
    }

    /* Every field zero: no pointer, no count, no ownership flag set. */
    memset(state, 0, sizeof(*state));
}

/*----------------------------------------------------------------------------*/
/* JPEGS_Release:                                                             */
/*                                                                            */
/* Frees what the record owns -- the storage its own flags say was made       */
/* here, never what was lent -- then empties it, frees the record itself      */
/* when its record flag says it was made here, and sets the caller's          */
/* pointer to NULL.  A NULL pointer, or one already released, does nothing.   */
/* The record must have been emptied by its Init before anything was          */
/* attached to it.                                                            */
/*                                                                            */
/* Arguments:                                                                 */
/*     ppState : the caller's pointer to the record, set to NULL here.        */
/*                                                                            */
/* Returns:                                                                   */
/*     void : what the record owned is freed, and the pointer is NULL.        */
/*----------------------------------------------------------------------------*/
void JPEGS_Release(JPEGS_strctScanHeader **ppState)
{
    JPEGS_strctScanHeader *state;
    int bOwnRecord;

    if (ppState == 0 || (*ppState) == 0)
    {   /* No record: nothing to release, so a second release is safe. */
        return;
    }

    /* Whether the record itself was made here, read before Init clears it. */
    state = (*ppState);
    bOwnRecord = state->JPEGS_bOwnRecord;

    if (state->JPEGS_bOwnVectors)
    {   /* The three selector arrays were made here: each freed, and   */
        /* free() takes one a partial setup never made.                */
        free(state->JPEGS_piComponentIndex);
        free(state->JPEGS_piDcTable);
        free(state->JPEGS_piAcTable);
    }

    /* The record emptied, borrowed or not, so no freed pointer is left in it. */
    JPEGS_Init(state);

    if (bOwnRecord)
    {   /* The record was made here: freed too. */
        free(state);
    }

    /* The caller's pointer cleared, so a second release does nothing. */
    (*ppState) = 0;
}

/*----------------------------------------------------------------------------*/
/* JPEGPG_Init:                                                               */
/*                                                                            */
/* Empties the record: every field zero, so it holds and owns nothing.  It    */
/* frees nothing, so a record that still owns memory is released first, or    */
/* that memory is lost.                                                       */
/*                                                                            */
/* Arguments:                                                                 */
/*     state : the record to empty; NULL does nothing.                        */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the record is empty.                                            */
/*----------------------------------------------------------------------------*/
void JPEGPG_Init(JPEGPG_strctProgressiveState *state)
{
    if (state == 0)
    {   /* No record: nothing to empty. */
        return;
    }

    /* Every field zero: no pointer, no count, no ownership flag set. */
    memset(state, 0, sizeof(*state));
}

/*----------------------------------------------------------------------------*/
/* JPEGPG_Release:                                                            */
/*                                                                            */
/* Frees what the record owns -- the storage its own flags say was made       */
/* here, never what was lent -- then empties it, frees the record itself      */
/* when its record flag says it was made here, and sets the caller's          */
/* pointer to NULL.  A NULL pointer, or one already released, does nothing.   */
/* The record must have been emptied by its Init before anything was          */
/* attached to it.                                                            */
/*                                                                            */
/* Arguments:                                                                 */
/*     ppState : the caller's pointer to the record, set to NULL here.        */
/*                                                                            */
/* Returns:                                                                   */
/*     void : what the record owned is freed, and the pointer is NULL.        */
/*----------------------------------------------------------------------------*/
void JPEGPG_Release(JPEGPG_strctProgressiveState **ppState)
{
    JPEGPG_strctProgressiveState *state;
    int bOwnRecord;

    if (ppState == 0 || (*ppState) == 0)
    {   /* No record: nothing to release, so a second release is safe. */
        return;
    }

    /* Whether the record itself was made here, read before Init clears it. */
    state = (*ppState);
    bOwnRecord = state->JPEGPG_bOwnRecord;

    /* The stores are always borrowed -- the caller's -- so nothing of     */
    /* theirs is freed; clearing the record drops the reference to them.   */
    JPEGPG_Init(state);

    if (bOwnRecord)
    {   /* The record was made here: freed too. */
        free(state);
    }

    /* The caller's pointer cleared, so a second release does nothing. */
    (*ppState) = 0;
}

/*----------------------------------------------------------------------------*/
/* JPEGRS_Init:                                                               */
/*                                                                            */
/* Empties the record: every field zero, so it holds and owns nothing.  It    */
/* frees nothing, so a record that still owns memory is released first, or    */
/* that memory is lost.                                                       */
/*                                                                            */
/* Arguments:                                                                 */
/*     state : the record to empty; NULL does nothing.                        */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the record is empty.                                            */
/*----------------------------------------------------------------------------*/
void JPEGRS_Init(JPEGRS_strctResamplerState *state)
{
    if (state == 0)
    {   /* No record: nothing to empty. */
        return;
    }

    /* Every field zero: no pointer, no count, no ownership flag set. */
    memset(state, 0, sizeof(*state));
}

/*----------------------------------------------------------------------------*/
/* JPEGRS_Release:                                                            */
/*                                                                            */
/* Frees what the record owns -- the storage its own flags say was made       */
/* here, never what was lent -- then empties it, frees the record itself      */
/* when its record flag says it was made here, and sets the caller's          */
/* pointer to NULL.  A NULL pointer, or one already released, does nothing.   */
/* The record must have been emptied by its Init before anything was          */
/* attached to it.                                                            */
/*                                                                            */
/* Arguments:                                                                 */
/*     ppState : the caller's pointer to the record, set to NULL here.        */
/*                                                                            */
/* Returns:                                                                   */
/*     void : what the record owned is freed, and the pointer is NULL.        */
/*----------------------------------------------------------------------------*/
void JPEGRS_Release(JPEGRS_strctResamplerState **ppState)
{
    JPEGRS_strctResamplerState *state;
    int bOwnRecord;

    if (ppState == 0 || (*ppState) == 0)
    {   /* No record: nothing to release, so a second release is safe. */
        return;
    }

    /* Whether the record itself was made here, read before Init clears it. */
    state = (*ppState);
    bOwnRecord = state->JPEGRS_bOwnRecord;

    if (state->JPEGRS_bOwnLineBuffer)
    {   /* The line buffer was made here: freed, and with it every   */
        /* row the resampler handed out of it.                       */
        free(state->JPEGRS_pLineBuffer);
    }

    /* The record emptied, borrowed or not, so no freed pointer is left in it. */
    JPEGRS_Init(state);

    if (bOwnRecord)
    {   /* The record was made here: freed too. */
        free(state);
    }

    /* The caller's pointer cleared, so a second release does nothing. */
    (*ppState) = 0;
}

/*----------------------------------------------------------------------------*/
/* JPEGHT_Init:                                                               */
/*                                                                            */
/* Empties the record: every field zero, so it holds and owns nothing.  It    */
/* frees nothing, so a record that still owns memory is released first, or    */
/* that memory is lost.                                                       */
/*                                                                            */
/* Arguments:                                                                 */
/*     state : the record to empty; NULL does nothing.                        */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the record is empty.                                            */
/*----------------------------------------------------------------------------*/
void JPEGHT_Init(JPEGHT_strctHuffmanTable *state)
{
    if (state == 0)
    {   /* No record: nothing to empty. */
        return;
    }

    /* Every field zero: no pointer, no count, no ownership flag set. */
    memset(state, 0, sizeof(*state));
}

/*----------------------------------------------------------------------------*/
/* JPEGHT_Release:                                                            */
/*                                                                            */
/* Frees what the record owns -- the storage its own flags say was made       */
/* here, never what was lent -- then empties it, frees the record itself      */
/* when its record flag says it was made here, and sets the caller's          */
/* pointer to NULL.  A NULL pointer, or one already released, does nothing.   */
/* The record must have been emptied by its Init before anything was          */
/* attached to it.                                                            */
/*                                                                            */
/* Arguments:                                                                 */
/*     ppState : the caller's pointer to the record, set to NULL here.        */
/*                                                                            */
/* Returns:                                                                   */
/*     void : what the record owned is freed, and the pointer is NULL.        */
/*----------------------------------------------------------------------------*/
void JPEGHT_Release(JPEGHT_strctHuffmanTable **ppState)
{
    JPEGHT_strctHuffmanTable *state;
    int bOwnRecord;

    if (ppState == 0 || (*ppState) == 0)
    {   /* No record: nothing to release, so a second release is safe. */
        return;
    }

    /* Whether the record itself was made here, read before Init clears it. */
    state = (*ppState);
    bOwnRecord = state->JPEGHT_bOwnRecord;

    if (state->JPEGHT_bOwnArrays)
    {   /* The arrays were made here: each freed, and free() takes one   */
        /* a partial build never made.                                   */
        free(state->JPEGHT_pFast);
        free(state->JPEGHT_piCode);
        free(state->JPEGHT_pValues);
        free(state->JPEGHT_pSize);
        free(state->JPEGHT_puMaxCode);
        free(state->JPEGHT_piDelta);
        free(state->JPEGHT_pFastAc);
    }

    /* The record emptied, borrowed or not, so no freed pointer is left in it. */
    JPEGHT_Init(state);

    if (bOwnRecord)
    {   /* The record was made here: freed too. */
        free(state);
    }

    /* The caller's pointer cleared, so a second release does nothing. */
    (*ppState) = 0;
}

/*----------------------------------------------------------------------------*/
/* JPEGET_Init:                                                               */
/*                                                                            */
/* Empties the record: every field zero, so it holds and owns nothing.  It    */
/* frees nothing, so a record that still owns memory is released first, or    */
/* that memory is lost.                                                       */
/*                                                                            */
/* Arguments:                                                                 */
/*     state : the record to empty; NULL does nothing.                        */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the record is empty.                                            */
/*----------------------------------------------------------------------------*/
void JPEGET_Init(JPEGET_strctEncoderTables *state)
{
    if (state == 0)
    {   /* No record: nothing to empty. */
        return;
    }

    /* Every field zero: no pointer, no count, no ownership flag set. */
    memset(state, 0, sizeof(*state));
}

/*----------------------------------------------------------------------------*/
/* JPEGET_Release:                                                            */
/*                                                                            */
/* Frees what the record owns -- the storage its own flags say was made       */
/* here, never what was lent -- then empties it, frees the record itself      */
/* when its record flag says it was made here, and sets the caller's          */
/* pointer to NULL.  A NULL pointer, or one already released, does nothing.   */
/* The record must have been emptied by its Init before anything was          */
/* attached to it.                                                            */
/*                                                                            */
/* Arguments:                                                                 */
/*     ppState : the caller's pointer to the record, set to NULL here.        */
/*                                                                            */
/* Returns:                                                                   */
/*     void : what the record owned is freed, and the pointer is NULL.        */
/*----------------------------------------------------------------------------*/
void JPEGET_Release(JPEGET_strctEncoderTables **ppState)
{
    JPEGET_strctEncoderTables *state;
    int bOwnRecord;

    if (ppState == 0 || (*ppState) == 0)
    {   /* No record: nothing to release, so a second release is safe. */
        return;
    }

    /* Whether the record itself was made here, read before Init clears it. */
    state = (*ppState);
    bOwnRecord = state->JPEGET_bOwnRecord;

    if (state->JPEGET_bOwnArrays)
    {   /* The code arrays were made here: each freed.  Lent ones -- the   */
        /* constant tables among them -- are not.                          */
        free(state->JPEGET_piDcCode);
        free(state->JPEGET_piDcSize);
        free(state->JPEGET_piAcCode);
        free(state->JPEGET_piAcSize);
    }

    /* The record emptied, borrowed or not, so no freed pointer is left in it. */
    JPEGET_Init(state);

    if (bOwnRecord)
    {   /* The record was made here: freed too. */
        free(state);
    }

    /* The caller's pointer cleared, so a second release does nothing. */
    (*ppState) = 0;
}

/*----------------------------------------------------------------------------*/
/* JPEGCS_Init:                                                               */
/*                                                                            */
/* Establish an empty coefficient store: no storage, no grid, no component    */
/* supplied.  This writes fields only; release a store that owns storage      */
/* before calling it, or that storage is lost.                                */
/*                                                                            */
/* Arguments:                                                                 */
/*     store : the store to empty; NULL does nothing.                         */
/*                                                                            */
/* Returns:                                                                   */
/*     void : The store describes an empty, unowned record.                   */
/*----------------------------------------------------------------------------*/
void JPEGCS_Init(JPEGCS_strctCoefficientStore *store)
{
    if (store == 0)
    {   /* No record: nothing to empty. */
        return;
    }

    /* Zero pointers, grid, lengths and ownership before any setup begins. */
    memset(store, 0, sizeof(*store));
}

/*----------------------------------------------------------------------------*/
/* JPEGCS_Release:                                                            */
/*                                                                            */
/* Free a store's storage when the decoder made it, then leave the store      */
/* empty.  Storage a caller lent the store is never freed here, only          */
/* forgotten.  Safe on a null store, an empty one and one released before,    */
/* and on a partial allocation (one array made, the other not).               */
/*                                                                            */
/* Arguments:                                                                 */
/*     store : The store to release; null performs no work.                   */
/*                                                                            */
/* Returns:                                                                   */
/*     void : Owned storage is freed and the store is empty.                  */
/*----------------------------------------------------------------------------*/
void JPEGCS_Release(JPEGCS_strctCoefficientStore *store)
{
    if (store == 0)
    {   /* No store, nothing to release. */
        return;
    }

    if (store->JPEGCS_bOwnStorage)
    {   /* The decoder made both arrays; free whichever exists. */
        free(store->JPEGCS_pCoefficients);
        free(store->JPEGCS_pDecoded);
    }

    /* Owned or lent, no pointer survives in the store. */
    JPEGCS_Init(store);
}

/*----------------------------------------------------------------------------*/
/* JPEG_ReleaseScanBlocks:                                                    */
/*                                                                            */
/* Release the coefficient stores of a frame's components, one by one, the    */
/* storage the decoder made freed and the stores left empty.  Stores a scan   */
/* never reached are empty already and cost nothing.                          */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrStoresIo : The stores; null performs no work.                       */
/*     iComponents : How many stores to release, from the first.              */
/*                                                                            */
/* Returns:                                                                   */
/*     void : Each store's owned storage is freed and the store is empty.     */
/*----------------------------------------------------------------------------*/
void JPEG_ReleaseScanBlocks(JPEGCS_strctCoefficientStore arrStoresIo[], int iComponents)
{
    int i;

    if (arrStoresIo == 0)
    {   /* No stores, nothing to release. */
        return;
    }

    for (i = 0; i < iComponents; i++)
    {   /* One component's store per iteration. */
        JPEGCS_Release(&arrStoresIo[i]);
    }
}

/*----------------------------------------------------------------------------*/
/* Jpeg_Signed32:                                                             */
/*                                                                            */
/* Turns a 32-bit pattern from unsigned arithmetic back into the signed value */
/* it holds in two's complement, without the implementation-defined           */
/* conversion C gives an unsigned value past INT32_MAX.                       */
/*                                                                            */
/* Arguments:                                                                 */
/*     uBits : the low 32 bits of the result wanted.                          */
/*                                                                            */
/* Returns:                                                                   */
/*     int : that signed value, as two's complement arithmetic gives it.      */
/*----------------------------------------------------------------------------*/
static int Jpeg_Signed32(uint32_t uBits)
{
    if (uBits <= INT32_MAX)
    {   /* The positive half converts directly without a narrowing ambiguity. */
        return((int)uBits);
    }

    /* The complement fits positive int; subtracting from -1 includes INT_MIN. */
    return(-1 - (int)(UINT32_MAX - uBits));
}

/*----------------------------------------------------------------------------*/
/* Jpeg_Signed16:                                                             */
/*                                                                            */
/* Narrows to a short -- the low sixteen bits read as a two's complement      */
/* value -- after a progressive refinement.                                   */
/*                                                                            */
/* Arguments:                                                                 */
/*     uBits : Low sixteen bits determine the wrapped coefficient.            */
/*                                                                            */
/* Returns:                                                                   */
/*     int16_t : The signed coefficient with exactly those low bits.          */
/*----------------------------------------------------------------------------*/
static int16_t Jpeg_Signed16(uint32_t uBits)
{
    /* Discard high bits before either branch's representable signed conversion. */
    uBits = uBits & UINT32_C(65535);

    if (uBits <= INT16_MAX)
    {   /* The positive half is directly representable. */
        return((int16_t)uBits);
    }

    /* This expression stays within the signed sixteen-bit range before casting. */
    return((int16_t)(-1 - (int)(UINT32_C(65535) - uBits)));
}

/*----------------------------------------------------------------------------*/
/* Jpeg_ArithmeticShift32:                                                    */
/*                                                                            */
/* Shifts a signed value right, the sign copied into the bits vacated (an     */
/* arithmetic shift), since C leaves the right shift of a negative value to   */
/* the implementation.                                                        */
/*                                                                            */
/* Arguments:                                                                 */
/*     iValue : the signed 32-bit value.                                      */
/*     iBits  : the shift count, 0 to 31.                                     */
/*                                                                            */
/* Returns:                                                                   */
/*     int : The sign-extended shifted value without a signed C right shift.  */
/*----------------------------------------------------------------------------*/
static int Jpeg_ArithmeticShift32(int iValue, int iBits)
{
    uint32_t uBits;

    if (iBits == 0)
    {   /* Avoid the complementary 32-bit shift in the sign-extension mask. */
        return(iValue);
    }

    /* An unsigned shift supplies the moved bits without a host sign rule. */
    uBits = (uint32_t)iValue >> iBits;

    if (iValue < 0)
    {   /* Restore the leading sign bits that the logical shift cleared. */
        uBits = uBits | (~UINT32_C(0) << (32 - iBits));
    }

    /* Reconstruct the signed result only after all bit operations are unsigned. */
    return(Jpeg_Signed32(uBits));
}

/*----------------------------------------------------------------------------*/
/* Jpeg_SetReason:                                                            */
/*                                                                            */
/* Formats a reason into the caller's buffer, allocating nothing.  The answer */
/* the caller returns is what counts; the reason only explains it, so a NULL  */
/* or short buffer loses text, never the answer.                              */
/*                                                                            */
/* Arguments:                                                                 */
/*     sReason     : the buffer, or NULL for no reason.                       */
/*     iReasonSize : its size in bytes, the terminator included.              */
/*     sFormat     : a printf format, its values following.                   */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the buffer holds the text, cut to fit and always terminated.    */
/*----------------------------------------------------------------------------*/
static void Jpeg_SetReason(char sReason[], int iReasonSize, const char *sFormat, ...)
{
    va_list arguments;

    if (sReason == 0 || iReasonSize < 1)
    {   /* No buffer: nothing written, and the caller's answer stands. */
        return;
    }

    /* Emptied first, then formatted; the last byte set to NUL after, so   */
    /* even a formatting error leaves the text terminated.                 */
    sReason[0] = '\0';
    va_start(arguments, sFormat);
    vsnprintf(sReason, (size_t)iReasonSize, sFormat, arguments);
    va_end(arguments);
    sReason[iReasonSize - 1] = '\0';
}

/*----------------------------------------------------------------------------*/
/* Jpeg_PrefixReason:                                                         */
/*                                                                            */
/* Puts a prefix -- where the refusal happened -- in front of the reason      */
/* already in the buffer, in place: the reason moved along first, then the    */
/* prefix copied in, the whole cut to fit.                                    */
/*                                                                            */
/* Arguments:                                                                 */
/*     sReason     : the buffer holding the reason, or NULL to do nothing.    */
/*     iReasonSize : its size in bytes, the terminator included.              */
/*     sPrefix     : the text to put in front, in a buffer of its own.        */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the buffer holds the prefix and the reason, cut to fit and      */
/*            terminated.                                                     */
/*----------------------------------------------------------------------------*/
static void Jpeg_PrefixReason(char sReason[], int iReasonSize, const char *sPrefix)
{
    size_t stPrefix;
    size_t stReason;
    size_t stCapacity;
    size_t stKeep;

    if (sReason == 0 || iReasonSize < 1 || sPrefix == 0)
    {   /* No buffer or no prefix: nothing to do. */
        return;
    }

    /* The room for characters: the buffer less its terminator. */
    stCapacity = (size_t)iReasonSize - 1;
    stPrefix = strlen(sPrefix);

    if (stPrefix >= stCapacity)
    {   /* The prefix alone exhausts the available visible characters. */
        memcpy(sReason, sPrefix, stCapacity);
        sReason[stCapacity] = '\0';
        return;
    }

    /* The present reason's length, counted no further than that room. */
    stReason = 0;

    while (stReason < stCapacity && sReason[stReason] != '\0')
    {   /* One character of the present reason per iteration. */
        stReason = stReason + 1;
    }

    /* Keep the leading reason characters that fit after the entire prefix. */
    stKeep = stCapacity - stPrefix;

    if (stKeep > stReason)
    {   /* The whole present reason fits after the prefix. */
        stKeep = stReason;
    }

    /* Move the old text first because the new destination overlaps its source. */
    memmove(sReason + stPrefix, sReason, stKeep);
    memcpy(sReason, sPrefix, stPrefix);
    sReason[stPrefix + stKeep] = '\0';
}
