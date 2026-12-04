/*-----------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                      */
/* Copyright (c) 2026 B. C. Services                                     */
/*                                                                       */
/* Dual-licensed at the recipient's choice -- see LICENSE in             */
/* this folder for the full terms of both licences.                      */
/* GPL-2.0 full text in GPL-2.0.txt.                                     */
/*-----------------------------------------------------------------------*/
/* The resampler's contributor tables and resize functions.  The guard   */
/* lets a translation unit include this header more than once safely.    */
#ifndef RESAMP_IMAGERESAMPLER_H
#define RESAMP_IMAGERESAMPLER_H

/* Image layout, integer types and the library boolean convention. */
#include "../Core/ImageBuffer.h"
#include "../ImagingDefs.h"

/*----------------------------------------------------------------------------*/
/* RSMPA_strctAxis:                                                           */
/* The contributor table for ONE axis of one resize: for every output         */
/* pixel, which input pixels feed it and with what weights.                   */
/*                                                                            */
/* IT IS BUILT ONCE AND USED FOR EVERY ROW OR COLUMN, which is the whole      */
/* point of a separable resampler and the reason this is a table rather       */
/* than a calculation done per pixel.  A 512-wide resize evaluates the        */
/* kernel a few thousand times here instead of a few million times in the     */
/* inner loop.                                                                */
/*                                                                            */
/* THE WEIGHTS ARE A RECTANGULAR TABLE, not a ragged one.  Every output       */
/* pixel gets RSMPA_iMaxCount slots whether it needs them all or not, so      */
/* the weights for output pixel n start at n * RSMPA_iMaxCount and the        */
/* inner loop indexes without a second lookup.  The wasted slots grow with    */
/* the output length -- each output pixel's unused tail -- and they buy a     */
/* flat array in the hot path.                                                */
/*                                                                            */
/* IT IS PUBLIC so a caller can give RESAMP_TryResizeInto table storage of    */
/* its own to reuse, and can read the weights RESAMP_TryResize keeps to       */
/* itself -- to check them against hand-computed values, for one.             */
/*----------------------------------------------------------------------------*/

typedef struct RSMPA_strctAxis
{
    /* The table's identity, and the table itself. */
    int RSMPA_iInSize;   // input pixels on this axis
    int RSMPA_iOutSize;  // output pixels on this axis
    int RSMPA_iFilter;   // the RESAMP_FILTER_* this table was built with

    int *RSMPA_piFirst;      // one per output pixel: the first input pixel that contributes, always in range
    int *RSMPA_piCount;      // one per output pixel: how many consecutive input pixels contribute
    float *RSMPA_pfWeights;  // RSMPA_iOutSize * RSMPA_iMaxCount weights; output pixel n starts at n * RSMPA_iMaxCount
    int RSMPA_iMaxCount;     // the table's stride and an upper bound on every stored run

    /* Each vector's extent in elements, and which allocations the record   */
    /* owns -- each vector and the record itself apart.                     */
    int RSMPA_iFirstLength;    // readable/writable first-index elements
    int RSMPA_iCountLength;    // readable/writable contributor-count elements
    int RSMPA_iWeightsLength;  // readable/writable float elements
    int RSMPA_bOwnsFirst;      // TRUE releases the first-index allocation
    int RSMPA_bOwnsCount;      // TRUE releases the count allocation
    int RSMPA_bOwnsWeights;    // TRUE releases the weight allocation
    int RSMPA_bOwnsRecord;     // TRUE releases the record after its vectors
} RSMPA_strctAxis;

/*----------------------------------------------------------------------------*/
/* THE FIVE FILTERS a caller may ask RESAMP_TryResize for.                    */
/*                                                                            */
/* THE NUMBERS ARE stb's OWN, deliberately.  Its stbir_filter enum            */
/* gives BOX 1, TRIANGLE 2, CUBICBSPLINE 3, CATMULLROM 4 and MITCHELL         */
/* 5, and these five names map onto those five kernels one for one.           */
/* Keeping the values identical means a reader comparing the two files        */
/* is never doing arithmetic in their head, and it costs nothing.             */
/*                                                                            */
/* ZERO IS DELIBERATELY NOT A FILTER.  stb reserves it for "pick one          */
/* for me" and this library does not offer that -- so zero is the             */
/* value a zero-initialised field holds, and it is REFUSED rather             */
/* than quietly meaning BOX.  Same call GIFOPT_iPaletteSize makes.            */
/*----------------------------------------------------------------------------*/

#define RESAMP_FILTER_BOX 1         // a trapezoid with one-pixel ramps; a true box at integer ratios
#define RESAMP_FILTER_TRIANGLE 2    // linear; on upsampling this is bilinear interpolation
#define RESAMP_FILTER_CUBIC 3       // the cubic B-spline, Mitchell-Netravali with B=1 C=0; smooth and blurring
#define RESAMP_FILTER_CATMULLROM 4  // an INTERPOLATING cubic spline; sharp, with an exact unit-scale kernel
#define RESAMP_FILTER_MITCHELL 5    // Mitchell-Netravali with B=C=1/3; the usual compromise

/*-----------------------------------------------------------------------------*/
/* A weight whose MAGNITUDE is below this is treated as zero -- a small        */
/* negative weight as well as a small positive one; the larger negative lobes  */
/* are kept -- and flushed at build time so a filter tail is not multiplied a  */
/* million times at run time.  stb flushes at build time too, for DENORMALS,   */
/* with a far smaller stbir__small_float; this figure is not stb's.  It is     */
/* small enough that one flushed RAW weight times a full sixteen-bit sample is */
/* under a tenth of a count; normalising by a total near one keeps it about    */
/* so, though a footprint whose total is small would scale it up, so that is   */
/* not a bound on every final sample.                                          */
/*-----------------------------------------------------------------------------*/

#define RESAMP_SMALL_WEIGHT 0.000001f   // below this magnitude, a contribution is dropped

/*-------------------------------------------------------------------------------*/
/* THE TWO ALPHA MODES RESAMP_TryResize accepts.                                 */
/*                                                                               */
/* WHAT THEY DECIDE.  Resampling averages pixels, and the question is            */
/* what the average of a VISIBLE pixel and an INVISIBLE one should               */
/* be.  Take opaque red (255,0,0,255) beside fully transparent blue              */
/* (0,0,255,0), averaged half and half:                                          */
/*                                                                               */
/*     STRAIGHT        (128, 0, 128, 128)   half-transparent PURPLE              */
/*     PREMULTIPLIED   (255, 0, 0,   128)   half-transparent RED                 */
/*                                                                               */
/* The blue pixel is invisible and should contribute nothing.                    */
/* Straight alpha averages RGB as though it were data even where                 */
/* coverage is zero; premultiplied averages color times coverage, so an          */
/* invisible pixel adds nothing.  (It works on the samples as stored: it ties    */
/* color to coverage, but it does not make gamma-encoded values into linear      */
/* light.)  The symptom of getting it wrong is a fringe of whatever color sits   */
/* under the transparent region, wherever an output pixel mixes visible and      */
/* transparent input -- at the edges of a transparent region, on a resize that   */
/* blends across them.                                                           */
/*                                                                               */
/* AND THIS LIBRARY FEEDS ITSELF THE TRIGGERING SHAPE.  The GIF codec            */
/* zero-fills its canvas, so every transparent pixel in a decoded GIF            */
/* carries RGB (0,0,0): decode a transparent GIF here, resize it here            */
/* with STRAIGHT, and its edges against transparency get a black halo.           */
/*                                                                               */
/* STRAIGHT IS KEPT BECAUSE ALPHA IS NOT ALWAYS COVERAGE.  Where it              */
/* is a MASK over real data, the RGB beneath alpha 0 is meaningful               */
/* and premultiplying destroys it irrecoverably.  That caller knows              */
/* who they are; the caller with an icon does not, which is why the              */
/* default points the other way.                                                 */
/*                                                                               */
/* ZERO IS A LEGAL VALUE HERE AND IS REFUSED FOR iFilter, AND THE                */
/* INCONSISTENCY IS DELIBERATE.  A zero-initialised FILTER has no                */
/* correct meaning, so reading it as one would be inventing an answer            */
/* -- the same call GIFOPT_iPaletteSize makes about a palette of zero            */
/* colors.  A zero-initialised ALPHA                                             */
/* MODE does have a correct meaning: it says the caller has not                  */
/* thought about alpha, and the right thing to hand them is the                  */
/* behaviour that is correct when you have not.  So zero is not an               */
/* unnamed sentinel here, it is a named constant that happens to be              */
/* the default.                                                                  */
/*-------------------------------------------------------------------------------*/

#define RESAMP_ALPHA_PREMULTIPLIED 0  // the DEFAULT; correct for coverage alpha
#define RESAMP_ALPHA_STRAIGHT 1       // every channel independent, alpha included

/*----------------------------------------------------------------------------*/
/* Dimension limits.  The upper one is IMG_strctBuffer's own; the lower       */
/* one is that an axis of zero pixels has no centre to sample.                */
/*----------------------------------------------------------------------------*/

#define RESAMP_MIN_DIMENSION 1                  // a one-pixel axis is legal, and is exercised deliberately
#define RESAMP_MAX_DIMENSION IMG_MAX_DIMENSION  // shared with the buffer, so the two cannot disagree

/* The resampler's functions -- documentation table.  None keeps or changes     */
/* its inputs.  The Into forms fill the caller's records, vectors, scratch      */
/* and picture and take none of them over; the allocating RESAMP_TryBuildAxis   */
/* and RESAMP_TryResize hand back a new table or picture, the caller's to       */
/* release with RSMPA_Release or IMG_Release.  The two Sizes functions          */
/* expect sizes and a filter the checks accept, and write nothing when a        */
/* result slot is missing.  Extents count elements, never bytes, and may        */
/* describe reused arrays longer than the current table or picture.             */
float RESAMP_FilterKernel(int iFilter, float fX, float fScale);  // Evaluate the selected kernel; unknown filter returns zero.
float RESAMP_FilterSupport(int iFilter, float fScale);           // Kernel radius; unknown filter returns zero.
int RESAMP_IsKnownFilter(int iFilter);                           // TRUE names one of the five filters.
const char *RESAMP_FilterName(int iFilter);                      // A fixed name, never freed by the caller.
int RESAMP_TryBuildAxis(int iInSize, int iOutSize, int iFilter, RSMPA_strctAxis **ppAxisOut,
                        char sReason[]);  // allocating cover over RESAMP_TryBuildAxisInto; a new table, released with RSMPA_Release.
void RESAMP_AxisSizes(int iInSize, int iOutSize, int iFilter,
                       int *piMaxCount, int *piRawCount); // the sizes a valid axis needs; nothing written if a slot is missing
int RESAMP_TryBuildAxisInto(int iInSize, int iOutSize, int iFilter,
                            RSMPA_strctAxis *axis, IMG_strctFloats mbufRaw, char sReason[]);  // fills the caller's record and vectors, allocating nothing; extents and owner flags stay the caller's
int RESAMP_ClampIndex(int iIndex, int iSize);                                                 // Clamp an index using the supplied axis length.
int RESAMP_TryResize(const IMG_strctBuffer *imgIn, int iNewWidth, int iNewHeight, int iFilter,
                     int iAlphaMode, IMG_strctBuffer **ppImgOut, char sReason[]);  // allocating cover over RESAMP_TryResizeInto; a new picture, released with IMG_Release.
void RESAMP_ResizeScratchSizes(int iInWidth, int iInHeight, int iChannels,
                                int iNewWidth, int iNewHeight, int iFilter,
                                int64_t *plMiddleCount, int *piWideMax,
                                int *piTallMax, int *piRawCount); // sizes for validated requests; one raw scratch serves both axes
int RESAMP_TryResizeInto(const IMG_strctBuffer *imgIn,
                         int iNewWidth, int iNewHeight, int iFilter,
                         int iAlphaMode, RSMPA_strctAxis *axisWide,
                         RSMPA_strctAxis *axisTall, IMG_strctFloats mbufRaw, IMG_strctFloats mbufMiddle,
                         IMG_strctBuffer *imgOut, char sReason[]);  // fills the caller's tables, scratch, intermediate and exact-shape picture, longer vectors accepted, taking none over; allocates nothing (the color weights use the scratch row)
void RSMPA_Init(RSMPA_strctAxis *axis);                             // Sets a record to empty; allocates and frees nothing.
void RSMPA_Release(RSMPA_strctAxis **ppAxisIo);                     // Release flagged owners and clear the slot; NULL is safe.

#endif
