/*------------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                             */
/* Copyright (c) 2026 B. C. Services                                            */
/*                                                                              */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for    */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.          */
/*------------------------------------------------------------------------------*/
/* ImageResampler.c -- image scaling                             (RESAMP_)      */
/*------------------------------------------------------------------------------*/
/* THE LINEAGE IS MIXED, DELIBERATELY, and the split is not where a reader      */
/* would guess.                                                                 */
/*                                                                              */
/*   - THE MATHEMATICS IS TRANSCODED from stb_image_resize2.h v2.18             */
/*     (nothings/stb), public domain, which permits its use under this          */
/*     file's MIT OR GPL-2.0-or-later.  Specifically: the five filter           */
/*     kernels and                                                              */
/*     their support radii from its stbir__filter_* group, the pixel-centre     */
/*     and contributor-range arithmetic from                                    */
/*     stbir__calculate_coefficients_for_gather_upsample and its downsample     */
/*     counterpart, and the normalise-then-fold-the-edge order from             */
/*     stbir__cleanup_gathered_coefficients.                                    */
/*                                                                              */
/*   - THE PIPELINE IS OURS.  stb's is a gather/scatter architecture with       */
/*     ring buffers, split ranges, a coder dispatch table and roughly 2 500     */
/*     lines of the file INCLUDING ITSELF to generate per-layout and            */
/*     per-channel-count variants.  This library                                */
/*     takes stb's SCALAR reference path alone and leaves out that SIMD and     */
/*     worker-thread machinery; how its speed compares with stb's is not        */
/*     established.                                                             */
/*------------------------------------------------------------------------------*/
/* WHAT THIS FILE DOES: THE COEFFICIENTS AND THE TWO PASSES.                    */
/*                                                                              */
/* THE COEFFICIENTS -- the five filter kernels, their support radii, and the    */
/* contributor table for ONE axis: which input pixels feed each output pixel,   */
/* and with what weights.  There is no image in any of it, so its expected      */
/* output is arithmetic a person can work out.  It is also the part whose       */
/* failures are least legible downstream: a table that is subtly wrong          */
/* produces an image that is slightly soft or slightly shifted EVERYWHERE,      */
/* which is precisely what a tolerance in a test hides.                         */
/*                                                                              */
/* THE RESIZE -- RESAMP_TryResize and the two passes that consume those         */
/* tables: horizontal into a FLOAT intermediate, vertical out of it, and one    */
/* clamp back at the very end.                                                  */
/*                                                                              */
/* SIXTEEN-BIT SAMPLES go through the same pipeline, as do the degenerate       */
/* geometries: the intermediate is float and therefore depth-agnostic, so       */
/* 16-bit is a different source read and a different clamp ceiling, not a       */
/* second pipeline.  What it costs is four pass functions where there would     */
/* be two: separate typed source reads and destination writes preserve the      */
/* original scalar structure without testing depth inside the sample loops.     */
/*                                                                              */
/* NO SHAPE AN IMG_strctBuffer CAN HOLD IS REFUSED FOR ITS SHAPE: both sample   */
/* depths, all four channel counts, every ratio including a single pixel in or  */
/* out.  What can still refuse is SIZE: the intermediate (the new width by the  */
/* old height) past INT_MAX samples, the output past what IMG_TryAllocate       */
/* admits, or any allocation past the memory there is, even where the input and */
/* the output each fit.                                                         */
/*------------------------------------------------------------------------------*/
/* THREE DECISIONS a reader would otherwise take for oversights.                */
/*                                                                              */
/* 1. THE INTERMEDIATE IS FLOAT, AND A SAMPLE IS ROUNDED EXACTLY ONCE.          */
/*    Quantising between the passes would round twice and throw away up to      */
/*    half a count per axis, which on a four-times downscale of a gradient      */
/*    can show as banding (the second pass's negative lobes can even magnify    */
/*    the first rounding).  It costs nothing structurally -- the intermediate   */
/*    is a scratch array either way.                                            */
/*                                                                              */
/*    A FLOAT INTERMEDIATE IS ALSO WHY 16-BIT FITS SO EASILY.  A 24-bit         */
/*    mantissa represents every integer up to 16 777 216 exactly, so a          */
/*    full-scale 16-bit value is held to about a 256th of a count.  Each        */
/*    weighted addition rounds at that grain, and the errors accumulate over    */
/*    a run's terms, so the result is close rather than exact; for the short    */
/*    runs of an upscale it stays far below a count, and no bound is worked     */
/*    out here for a wide downscale's long ones.  Had the intermediate been     */
/*    an integer type, 16-bit support would have needed a second pipeline       */
/*    rather than a second clamp; a double, or an integer wide enough for       */
/*    scaled sums, would have served too, at more memory or more work.          */
/*                                                                              */
/* 2. HORIZONTAL FIRST, ALWAYS, rather than whichever order is cheaper.         */
/*    stb can do the vertical pass first when it estimates that cheaper, and    */
/*    on a large resize that is a real saving.  It is deliberately NOT done     */
/*    here: with these typed passes it doubles the pass code or forces a        */
/*    transpose.  Both libraries keep horizontal-first; whether the other       */
/*    order would pay on a given resize is for a profile to say.                */
/*                                                                              */
/* 3. ALPHA HAS A MODE, AND IT DEFAULTS TO PREMULTIPLIED.  Color is             */
/*    multiplied by coverage on the way into the intermediate and divided by    */
/*    it on the way out, so an invisible pixel contributes no color to its      */
/*    visible neighbours.  RESAMP_ALPHA_STRAIGHT turns that off and             */
/*    resamples every channel independently, alpha included, so resizing RGBA   */
/*    equals resizing each channel alone in that mode always; premultiplied     */
/*    agrees with it EXACTLY on a wholly opaque picture, which takes the        */
/*    straight path, and, float rounding aside, wherever every pixel feeding    */
/*    an output pixel has the same nonzero alpha.                               */
/*------------------------------------------------------------------------------*/
/* HOW A SEPARABLE RESAMPLER WORKS, because the rest of this file assumes it.   */
/*                                                                              */
/* Resizing an image is done one AXIS at a time: the source is resampled        */
/* horizontally into an intermediate of the new width and the old height,       */
/* and that intermediate is resampled vertically into the output.  The two      */
/* passes are identical in form, which is why the contributor table below       */
/* knows nothing about images -- it is built once per axis and used for every   */
/* row or column on that axis.                                                  */
/*                                                                              */
/* AN OUTPUT PIXEL IS A WEIGHTED SUM OF INPUT PIXELS.  For output pixel n the   */
/* centre in input coordinates is (n + 0.5) * invScale, and every input pixel   */
/* within the filter's support of that centre contributes, weighted by the      */
/* kernel evaluated at the distance between them.  The half-pixel offsets are   */
/* not decoration: a pixel is a SAMPLE AT THE CENTRE OF A CELL, and dropping    */
/* the 0.5 shifts the whole image by half an output pixel -- which looks        */
/* almost right, which is what makes it dangerous.                              */
/*                                                                              */
/* THE KERNEL IS MEASURED IN DIFFERENT UNITS IN THE TWO DIRECTIONS, and this    */
/* is the single easiest thing to get wrong.                                    */
/*                                                                              */
/*   UPSAMPLING -- more output pixels than input.  Each output pixel reads a    */
/*   few input pixels around it, so the kernel keeps its natural width and is   */
/*   measured in INPUT pixels.                                                  */
/*                                                                              */
/*   DOWNSAMPLING -- fewer output pixels than input.  Each output pixel must    */
/*   average a whole neighbourhood of input pixels or the result aliases, so    */
/*   the kernel is STRETCHED by the ratio and is measured in OUTPUT pixels.     */
/*   A kernel that was not stretched would sample a handful of input pixels     */
/*   and ignore everything between them, which is point sampling wearing a      */
/*   filter's name and which produces the shimmering that a 4x downscale is     */
/*   most likely to show.                                                       */
/*                                                                              */
/* EVERY OUTPUT PIXEL'S WEIGHTS SUM TO ONE, to float rounding, enforced by      */
/* normalising after the kernel has been evaluated.  That is what makes a       */
/* flat image stay flat at every ratio and every filter, and it is a sharp      */
/* check -- but not a complete one: weights that sum to one at the wrong        */
/* offsets (a run shifted by a pixel, say) pass it and still move the image.    */
/*                                                                              */
/* EDGES CLAMP.  An output pixel near a border wants input pixels that do not   */
/* exist; their weight is folded onto the nearest pixel that does, so the sum   */
/* stays one and the border does not darken.  stb calls this STBIR_EDGE_CLAMP,  */
/* and it is the only edge mode this library exposes, as RESAMP_TryResize has   */
/* no parameter for another.                                                    */
/*------------------------------------------------------------------------------*/

/* The resampler's own header (and through it ImageBuffer.h and             */
/* ImagingDefs.h: the picture record, the memory buffers, TRUE / FALSE,     */
/* IMG_REASON_BYTES and stdint.h's fixed widths and limits); limits.h for   */
/* INT_MAX and CHAR_BIT; math.h for floor and ceil; stdarg.h and stdio.h    */
/* for the reason helpers' va_list and vsnprintf; stdlib.h for malloc,      */
/* calloc and free; string.h for memset, memmove, memcpy and strlen.        */
#include "ImageResampler.h"
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*----------------------------------------------------------------------------*/
/* RESAMP_ resampler:                                                         */
/* Image scaling: the coefficient tables, and the resize that uses them.      */
/*                                                                            */
/* PORTABILITY: pure array and floating-point work, no platform surface.      */
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* Below this many counts of alpha, a pixel is not un-premultiplied           */
/* and its color is written as zero.                                          */
/*                                                                            */
/* THE VALUE IS NOT ARBITRARY: it is the point at which the output            */
/* ALPHA ITSELF ROUNDS TO ZERO.  Resamp_ClampToByte and its 16-bit            */
/* twin add a half and truncate, so any alpha below 0.5 is stored as          */
/* 0 and the pixel is invisible however its color is filled in.               */
/* Dividing by an alpha that small would amplify float noise into a           */
/* bright speckle nobody can see but a later compositing step might.          */
/* Above it the division is well behaved -- with positive weights the         */
/* premultiplied color cannot exceed the alpha, both counted in               */
/* samples (the color already scaled by coverage), so at alpha 0.6            */
/* it is at most 0.6 and the quotient cannot exceed full scale; a             */
/* negative lobe can pass it, and the final clamp holds that.                 */
/*----------------------------------------------------------------------------*/

#define RESAMP_ALPHA_FLOOR 0.5f // below this the stored alpha is zero

/* The file's private functions, declared ahead as a documentation table;   */
/* their definitions follow in the order the work runs.                     */
static int Resamp_TryCheckAxis(int iInSize, int iOutSize, int iFilter,
                               char sReason[]); // shared dimension/filter refusal
static void Resamp_AxisGeometry(int iInSize, int iOutSize, int iFilter,
                                float *pfInvScale, float *pfOffsetScale,
                                float *pfKernelScale, float *pfSupportIn,
                                int *piRawCount, int *piMaxCount); // common float scales/support and table/scratch counts
static int Resamp_TryCheckResize(const IMG_strctBuffer *imgIn,
                                 int iNewWidth, int iNewHeight, int iFilter,
                                 int iAlphaMode, char sReason[]); // shared resize-request refusal before any buffer is sized
static void Resamp_PassHorizontal8(const uint8_t arrSrc[], int iSrcWidth,
                                   int iSrcHeight, int iChannels, const RSMPA_strctAxis *axisIn, int bPremultiply,
                                   int iAlphaChannel, float fAlphaMax, float arrColorWeight[], float arrDstIo[]);  // 8-bit source to float intermediate, its caller's checks trusted; the color weights in the caller's scratch row.
static void Resamp_PassHorizontal16(const uint16_t arrSrc[], int iSrcWidth,
                                    int iSrcHeight, int iChannels, const RSMPA_strctAxis *axisIn, int bPremultiply,
                                    int iAlphaChannel, float fAlphaMax, float arrColorWeight[], float arrDstIo[]);  // 16-bit source to float intermediate, its caller's checks trusted; the color weights in the caller's scratch row.
static void Resamp_PassVertical8(const float arrSrc[], int iWidth,
                                 int iSrcHeight, int iChannels, const RSMPA_strctAxis *axisIn, int bPremultiply,
                                 int iAlphaChannel, float fAlphaMax, uint8_t arrDstIo[]);  // Float intermediate to 8-bit output, its caller's checks trusted; cannot fail.
static void Resamp_PassVertical16(const float arrSrc[], int iWidth,
                                  int iSrcHeight, int iChannels, const RSMPA_strctAxis *axisIn, int bPremultiply,
                                  int iAlphaChannel, float fAlphaMax, uint16_t arrDstIo[]);      // Float intermediate to 16-bit output, its caller's checks trusted; cannot fail.
static uint8_t Resamp_ClampToByte(float fValue);                                                 // Clamp a finite float sample to the 8-bit output range.
static uint16_t Resamp_ClampToUshort(float fValue);                                              // Clamp a finite float sample to the 16-bit output range.
static void *Resamp_Allocate(int iCount, size_t uElementSize);                                   // A zero-filled array; NULL when refused or out of memory.
static int Resamp_Signed32(uint32_t uValue);                                                     // A 32-bit unsigned result as the signed int it stands for.
static void Resamp_SetReason(char sReason[], int iReasonCapacity, const char *sFormat, ...);     // Writes a refusal into the reason buffer, cut to fit.
static void Resamp_PrefixReason(char sReason[], int iReasonCapacity, const char *sFormat, ...);  // Puts a context in front of a reason already written.

/*----------------------------------------------------------------------------*/
/* RESAMP_FilterKernel:                                                       */
/*                                                                            */
/* Evaluates one of the five filters at a distance from its centre.           */
/*                                                                            */
/* ALL FIVE ARE EVEN FUNCTIONS -- f(-x) equals f(x) -- which is why           */
/* each folds a negative argument before doing anything else, and why         */
/* the callers below never care which side of the centre a sample             */
/* falls on.  A kernel that was accidentally asymmetric would shift           */
/* the image by a fraction of a pixel.                                        */
/*                                                                            */
/* THE SCALE ARGUMENT IS USED BY EXACTLY ONE OF THEM.  Only the box           */
/* trapezoid changes shape with the ratio; the other four are fixed           */
/* curves and ignore it.  It is still passed to all five, because             */
/* that is stb's signature and a caller should not have to know which         */
/* kernels care.                                                              */
/*                                                                            */
/* Transcoded from stb_image_resize2.h's stbir__filter_trapezoid,             */
/* _triangle, _cubic, _catmullrom and _mitchell.                              */
/*                                                                            */
/* Arguments:                                                                 */
/*     iFilter  : One of the RESAMP_FILTER_* constants.                       */
/*     fX       : Distance from the kernel's centre, in the units the         */
/*                caller is working in -- input pixels when                   */
/*                upsampling, output pixels when downsampling.                */
/*     fScale   : The ratio the box filter widens by.  Ignored by the         */
/*                other four.                                                 */
/*                                                                            */
/* Returns:                                                                   */
/*     float    : The weight, which may be NEGATIVE for Catmull-Rom           */
/*                and Mitchell -- that is what makes them sharpen.            */
/*----------------------------------------------------------------------------*/

float RESAMP_FilterKernel(int iFilter, float fX, float fScale)
{
    float fHalf;
    float fTop;
    float fFlat;

    if (fX < 0.0f)
    {   /* Every kernel here is even, so only the magnitude matters. */
        fX = -fX;
    }

    if (iFilter == RESAMP_FILTER_BOX)
    {   /* A TRAPEZOID, not a rectangle, and the difference matters    */
        /* at non-integer ratios.  A true box would include or         */
        /* exclude a whole input pixel depending on which side of a    */
        /* boundary its centre fell, so a 2.5x downscale can show      */
        /* rows alternating between two brightnesses.  Ramping the     */
        /* edges over one pixel makes the transition continuous.  At   */
        /* an INTEGER ratio the ramps land exactly on pixel            */
        /* boundaries and the result is a true box, which is why the   */
        /* name is still honest.                                       */
        fHalf = fScale / 2.0f;
        fTop  = 0.5f + fHalf;

        if (fX >= fTop)
        {   /* Outside the trapezoid entirely. */
            return(0.0f);
        }

        fFlat = 0.5f - fHalf;

        if (fX <= fFlat)
        {   /* On the flat top, where the weight is full. */
            return(1.0f);
        }

        /* On one of the ramps, falling linearly to zero at fTop. */
        return((fTop - fX) / fScale);
    }

    if (iFilter == RESAMP_FILTER_TRIANGLE)
    {   /* Linear falloff over one pixel.  On upsampling this is   */
        /* exactly bilinear interpolation.                         */
        if (fX <= 1.0f)
        {   /* Inside the support. */
            return(1.0f - fX);
        }

        /* Outside; contributes nothing. */
        return(0.0f);
    }

    if (iFilter == RESAMP_FILTER_CUBIC)
    {   /* The cubic B-spline.  It never goes negative, so it cannot   */
        /* overshoot or ring -- and it does not pass through the       */
        /* source samples either, so it BLURS even at scale 1.  That   */
        /* is a property of the curve rather than a defect.            */
        if (fX < 1.0f)
        {   /* The central lobe. */
            return((4.0f + (fX * fX * ((3.0f * fX) - 6.0f))) / 6.0f);
        }

        if (fX < 2.0f)
        {   /* The outer lobe, falling to zero at two. */
            return((8.0f + (fX * (-12.0f + (fX * (6.0f - fX))))) / 6.0f);
        }

        /* Outside the support. */
        return(0.0f);
    }

    if (iFilter == RESAMP_FILTER_CATMULLROM)
    {   /* An INTERPOLATING spline: it passes exactly through the   */
        /* source samples mathematically, though the two float      */
        /* passes and premultiplication can still keep a scale-1    */
        /* resize's bytes from matching.  Its outer lobe is         */
        /* negative, which sharpens edges and can overshoot into    */
        /* ringing on a hard one.                                   */
        if (fX < 1.0f)
        {   /* The central lobe. */
            return(1.0f - (fX * fX * (2.5f - (1.5f * fX))));
        }

        if (fX < 2.0f)
        {   /* The negative outer lobe. */
            return(2.0f - (fX * (4.0f + (fX * ((0.5f * fX) - 2.5f)))));
        }

        /* Outside the support. */
        return(0.0f);
    }

    if (iFilter == RESAMP_FILTER_MITCHELL)
    {   /* Mitchell-Netravali with B = C = 1/3, the compromise the      */
        /* authors chose to balance blurring against ringing.  Mildly   */
        /* negative outer lobe, so mildly sharpening.                   */
        if (fX < 1.0f)
        {   /* The central lobe. */
            return((16.0f + (fX * fX * ((21.0f * fX) - 36.0f))) / 18.0f);
        }

        if (fX < 2.0f)
        {   /* The outer lobe. */
            return((32.0f + (fX * (-60.0f + (fX * (36.0f - (7.0f * fX)))))) /
                18.0f);
        }

        /* Outside the support. */
        return(0.0f);
    }

    /* NOT A FILTER THIS LIBRARY KNOWS.  Zero.  Inside                       */
    /* this file it is not reached: Resamp_TryCheckAxis refuses an unknown   */
    /* filter before either build's loop calls here.  The function is        */
    /* public, though, and validates nothing for a direct caller, who gets   */
    /* a weight of zero at every distance.  (A footprint that came out all   */
    /* zeroes would not normalise away in the axis builder: it falls back    */
    /* to taking one sample whole.)                                          */
    return(0.0f);
}

/*----------------------------------------------------------------------------*/
/* RESAMP_FilterSupport:                                                      */
/*                                                                            */
/* How far from its centre a filter reaches before it is identically          */
/* zero, which is what decides how many input pixels contribute.              */
/*                                                                            */
/* GET THIS TOO SMALL AND THE FILTER IS SILENTLY TRUNCATED -- the             */
/* image is subtly wrong and the weights still sum to one, because            */
/* normalisation hides the missing tail.  Get it too LARGE and the            */
/* weights stay right, but the work is slower and the tables wider --         */
/* wide enough, on a big axis, for an allocation to be refused.  Just         */
/* outside it, the kernel must actually be zero.                              */
/*                                                                            */
/* Transcoded from stb_image_resize2.h's stbir__support_trapezoid,            */
/* _one and _two.                                                             */
/*                                                                            */
/* Arguments:                                                                 */
/*     iFilter  : One of the RESAMP_FILTER_* constants.                       */
/*     fScale   : The ratio the box filter widens by.  Ignored by the         */
/*                other four.                                                 */
/*                                                                            */
/* Returns:                                                                   */
/*     float    : The radius, in the same units the kernel takes.             */
/*----------------------------------------------------------------------------*/

float RESAMP_FilterSupport(int iFilter, float fScale)
{
    if (iFilter == RESAMP_FILTER_BOX)
    {   /* Half the flat top plus half a pixel of ramp on each side. */
        return(0.5f + (fScale / 2.0f));
    }

    if (iFilter == RESAMP_FILTER_TRIANGLE)
    {   /* Reaches exactly one pixel. */
        return(1.0f);
    }

    if (iFilter == RESAMP_FILTER_CUBIC || iFilter == RESAMP_FILTER_CATMULLROM ||
        iFilter == RESAMP_FILTER_MITCHELL)
    {   /* All three cubics have a second lobe and reach two pixels. */
        return(2.0f);
    }

    /* Not a filter this library knows: RESAMP_TryBuildAxis refuses one   */
    /* before calling here; a direct caller, unchecked, gets zero.        */
    return(0.0f);
}

/*----------------------------------------------------------------------------*/
/* RESAMP_IsKnownFilter:                                                      */
/*                                                                            */
/* Says whether a value names one of the five filters.                        */
/*                                                                            */
/* Arguments:                                                                 */
/*     iFilter  : The value to check.                                         */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when it is a RESAMP_FILTER_* constant.                      */
/*----------------------------------------------------------------------------*/

int RESAMP_IsKnownFilter(int iFilter)
{
    /* The five are consecutive, which is stb's numbering and is the   */
    /* only reason a range test is honest here rather than a list.     */
    return(iFilter >= RESAMP_FILTER_BOX && iFilter <= RESAMP_FILTER_MITCHELL);
}

/*----------------------------------------------------------------------------*/
/* RESAMP_FilterName:                                                         */
/*                                                                            */
/* A short name for a filter, for a caller's log or interface.  Public        */
/* surface, kept for callers outside the library.                             */
/*                                                                            */
/* Arguments:                                                                 */
/*     iFilter  : One of the RESAMP_FILTER_* constants.                       */
/*                                                                            */
/* Returns:                                                                   */
/*     const char * : Borrowed static name, or "unknown" for anything else.   */
/*----------------------------------------------------------------------------*/

const char *RESAMP_FilterName(int iFilter)
{
    if (iFilter == RESAMP_FILTER_BOX)
    {   /* The trapezoid. */
        return("box");
    }

    if (iFilter == RESAMP_FILTER_TRIANGLE)
    {   /* Linear. */
        return("triangle");
    }

    if (iFilter == RESAMP_FILTER_CUBIC)
    {   /* The B-spline. */
        return("cubic");
    }

    if (iFilter == RESAMP_FILTER_CATMULLROM)
    {   /* The interpolating spline. */
        return("catmull-rom");
    }

    if (iFilter == RESAMP_FILTER_MITCHELL)
    {   /* B = C = 1/3. */
        return("mitchell");
    }

    /* Not one of the five. */
    return("unknown");
}

/*----------------------------------------------------------------------------*/
/* RESAMP_TryBuildAxis:                                                       */
/*                                                                            */
/* Builds the contributor table for ONE axis -- for every output pixel,       */
/* which input pixels feed it and with what weights -- in a new record        */
/* of its own.  The allocating form, kept for every existing caller: it       */
/* checks the axis, sizes and makes the table's three vectors and the         */
/* scratch row (RESAMP_AxisSizes), and lets RESAMP_TryBuildAxisInto --        */
/* the one implementation, whose header describes the table's four steps      */
/* -- fill them.  A caller building tables again and again should call        */
/* RESAMP_TryBuildAxisInto with storage of its own.                           */
/*                                                                            */
/* Arguments:                                                                 */
/*     iInSize   : Input pixels on this axis; at least one.                   */
/*     iOutSize  : Output pixels on this axis; at least one.                  */
/*     iFilter   : One of the RESAMP_FILTER_* constants.                      */
/*     ppAxisOut : Where the table is handed back: the new table, the         */
/*                 caller's to release with RSMPA_Release, or NULL on         */
/*                 failure.  A null pointer is refused.                       */
/*     sReason   : Optional bounded refusal text; "" on success.              */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when *ppAxisOut holds the complete table; FALSE when it     */
/*           is NULL, everything made here released.                          */
/*----------------------------------------------------------------------------*/

int RESAMP_TryBuildAxis(int iInSize, int iOutSize, int iFilter, RSMPA_strctAxis **ppAxisOut,
                        char sReason[])
{
    int64_t lWeightCount;
    int bOk;
    RSMPA_strctAxis *axis;
    float *pfRaw;
    int iRawCount;
    int iMaxCount;

    /* The output slot must exist before anything is written through it. */
    if (ppAxisOut == NULL)
    {   /* No slot: refused before any buffer is touched or owned output   */
        /* is made.                                                        */
        Resamp_SetReason(sReason, IMG_REASON_BYTES, "resample: invalid native argument or extent");
        return(FALSE);
    }

    /* The table and the scratch row stay in locals until the table is   */
    /* handed back, so every failure below releases whatever was made.   */
    axis = NULL;
    pfRaw = NULL;
    bOk = FALSE;

    /* Fail closed: both outputs are defined before any test runs. */
    (*ppAxisOut) = NULL;
    Resamp_SetReason(sReason, IMG_REASON_BYTES, "");

    if (!Resamp_TryCheckAxis(iInSize, iOutSize, iFilter, sReason))
    {   /* A size out of range or an unknown filter: refused before   */
        /* anything is allocated, with the check's own reason.        */
        return(FALSE);
    }

    /* The table's stride and the scratch row's width, the same figures   */
    /* RESAMP_TryBuildAxisInto checks the storage against.                */
    RESAMP_AxisSizes(iInSize, iOutSize, iFilter, &iMaxCount, &iRawCount);

    /* The table, with room for every output pixel's run. Its element         */
    /* count is output length times the capped stride, not the sum of those   */
    /* lengths, so the product is made in int64_t before it is tested.        */
    lWeightCount = (int64_t)iOutSize * iMaxCount;

    if (lWeightCount > INT_MAX)
    {   /* The table's extents are int element counts, so a larger table     */
        /* is refused.  A guard: Resamp_AxisGeometry bounds the product      */
        /* under seven times 2^24 at the largest axes admitted, so this      */
        /* cannot fire; it keeps the (int) casts below from ever wrapping.   */
        Resamp_SetReason(sReason, IMG_REASON_BYTES,
            "resample: contributor table exceeds the maximum element count");
        goto RESAMP_TryBuildAxis_error_cleanup;
    }

    /* The table owns its record and each separately allocated vector. */
    axis = malloc(sizeof(*axis));

    if (axis == NULL)
    {   /* No memory for the record; there are no vectors to release yet. */
        Resamp_SetReason(sReason, IMG_REASON_BYTES, "resample: not enough memory for an axis record");
        goto RESAMP_TryBuildAxis_error_cleanup;
    }

    /* Initialize flags before any partial allocation can fail. */
    RSMPA_Init(axis);
    axis->RSMPA_bOwnsRecord = TRUE;

    /* The record's identity, then its three vectors, each allocated on its    */
    /* own with its extent and its owner flag.  The flags are set before the   */
    /* test below because a null vector is safe to release, so the cleanup     */
    /* frees whichever of the three were made.                                 */
    axis->RSMPA_iInSize = iInSize;
    axis->RSMPA_iOutSize = iOutSize;
    axis->RSMPA_iFilter = iFilter;
    axis->RSMPA_iMaxCount = iMaxCount;
    axis->RSMPA_piFirst = Resamp_Allocate(iOutSize, sizeof(*axis->RSMPA_piFirst));
    axis->RSMPA_piCount = Resamp_Allocate(iOutSize, sizeof(*axis->RSMPA_piCount));
    axis->RSMPA_pfWeights = Resamp_Allocate((int)lWeightCount, sizeof(*axis->RSMPA_pfWeights));
    axis->RSMPA_iFirstLength = iOutSize;
    axis->RSMPA_iCountLength = iOutSize;
    axis->RSMPA_iWeightsLength = (int)lWeightCount;
    axis->RSMPA_bOwnsFirst = TRUE;
    axis->RSMPA_bOwnsCount = TRUE;
    axis->RSMPA_bOwnsWeights = TRUE;

    if (axis->RSMPA_piFirst == NULL || axis->RSMPA_piCount == NULL ||
        axis->RSMPA_pfWeights == NULL)
    {   /* A vector could not be allocated; the release below takes the   */
        /* null vectors of a part-built table.                            */
        Resamp_SetReason(sReason, IMG_REASON_BYTES, "resample: not enough memory for contributor tables");
        goto RESAMP_TryBuildAxis_error_cleanup;
    }

    /* One scratch row of raw weights, as wide as an unclamped range          */
    /* can be, reused for each output pixel.  Where the stride is             */
    /* capped it is wider than one output pixel's slots in the table,         */
    /* at most about twice the support; it may exceed the stored table on a   */
    /* large downscale to one pixel.                                          */
    pfRaw = Resamp_Allocate(iRawCount, sizeof(*pfRaw));

    if (pfRaw == NULL)
    {   /* No memory for the scratch row, whose width is uncapped whatever   */
        /* the stored stride; the cleanup releases the record.               */
        Resamp_SetReason(sReason, IMG_REASON_BYTES, "resample: not enough memory for raw weights");
        goto RESAMP_TryBuildAxis_error_cleanup;
    }

    /* The one implementation, into the vectors and scratch just made. */
    if (!RESAMP_TryBuildAxisInto(iInSize, iOutSize, iFilter, axis, IMG_Floats(pfRaw, iRawCount),
                                 sReason))
    {   /* Refused; its reason stands, and the cleanup below releases   */
        /* the record and its vectors.                                  */
        goto RESAMP_TryBuildAxis_error_cleanup;
    }

    /* Handed over only once every output pixel's run is written. */
    (*ppAxisOut) = axis;

    /* The caller owns the table now: the local is cleared so the cleanup   */
    /* below does not release it, and the build reports success.            */
    axis = NULL;
    bOk = TRUE;

RESAMP_TryBuildAxis_error_cleanup:
    /* The scratch row is always freed.  The table is released here        */
    /* unless it was handed back above, which cleared the local, so only   */
    /* a complete table ever leaves this function.                         */
    free(pfRaw);
    RSMPA_Release(&axis);

    /* TRUE once the table was handed back; FALSE on any refusal above. */
    return(bOk);
}

/*----------------------------------------------------------------------------*/
/* RESAMP_AxisSizes:                                                          */
/*                                                                            */
/* The sizes RESAMP_TryBuildAxisInto needs for one axis: the table's          */
/* stride (how many weights each output pixel's run may hold) and the         */
/* scratch row's width.  The table's start and count arrays are each          */
/* the output length, its weight array the output length times the            */
/* stride.  The axis must be one Resamp_TryCheckAxis accepts.                 */
/*                                                                            */
/* Arguments:                                                                 */
/*     iInSize    : Input pixels on an axis Resamp_TryCheckAxis accepts.      */
/*     iOutSize   : Output pixels on that axis.                               */
/*     iFilter    : One of the RESAMP_FILTER_* constants.                     */
/*     piMaxCount : Receives the weight table's stride.                       */
/*     piRawCount : Receives the scratch row's width in elements.             */
/*                                                                            */
/* Returns:                                                                   */
/*     void : Both sizes are written; a null slot means neither is.           */
/*----------------------------------------------------------------------------*/

void RESAMP_AxisSizes(int iInSize, int iOutSize, int iFilter,
                      int *piMaxCount, int *piRawCount)
{
    float fInvScale;
    float fOffsetScale;
    float fKernelScale;
    float fSupportIn;

    if (piMaxCount == 0 || piRawCount == 0)
    {   /* A missing output slot: nothing is written. */
        return;
    }

    /* The geometry carries both sizes; the scales are not needed here. */
    Resamp_AxisGeometry(iInSize, iOutSize, iFilter, &fInvScale,
                        &fOffsetScale, &fKernelScale, &fSupportIn,
                        piRawCount, piMaxCount);

    /* The caller receives sizes for its already-validated axis. */
}

/*----------------------------------------------------------------------------*/
/* Resamp_TryCheckAxis:                                                       */
/*                                                                            */
/* Whether an axis can be built: both sizes within the range the              */
/* resampler admits, and a filter it knows.  Shared by the cover and          */
/* the Into form, so both refuse with the same words.                         */
/*                                                                            */
/* Arguments:                                                                 */
/*     iInSize  : Input pixels on the axis.                                   */
/*     iOutSize : Output pixels on the axis.                                  */
/*     iFilter  : Requested filter.                                           */
/*     sReason  : Optional bounded refusal text.                              */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE means the axis can be built; FALSE supplies its refusal.    */
/*----------------------------------------------------------------------------*/

static int Resamp_TryCheckAxis(int iInSize, int iOutSize, int iFilter,
                               char sReason[])
{
    /* Clear until a test below refuses. */
    Resamp_SetReason(sReason, IMG_REASON_BYTES, "");

    if (iInSize < RESAMP_MIN_DIMENSION || iInSize > RESAMP_MAX_DIMENSION)
    {   /* An axis of no pixels has no centres to sample. */
        Resamp_SetReason(sReason, IMG_REASON_BYTES,
                         "resample: an input axis of %d pixels is outside the range %d to %d",
                         iInSize, RESAMP_MIN_DIMENSION, RESAMP_MAX_DIMENSION);
        return(FALSE);
    }

    if (iOutSize < RESAMP_MIN_DIMENSION || iOutSize > RESAMP_MAX_DIMENSION)
    {   /* Likewise for the output. */
        Resamp_SetReason(sReason, IMG_REASON_BYTES,
                         "resample: an output axis of %d pixels is outside the range %d to %d",
                         iOutSize, RESAMP_MIN_DIMENSION, RESAMP_MAX_DIMENSION);
        return(FALSE);
    }

    if (!RESAMP_IsKnownFilter(iFilter))
    {   /* Zero lands here, which is the point: an uninitialised     */
        /* filter is a caller mistake worth saying out loud rather   */
        /* than quietly meaning box.                                 */
        Resamp_SetReason(sReason, IMG_REASON_BYTES,
                         "resample: filter %d is not one of RESAMP_FILTER_BOX, _TRIANGLE, _CUBIC, _CATMULLROM or _MITCHELL",
                         iFilter);
        return(FALSE);
    }

    /* Both sizes in range and the filter known. */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* Resamp_AxisGeometry:                                                       */
/*                                                                            */
/* The numbers an axis is built from: the inverse scale, the offset           */
/* and kernel scales for the direction, the support in input pixels,          */
/* the scratch row's width and the table's stride.  Shared by                 */
/* RESAMP_AxisSizes and RESAMP_TryBuildAxisInto, so the sizes a               */
/* caller is told are exactly the ones the build uses.  The axis must         */
/* be one Resamp_TryCheckAxis accepts.                                        */
/*                                                                            */
/* Arguments:                                                                 */
/*     iInSize       : Validated input pixel count.                           */
/*     iOutSize      : Validated output pixel count.                          */
/*     iFilter       : Known filter.                                          */
/*     pfInvScale    : Receives input over output.                            */
/*     pfOffsetScale : Receives the offset factor in kernel units.            */
/*     pfKernelScale : Receives the kernel scale argument.                    */
/*     pfSupportIn   : Receives support in input pixels.                      */
/*     piRawCount    : Receives raw scratch-row elements.                     */
/*     piMaxCount    : Receives table stride in float elements.               */
/*                                                                            */
/* Returns:                                                                   */
/*     void : All geometry outputs are written; this performs no allocation.  */
/*----------------------------------------------------------------------------*/

static void Resamp_AxisGeometry(int iInSize, int iOutSize, int iFilter,
                                float *pfInvScale, float *pfOffsetScale,
                                float *pfKernelScale, float *pfSupportIn,
                                int *piRawCount, int *piMaxCount)
{
    float fScale;

    /* The ratio both ways: one decides the direction, the other   */
    /* places the centres in input coordinates.                    */
    fScale = (float)iOutSize / (float)iInSize;
    *pfInvScale = (float)iInSize / (float)iOutSize;

    if (fScale >= 1.0f)
    {   /* UPSAMPLING. The kernel keeps its natural width and the         */
        /* offsets below are measured in INPUT pixels, so a unit step     */
        /* along the input is a unit step for the kernel. Its scale       */
        /* argument is the INVERSE scale, as stb's gather passes it,      */
        /* and the box's support takes the same: only the box reads it,   */
        /* its flat top widening as the ratio grows, so a large upscale   */
        /* stays close to nearest-neighbour with a ramp one output        */
        /* pixel wide, and the support stops where its ramp ends.         */
        *pfOffsetScale = 1.0f;
        *pfKernelScale = *pfInvScale;
        *pfSupportIn = RESAMP_FilterSupport(iFilter, *pfInvScale);
    }
    else
    {   /* DOWNSAMPLING. The kernel is stretched to cover the whole   */
        /* input neighbourhood an output pixel averages, so the       */
        /* offsets are converted to OUTPUT pixels before the kernel   */
        /* sees them -- which is what multiplying by fScale does in   */
        /* the build -- and the support correspondingly widens in     */
        /* input pixels. The kernel's scale argument is the same      */
        /* scale, as stb's scatter passes it.                         */
        *pfOffsetScale = fScale;
        *pfKernelScale = fScale;
        *pfSupportIn = RESAMP_FilterSupport(iFilter, fScale) * *pfInvScale;
    }

    /* THE WIDEST ANY OUTPUT PIXEL's UNCLAMPED RANGE CAN BE, plus a      */
    /* slot of headroom for the rounding in the range arithmetic: the    */
    /* scratch row's width, computed once from the support rather than   */
    /* discovered by growing an array.                                   */
    *piRawCount = (int)ceil((double)(*pfSupportIn * 2.0f)) + 2;

    /* THE TABLE's STRIDE: the same width, unless the filter is wider     */
    /* than the whole image. That is legal -- it happens on any large     */
    /* downscale -- and then the range still runs past both ends, but     */
    /* the fold lands every weight on one of the iInSize pixels that      */
    /* exist, so no stored run is longer than the image and the table     */
    /* needs no more. Only what is STORED is capped: the range itself     */
    /* is evaluated whole into the scratch row, so every input pixel      */
    /* within the support keeps its weight. The table is the output       */
    /* length TIMES this stride, which is at most twice the support in    */
    /* input pixels plus three: on an upscale at most six; on a           */
    /* downscale the product is at most 4 x in + 3 x out. Either way it   */
    /* stays under seven times 2^24 at the largest axes admitted, which   */
    /* an int holds.                                                      */
    *piMaxCount = *piRawCount;

    if (*piMaxCount > iInSize)
    {   /* A filter wider than the image: the stride is the image's width. */
        *piMaxCount = iInSize;
    }
}

/*----------------------------------------------------------------------------*/
/* RESAMP_TryBuildAxisInto:                                                   */
/*                                                                            */
/* Builds the contributor table for ONE axis: for every output pixel,         */
/* which input pixels feed it and with what weights -- into a record          */
/* whose arrays the caller supplies, sized by RESAMP_AxisSizes, so a          */
/* caller resizing image after image makes them once.  Arrays longer          */
/* than needed are fine; shorter ones are refused.                            */
/*                                                                            */
/* THIS TABLE IS THE HEART OF THE RESAMPLER.  Once this table is right, the   */
/* two passes that use it are loops.                                          */
/*                                                                            */
/* THE FOUR STEPS, in the order stb does them and for the reasons its         */
/* source and this file's header give:                                        */
/*                                                                            */
/*   1. CENTRE.  Output pixel n samples input coordinate                      */
/*      (n + 0.5) * invScale.  The half-pixels make the centres of            */
/*      cells line up; dropping them shifts the image by half an              */
/*      output pixel.                                                         */
/*                                                                            */
/*   2. RANGE.  Every input pixel whose centre is within the support          */
/*      of that point contributes.  The range is computed UNCLAMPED,          */
/*      so near a border it runs off the end of the image -- that is          */
/*      deliberate and step 4 deals with it.                                  */
/*                                                                            */
/*   3. NORMALISE.  Divide by the total so the weights sum to one.            */
/*      Done BEFORE the edge fold, which is stb's order.  Folding             */
/*      first would give the same answer in exact arithmetic --               */
/*      folding moves weight around without changing the total --             */
/*      though in float the two orders can differ in the last bits.           */
/*      Following the source keeps the two diffable.                          */
/*                                                                            */
/*   4. FOLD THE EDGE.  A weight belonging to an input pixel that             */
/*      does not exist is added to the nearest one that does.  The            */
/*      sum stays one, so the border neither darkens nor brightens.           */
/*                                                                            */
/* THE UNITS DIFFER BETWEEN THE TWO DIRECTIONS and that is the single         */
/* easiest thing to get wrong here; this file's header explains why.          */
/* Upsampling measures the kernel in INPUT pixels; downsampling               */
/* stretches it and measures in OUTPUT pixels.                                */
/*                                                                            */
/* Arguments:                                                                 */
/*     iInSize  : Input pixels on this axis; at least one.                    */
/*     iOutSize : Output pixels on this axis; at least one.                   */
/*     iFilter  : One of the RESAMP_FILTER_* constants.                       */
/*     axis     : The caller's record: its RSMPA_piFirst and RSMPA_piCount    */
/*                at least iOutSize long by their extents, its                */
/*                RSMPA_pfWeights at least iOutSize times the stride; its     */
/*                sizes and contents are set here, its vectors, extents and   */
/*                owner flags left as they are.  A null pointer is refused.   */
/*     mbufRaw  : The caller's scratch row, at least the width                */
/*                RESAMP_AxisSizes gives; reused and never released here.     */
/*                A null pointer is refused.                                  */
/*     sReason  : Optional bounded refusal text.                              */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when the table is filled, nothing allocated; FALSE a        */
/*           refusal, the caller's storage still the caller's and the table's */
/*           contents undefined.                                              */
/*----------------------------------------------------------------------------*/

int RESAMP_TryBuildAxisInto(int iInSize, int iOutSize, int iFilter,
                            RSMPA_strctAxis *axis, IMG_strctFloats mbufRaw, char sReason[])
{
    float *pRaw;
    int iRawLength;
    float fInvScale;
    float fOffsetScale;
    float fKernelScale;
    float fSupportIn;
    double dblCentre;
    float fOffset;
    float fWeight;
    float fTotal;
    int iRawCount;
    int iMaxCount;
    int iFirst;
    int iLast;
    int iRunFirst;
    int iRunLast;
    int iClamped;
    int iAt;
    int iCount;
    int n;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pRaw = mbufRaw.IMGFL_pData;
    iRawLength = mbufRaw.IMGFL_iCount;

    /* Clear until a test below refuses. */
    Resamp_SetReason(sReason, IMG_REASON_BYTES, "");

    if (axis == 0 || pRaw == 0)
    {   /* A missing argument, not a bad axis: refused.  The text names the   */
        /* scratch row arrRaw: refusal words kept unchanged for any caller    */
        /* that matches them.                                                 */
        Resamp_SetReason(sReason, IMG_REASON_BYTES,
                         "resample: axis and arrRaw must both be given");
        return(FALSE);
    }

    if (!Resamp_TryCheckAxis(iInSize, iOutSize, iFilter, sReason))
    {   /* A size out of range or an unknown filter. */
        return(FALSE);
    }

    /* The scales for this direction, the support, the scratch row's   */
    /* width and the table's stride.                                   */
    Resamp_AxisGeometry(iInSize, iOutSize, iFilter, &fInvScale, &fOffsetScale,
                        &fKernelScale, &fSupportIn, &iRawCount, &iMaxCount);

    if (axis->RSMPA_piFirst == 0 || axis->RSMPA_piCount == 0 ||
        axis->RSMPA_pfWeights == 0 || axis->RSMPA_iFirstLength < iOutSize ||
        axis->RSMPA_iCountLength < iOutSize ||
        (int64_t)axis->RSMPA_iWeightsLength < (int64_t)iOutSize * iMaxCount ||
        iRawLength < iRawCount)
    {   /* The caller's arrays are missing or too short for this axis. */
        Resamp_SetReason(sReason, IMG_REASON_BYTES,
                         "resample: an axis of %d outputs needs %d starts and counts, %lld weights and a %d-wide scratch row",
                         iOutSize, iOutSize,
                         (long long)((int64_t)iOutSize * iMaxCount), iRawCount);
        return(FALSE);
    }

    /* The table's identity and stride, set on the caller's record.  Its     */
    /* vectors, their extents and its owner flags are the caller's and are   */
    /* left as they are, whether the build succeeds or not.                  */
    axis->RSMPA_iInSize = iInSize;
    axis->RSMPA_iOutSize = iOutSize;
    axis->RSMPA_iFilter = iFilter;
    axis->RSMPA_iMaxCount = iMaxCount;

    for (n = 0; n < iOutSize; n++)
    {   /* One output pixel per iteration. */

        /* STEP 1: where this output pixel sits in input coordinates,     */
        /* in a double, as are the candidates' positions below.  A        */
        /* float holds every half pixel only below 2^23 and an axis may   */
        /* be twice that: past it the half rounds away, the weights       */
        /* land at the wrong offsets, and a scale-one axis no longer      */
        /* reproduces its input.  A double holds every coordinate an      */
        /* admitted axis reaches far more finely than any kernel needs;   */
        /* only the small offset is handed to the kernel as a float.      */
        dblCentre = ((double)n + 0.5) * (double)fInvScale;

        /* STEP 2: the unclamped range of input pixels within reach.    */
        /* The +0.5 and -0.5 convert a coordinate span into the pixel   */
        /* INDICES whose centres fall inside it.                        */
        iFirst = (int)floor(dblCentre - (double)fSupportIn + 0.5);
        iLast  = (int)floor(dblCentre + (double)fSupportIn - 0.5);

        if (iLast < iFirst)
        {   /* A support narrower than one pixel can leave the two   */
            /* crossed, which stb guards the same way.  One pixel    */
            /* always contributes.                                   */
            iLast = iFirst;
        }

        if ((iLast - iFirst + 1) > iRawCount)
        {   /* A GUARD.  The range spans at most twice the support plus   */
            /* one pixel, inside the scratch row's width by its           */
            /* headroom slot, so by the arithmetic this does not fire;    */
            /* it keeps the row's bounds from resting on that alone.      */
            iLast = iFirst + iRawCount - 1;
        }

        /* Evaluate the kernel across that range, in the units this   */
        /* direction works in.                                        */
        fTotal = 0.0f;
        iCount = iLast - iFirst + 1;

        for (i = 0; i < iCount; i++)
        {   /* One candidate input pixel per iteration: its distance       */
            /* from the centre in the kernel's units, worked in a double   */
            /* and handed over as a float, then its weight.                */
            fOffset = (float)((dblCentre - ((double)(iFirst + i) + 0.5)) * (double)fOffsetScale);
            fWeight = RESAMP_FilterKernel(iFilter, fOffset, fKernelScale);

            if (fWeight < RESAMP_SMALL_WEIGHT && fWeight > -RESAMP_SMALL_WEIGHT)
            {   /* Flush a vanishing tail to a true zero. */
                fWeight = 0.0f;
            }

            /* Kept, and counted toward the total. */
            pRaw[i] = fWeight;
            fTotal = fTotal + fWeight;
        }

        /* STEP 3: normalise, so the weights sum to one and a flat   */
        /* image stays flat.                                         */
        if (fTotal > RESAMP_SMALL_WEIGHT || fTotal < -RESAMP_SMALL_WEIGHT)
        {   /* An ordinary filter footprint. */
            for (i = 0; i < iCount; i++)
            {   /* One weight per iteration. */
                pRaw[i] = pRaw[i] / fTotal;
            }
        }
        else
        {   /* A TOTAL AT OR NEAR ZERO: every weight flushed, or the   */
            /* negative lobes of a cubic all but cancelling the rest   */
            /* on a degenerate footprint.  Dividing by an exact zero   */
            /* would give infinities, and by a tiny total would blow   */
            /* the weights up, so the pixel falls back to taking one   */
            /* sample whole.                                           */
            for (i = 0; i < iCount; i++)
            {   /* Clear the cancelled weights. */
                pRaw[i] = 0.0f;
            }

            /* The first candidate of the range, not its centre. */
            pRaw[0] = 1.0f;
        }

        /* STEP 4: fold anything outside the image onto the nearest   */
        /* pixel inside it, then write the run into the table.        */
        for (i = 0; i < iMaxCount; i++)
        {   /* Clear this output pixel's slots before accumulating. */
            axis->RSMPA_pfWeights[(n * iMaxCount) + i] = 0.0f;
        }

        /* THE RUN IS THE CLAMPED RANGE.  iFirst and iLast are kept    */
        /* UNTOUCHED here and the clamped pair gets its own names --   */
        /* the fold below has to map each weight from its ORIGINAL     */
        /* input index onto its clamped home, so overwriting the       */
        /* original base would silently shift every weight near a      */
        /* border.  That is a one-character mistake that produces a    */
        /* picture which is right in the middle and wrong at the       */
        /* edges, so the two are named apart rather than reused.       */
        iRunFirst = RESAMP_ClampIndex(iFirst, iInSize);
        iRunLast  = RESAMP_ClampIndex(iLast, iInSize);

        /* What the two passes read for this output pixel.  The run   */
        /* lies inside the image, and clamping never moves two        */
        /* indices further apart, so it is no longer than the range   */
        /* either -- though a range wholly off one end clamps to an   */
        /* edge pixel outside it.  So it never passes the stride,     */
        /* which is the smaller of the two lengths.                   */
        axis->RSMPA_piFirst[n] = iRunFirst;
        axis->RSMPA_piCount[n] = iRunLast - iRunFirst + 1;

        for (i = 0; i < iCount; i++)
        {   /* One weight per iteration, onto its clamped home.  The   */
            /* offset cannot fall outside the run: the clamp lands     */
            /* every index in 0 .. iInSize-1, and the run spans from   */
            /* the clamped first to the clamped last, so it contains   */
            /* every clamped value by construction.                    */
            iClamped = RESAMP_ClampIndex(iFirst + i, iInSize);
            iAt      = iClamped - iRunFirst;

            axis->RSMPA_pfWeights[(n * iMaxCount) + iAt] =
                axis->RSMPA_pfWeights[(n * iMaxCount) + iAt] + pRaw[i];
        }
    }

    /* A contributor table every row or column on this axis can use,   */
    /* every output pixel's run written into the caller's record.      */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* RESAMP_ClampIndex:                                                         */
/*                                                                            */
/* Brings a pixel index inside the image, which is the whole of the           */
/* CLAMP edge mode.                                                           */
/*                                                                            */
/* Arguments:                                                                 */
/*     iIndex  : The index, possibly outside the image.                       */
/*     iSize   : The axis length in pixels; positive for an in-range result.  */
/*                                                                            */
/* Returns:                                                                   */
/*     int     : The index, brought into 0 .. iSize-1.                        */
/*----------------------------------------------------------------------------*/

int RESAMP_ClampIndex(int iIndex, int iSize)
{
    if (iIndex < 0)
    {   /* Off the top or left. */
        return(0);
    }

    if (iIndex >= iSize)
    {   /* Off the bottom or right: the last pixel.  The subtraction is     */
        /* made unsigned and turned back, so even an iSize no caller here   */
        /* passes (INT_MIN) cannot overflow a signed int.                   */
        return(Resamp_Signed32((uint32_t)iSize - 1u));
    }

    /* Already inside. */
    return(iIndex);
}

/*----------------------------------------------------------------------------*/
/*                                                                            */
/*   THE RESIZE.  Everything above is per-axis arithmetic                     */
/*   with no image in it; everything below moves pixels.                      */
/*                                                                            */
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* RESAMP_TryResize:                                                          */
/*                                                                            */
/* Scales an image to a new size with one of the five filters, into a new     */
/* IMG_strctBuffer.  The allocating form, kept for every existing caller:     */
/* it checks the request (Resamp_TryCheckResize), sizes and makes the two     */
/* axis tables, the scratch row, the intermediate and the output picture      */
/* (RESAMP_ResizeScratchSizes, IMG_TryAllocate), and lets                     */
/* RESAMP_TryResizeInto -- the one implementation -- fill them.  A caller     */
/* that resizes again and again should call RESAMP_TryResizeInto with         */
/* storage of its own.                                                        */
/*                                                                            */
/* HOW IT WORKS, IN ONE PARAGRAPH.  A separable filter lets the two           */
/* axes be done one at a time.  The source is resampled HORIZONTALLY          */
/* into a float intermediate of the new width and the OLD height, and         */
/* that intermediate is resampled VERTICALLY into the output.  Both           */
/* passes read a contributor table built once per axis by                     */
/* RESAMP_TryBuildAxisInto, which is why the kernel is evaluated a few        */
/* thousand times in a resize and not a few million times in the              */
/* inner loops.                                                               */
/*                                                                            */
/* THE INPUT IS NEVER WRITTEN TO and the output is always a fresh             */
/* buffer, so a caller may keep using the source afterwards and may           */
/* resize the same image repeatedly.                                          */
/*                                                                            */
/* WHY THERE IS NO SHORTCUT FOR "SAME SIZE".  Asking for the size the         */
/* image already has runs the full pipeline, and that is correct              */
/* rather than lazy: CUBIC and MITCHELL are BLURRING kernels and are          */
/* meant to blur at scale 1, so returning a copy would silently give          */
/* a caller a different answer from the one the filter names.                 */
/* TRIANGLE and CATMULLROM pass through the samples at pixel centres, so at   */
/* scale 1 they give the image back -- though large float coordinates and     */
/* premultiplied zero-alpha colors can still keep the bytes from matching.    */
/*                                                                            */
/* THE RESULT KEEPS THE SOURCE'S DEPTH AND CHANNEL COUNT.  Resizing           */
/* is a geometry operation; narrowing 16 bits to 8 on the way through         */
/* would be a second, invisible decision, and a caller who wants it           */
/* converts the depth itself: this library offers no depth converter.         */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn       : The image to scale.  Eight- OR sixteen-bit               */
/*                   samples, 1 to 4 channels.  Not modified.                 */
/*     iNewWidth   : Width of the result in pixels; at least 1.               */
/*     iNewHeight  : Height of the result in pixels; at least 1.              */
/*     iFilter     : One of the RESAMP_FILTER_* constants.  Zero is           */
/*                   refused rather than quietly defaulted.                   */
/*     iAlphaMode  : RESAMP_ALPHA_PREMULTIPLIED (0, the default and           */
/*                   the right answer for coverage alpha) or                  */
/*                   RESAMP_ALPHA_STRAIGHT (1).  Has no effect on an          */
/*                   image with no alpha channel, and is ACCEPTED             */
/*                   rather than refused there, so a caller resizing          */
/*                   a mixed set need not vary it per image.  A picture       */
/*                   whose every alpha sample is at full scale gives the      */
/*                   straight result in either mode.                          */
/*     ppImgOut    : Where the scaled image is handed back: a new picture,    */
/*                   the caller's to release with IMG_Release, or NULL on     */
/*                   failure.  A null pointer is refused.                     */
/*     sReason     : Optional bounded refusal text; "" on success.            */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE when *ppImgOut holds the scaled image; FALSE a refusal,     */
/*           no image handed back and sReason saying why.                     */
/*----------------------------------------------------------------------------*/

int RESAMP_TryResize(const IMG_strctBuffer *imgIn, int iNewWidth, int iNewHeight, int iFilter,
                     int iAlphaMode, IMG_strctBuffer **ppImgOut, char sReason[])
{
    RSMPA_strctAxis axisWideValue;
    RSMPA_strctAxis axisTallValue;
    RSMPA_strctAxis *axisWide;
    RSMPA_strctAxis *axisTall;
    IMG_strctBuffer *imgNew;
    float *pRaw;
    float *pMiddle;
    int64_t lMiddleCount;
    int64_t lWideWeights;
    int64_t lTallWeights;
    int iWideMax;
    int iTallMax;
    int iRawCount;

    /* The two tables are records on this function's stack, owning only the   */
    /* vectors made below; their release frees those vectors and leaves the   */
    /* records, and no record escapes.                                        */
    RSMPA_Init(&axisWideValue);
    RSMPA_Init(&axisTallValue);
    axisWide = &axisWideValue;
    axisTall = &axisTallValue;
    imgNew = 0;
    pRaw = 0;
    pMiddle = 0;
    Resamp_SetReason(sReason, IMG_REASON_BYTES, "");

    if (ppImgOut == 0)
    {   /* No slot to receive the image: refused before anything is made. */
        Resamp_SetReason(sReason, IMG_REASON_BYTES, "resample: image output is null");
        return(FALSE);
    }

    /* Fail closed: the output is set before the first request test. */
    *ppImgOut = 0;

    if (!Resamp_TryCheckResize(imgIn, iNewWidth, iNewHeight, iFilter,
                               iAlphaMode, sReason))
    {   /* No image, a bad one, a bad size, filter or mode, or an   */
        /* intermediate past an array: refused before allocating.   */
        goto RESAMP_TryResize_error_cleanup;
    }

    /* Every scratch size this resize needs. */
    RESAMP_ResizeScratchSizes(imgIn->IMG_iWidth, imgIn->IMG_iHeight,
                              imgIn->IMG_iChannels, iNewWidth, iNewHeight,
                              iFilter, &lMiddleCount, &iWideMax,
                              &iTallMax, &iRawCount);

    /* The shared axis geometry bounds these counts within int; they are   */
    /* made in int64_t all the same before narrowing to the int extents.   */
    lWideWeights = (int64_t)iNewWidth * iWideMax;
    lTallWeights = (int64_t)iNewHeight * iTallMax;

    if (lWideWeights > (int64_t)INT_MAX || lTallWeights > (int64_t)INT_MAX)
    {   /* A GUARD: by the geometry this does not fire; it keeps the   */
        /* extents' range from resting on that arithmetic alone.       */
        Resamp_SetReason(sReason, IMG_REASON_BYTES,
                         "resample: contributor table exceeds the maximum element count");
        goto RESAMP_TryResize_error_cleanup;
    }

    /* The two axis tables, the scratch row and the intermediate,              */
    /* each sized by the request, so running out of memory is answered FALSE   */
    /* with the intermediate's size in the reason.  The owner flags are set    */
    /* before any allocation can fail: a null vector releases safely.          */
    axisWide->RSMPA_bOwnsFirst = TRUE;
    axisWide->RSMPA_bOwnsCount = TRUE;
    axisWide->RSMPA_bOwnsWeights = TRUE;
    axisWide->RSMPA_iFirstLength = iNewWidth;
    axisWide->RSMPA_iCountLength = iNewWidth;
    axisWide->RSMPA_iWeightsLength = (int)lWideWeights;
    axisTall->RSMPA_bOwnsFirst = TRUE;
    axisTall->RSMPA_bOwnsCount = TRUE;
    axisTall->RSMPA_bOwnsWeights = TRUE;
    axisTall->RSMPA_iFirstLength = iNewHeight;
    axisTall->RSMPA_iCountLength = iNewHeight;
    axisTall->RSMPA_iWeightsLength = (int)lTallWeights;
    axisWide->RSMPA_piFirst = Resamp_Allocate(iNewWidth, sizeof(int));
    axisWide->RSMPA_piCount = Resamp_Allocate(iNewWidth, sizeof(int));
    axisWide->RSMPA_pfWeights = Resamp_Allocate((int)lWideWeights, sizeof(float));
    axisTall->RSMPA_piFirst = Resamp_Allocate(iNewHeight, sizeof(int));
    axisTall->RSMPA_piCount = Resamp_Allocate(iNewHeight, sizeof(int));
    axisTall->RSMPA_pfWeights = Resamp_Allocate((int)lTallWeights, sizeof(float));
    pRaw = Resamp_Allocate(iRawCount, sizeof(float));
    pMiddle = Resamp_Allocate((int)lMiddleCount, sizeof(float));

    if (axisWide->RSMPA_piFirst == 0 || axisWide->RSMPA_piCount == 0 ||
        axisWide->RSMPA_pfWeights == 0 || axisTall->RSMPA_piFirst == 0 ||
        axisTall->RSMPA_piCount == 0 || axisTall->RSMPA_pfWeights == 0 ||
        pRaw == 0 || pMiddle == 0)
    {   /* Not enough memory for the tables or the intermediate. */
        Resamp_SetReason(sReason, IMG_REASON_BYTES,
                         "resample: the intermediate needs %lld samples, more memory than is available",
                         (long long)lMiddleCount);
        goto RESAMP_TryResize_error_cleanup;
    }

    if (!IMG_TryAllocate(iNewWidth, iNewHeight, imgIn->IMG_iChannels,
                         imgIn->IMG_iBitsPerSample, &imgNew, sReason))
    {   /* The two axes accepted the sizes one at a time; their   */
        /* product can still be refused or not fit in memory.     */
        /* THE OUTPUT KEEPS THE SOURCE'S DEPTH: resizing is a     */
        /* geometry operation and has no business narrowing or    */
        /* widening a sample.                                     */
        Resamp_PrefixReason(sReason, IMG_REASON_BYTES,
                            "resample: the output buffer could not be allocated: ");
        goto RESAMP_TryResize_error_cleanup;
    }

    /* The one implementation, into the buffers just made. */
    if (!RESAMP_TryResizeInto(imgIn, iNewWidth, iNewHeight, iFilter,
                             iAlphaMode, axisWide, axisTall,
                             IMG_Floats(pRaw, iRawCount), IMG_Floats(pMiddle, (int)lMiddleCount),
                             imgNew, sReason))
    {   /* Refused; its reason stands. */
        goto RESAMP_TryResize_error_cleanup;
    }

    /* Handed over only once the output is complete. */
    *ppImgOut = imgNew;

    /* Only the picture leaves: the two tables' vectors (owned, by their   */
    /* flags), the scratch row and the intermediate are released here.     */
    RSMPA_Release(&axisWide);
    RSMPA_Release(&axisTall);
    free(pRaw);
    free(pMiddle);

    /* The scaled image, in arrays of its own. */
    return(TRUE);

    /* A refusal: the table vectors, the scratch row, the intermediate and   */
    /* the picture made above are released, and no image is handed back.     */
RESAMP_TryResize_error_cleanup:
    RSMPA_Release(&axisWide);
    RSMPA_Release(&axisTall);
    IMG_Release(&imgNew);
    free(pRaw);
    free(pMiddle);

    /* Refused: *ppImgOut stays NULL and sReason says why. */
    return(FALSE);
}

/*----------------------------------------------------------------------------*/
/* RESAMP_ResizeScratchSizes:                                                 */
/*                                                                            */
/* The sizes RESAMP_TryResizeInto's buffers must have: the                    */
/* intermediate's sample count (the NEW width by the OLD height by            */
/* the channels), each axis table's stride (its start and count arrays        */
/* are the new width or height, its weights that times the stride),           */
/* and one scratch row wide enough for either axis.  The output               */
/* picture is the new width and height at the input's channels and            */
/* depth.  The request must be one Resamp_TryCheckResize accepts.             */
/*                                                                            */
/* Arguments:                                                                 */
/*     iInWidth      : Validated source width.                                */
/*     iInHeight     : Validated source height.                               */
/*     iChannels     : Validated source channel count.                        */
/*     iNewWidth     : Validated output width.                                */
/*     iNewHeight    : Validated output height.                               */
/*     iFilter       : Known filter.                                          */
/*     plMiddleCount : Receives intermediate float elements.                  */
/*     piWideMax     : Receives horizontal table stride.                      */
/*     piTallMax     : Receives vertical table stride.                        */
/*     piRawCount    : Receives scratch elements needed by either axis.       */
/*                                                                            */
/* Returns:                                                                   */
/*     void : The four sizes are written; a null slot means none is.  The     */
/*            request must already pass Resamp_TryCheckResize.                */
/*----------------------------------------------------------------------------*/

void RESAMP_ResizeScratchSizes(int iInWidth, int iInHeight, int iChannels,
                               int iNewWidth, int iNewHeight, int iFilter,
                               int64_t *plMiddleCount, int *piWideMax,
                               int *piTallMax, int *piRawCount)
{
    int iTallRaw;

    if (plMiddleCount == 0 || piWideMax == 0 || piTallMax == 0 ||
        piRawCount == 0)
    {   /* A missing result slot: nothing is written. */
        return;
    }

    /* Each axis's stride and scratch width; one row serves both,   */
    /* the axes being built one after the other.                    */
    RESAMP_AxisSizes(iInWidth, iNewWidth, iFilter, piWideMax, piRawCount);
    RESAMP_AxisSizes(iInHeight, iNewHeight, iFilter, piTallMax, &iTallRaw);

    if (iTallRaw > *piRawCount)
    {   /* The vertical axis needs the wider row. */
        *piRawCount = iTallRaw;
    }

    /* The intermediate: the new width by the old height. */
    *plMiddleCount = (int64_t)iNewWidth * (int64_t)iInHeight *
                     (int64_t)iChannels;

    /* The caller receives sizes for its already-validated resize request. */
}

/*----------------------------------------------------------------------------*/
/* Resamp_TryCheckResize:                                                     */
/*                                                                            */
/* Whether a resize can be done at all, before any buffer is sized:           */
/* the source image present and consistent, the alpha mode known, both        */
/* axes buildable, and the intermediate within one array.  Shared by          */
/* the cover and the Into form, so both refuse in the same words.             */
/*                                                                            */
/* Arguments:                                                                 */
/*     imgIn      : The source picture, only read.  A null pointer is         */
/*                  refused.                                                  */
/*     iNewWidth  : Requested output width.                                   */
/*     iNewHeight : Requested output height.                                  */
/*     iFilter    : Requested filter.                                         */
/*     iAlphaMode : Requested alpha mode.                                     */
/*     sReason    : Optional bounded refusal text.                            */
/*                                                                            */
/* Returns:                                                                   */
/*     int : TRUE means the resize can proceed; FALSE reports its refusal.    */
/*----------------------------------------------------------------------------*/

static int Resamp_TryCheckResize(const IMG_strctBuffer *imgIn,
                                 int iNewWidth, int iNewHeight, int iFilter,
                                 int iAlphaMode, char sReason[])
{
    int64_t lMiddleCount;

    /* Clear until a test below refuses. */
    Resamp_SetReason(sReason, IMG_REASON_BYTES, "");

    if (imgIn == 0)
    {   /* A null buffer is a caller mistake rather than bad data; it   */
        /* is refused like any other, one status for the caller to      */
        /* check.                                                       */
        Resamp_SetReason(sReason, IMG_REASON_BYTES, "resample: no image was supplied");
        return(FALSE);
    }

    if (!IMG_TryValidate(imgIn, sReason))
    {   /* Malformed geometry, a channel count outside 1 to 4, or the   */
        /* wrong sample array live for the declared depth. Validate     */
        /* rather than trust, because the two passes index off these    */
        /* fields and a lie in any of them reads out of bounds.         */
        Resamp_PrefixReason(sReason, IMG_REASON_BYTES,
                            "resample: the source image is not usable: ");
        return(FALSE);
    }

    if (iAlphaMode != RESAMP_ALPHA_PREMULTIPLIED &&
        iAlphaMode != RESAMP_ALPHA_STRAIGHT)
    {   /* Zero IS legal here, unlike the filter -- the alpha-mode       */
        /* constants' box in ImageResampler.h says why the two differ.   */
        /* Anything else is a caller mistake worth naming rather than    */
        /* rounding toward a mode.                                       */
        Resamp_SetReason(sReason, IMG_REASON_BYTES,
                         "resample: alpha mode %d is not RESAMP_ALPHA_PREMULTIPLIED or RESAMP_ALPHA_STRAIGHT",
                         iAlphaMode);
        return(FALSE);
    }

    /* THE AXIS CHECK IS THE ONE VALIDATOR FOR SIZES AND FILTERS, so a   */
    /* bad new width, a bad new height and an unknown filter refuse in   */
    /* the same words here as when a caller builds an axis directly.     */
    if (!Resamp_TryCheckAxis(imgIn->IMG_iWidth, iNewWidth, iFilter, sReason))
    {   /* The horizontal axis was refused; its reason names the fault. */
        return(FALSE);
    }

    if (!Resamp_TryCheckAxis(imgIn->IMG_iHeight, iNewHeight, iFilter, sReason))
    {   /* Likewise the vertical axis. */
        return(FALSE);
    }

    /* THE INTERMEDIATE CARRIES ITS OWN OVERFLOW RISK, and it is NOT       */
    /* the one IMG_TryAllocate guards. That check covers the OUTPUT        */
    /* geometry; this array is the NEW width by the OLD height, a          */
    /* product neither buffer ever holds. Upscaling a tall image           */
    /* horizontally is exactly the shape that makes it the largest         */
    /* of the three, so it is checked in int64_t arithmetic before it is   */
    /* narrowed -- a wrapped count would size a small array that the       */
    /* first pass then runs off the end of.                                */
    lMiddleCount = (int64_t)iNewWidth * (int64_t)imgIn->IMG_iHeight *
                   (int64_t)imgIn->IMG_iChannels;

    if (lMiddleCount > (int64_t)INT_MAX)
    {   /* Individually legal sizes whose product does not fit an   */
        /* array index.                                             */
        Resamp_SetReason(sReason, IMG_REASON_BYTES,
                         "resample: the intermediate needs %lld samples, which exceeds the maximum array length",
                         (long long)lMiddleCount);
        return(FALSE);
    }

    /* The resize can go ahead. */
    return(TRUE);
}

/*-----------------------------------------------------------------------------*/
/* RESAMP_TryResizeInto:                                                       */
/*                                                                             */
/* The resize itself, into buffers the caller passes in -- sized by            */
/* RESAMP_ResizeScratchSizes -- so a caller scaling image after image          */
/* makes them once.  Every buffer may be longer than needed -- one             */
/* large array reused for several sizes -- since every pass counts the         */
/* geometry, never an array's length; a shorter one is refused.  The           */
/* output picture's SHAPE must be exactly the new size at the input's          */
/* channels and depth, and a wrong one is refused.  RESAMP_TryResize is        */
/* the allocating form of the same resize.                                     */
/*                                                                             */
/* HOW IT WORKS, IN ONE PARAGRAPH.  A separable filter lets the two            */
/* axes be done one at a time.  The source is resampled HORIZONTALLY           */
/* into a float intermediate of the new width and the OLD height, and          */
/* that intermediate is resampled VERTICALLY into the output.  Both            */
/* passes read a contributor table built once per axis by                      */
/* RESAMP_TryBuildAxisInto, which is why the kernel is evaluated a few         */
/* thousand times in this function and not a few million times in the          */
/* inner loops.                                                                */
/*                                                                             */
/* THE INPUT IS NEVER WRITTEN TO and the output is the caller's own            */
/* picture, never the input, so a caller may keep using the source             */
/* afterwards and may resize the same image repeatedly.                        */
/*                                                                             */
/* WHY THERE IS NO SHORTCUT FOR "SAME SIZE".  Asking for the size the          */
/* image already has runs the full pipeline, and that is correct               */
/* rather than lazy: CUBIC and MITCHELL are BLURRING kernels and are           */
/* meant to blur at scale 1, so returning a copy would silently give           */
/* a caller a different answer from the one the filter names.                  */
/* TRIANGLE and CATMULLROM, whose weights at scale 1 are 1 and 0, come         */
/* back as their input -- but not guaranteed byte for byte: the float          */
/* passes still round, and premultiplied mode clears the color under           */
/* every pixel whose alpha rounds to zero.  CUBIC and MITCHELL do not          */
/* come back as their input at all.                                            */
/*                                                                             */
/* THE RESULT KEEPS THE SOURCE'S DEPTH AND CHANNEL COUNT.  Resizing            */
/* is a geometry operation; narrowing 16 bits to 8 on the way through          */
/* would be a second, invisible decision, and a caller who wants it            */
/* converts the depth itself before calling; the image record offers no        */
/* depth converter.                                                            */
/*                                                                             */
/* Arguments:                                                                  */
/*     imgIn      : The image to scale, only read.  Eight- OR sixteen-bit      */
/*                  samples, 1 to 4 channels.  A null pointer is refused.      */
/*     iNewWidth  : Width of the result in pixels; at least 1.                 */
/*     iNewHeight : Height of the result in pixels; at least 1.                */
/*     iFilter    : One of the RESAMP_FILTER_* constants.  Zero is refused     */
/*                  rather than quietly defaulted.                             */
/*     iAlphaMode : RESAMP_ALPHA_PREMULTIPLIED (0, the default and the right   */
/*                  answer for coverage alpha) or RESAMP_ALPHA_STRAIGHT (1).   */
/*                  Has no effect on an image with no alpha channel, and is    */
/*                  ACCEPTED rather than refused there, so a caller resizing   */
/*                  a mixed set need not vary it per image.  A picture whose   */
/*                  every alpha sample is at full scale gives the straight     */
/*                  result in either mode.                                     */
/*     axisWide   : The caller's record for the horizontal table               */
/*                  (RESAMP_TryBuildAxisInto's sizes).                         */
/*     axisTall   : The caller's record for the vertical table.                */
/*     mbufRaw    : The caller's scratch row, wide enough for both axes.       */
/*     mbufMiddle : The caller's intermediate, at least the sample count       */
/*                  RESAMP_ResizeScratchSizes gives.                           */
/*     imgOut     : The caller's output picture, exactly the new size at the   */
/*                  input's channels and depth, its sample array at least      */
/*                  their count; filled here.                                  */
/*     sReason    : Optional bounded refusal text.                             */
/*                                                                             */
/*     A null record, buffer or output picture is refused.                     */
/*                                                                             */
/* Returns:                                                                    */
/*     int : TRUE fills the output picture. FALSE leaves samples, axes and     */
/*           scratch undefined; caller ownership and extents remain unchanged. */
/*-----------------------------------------------------------------------------*/

int RESAMP_TryResizeInto(const IMG_strctBuffer *imgIn,
                         int iNewWidth, int iNewHeight, int iFilter,
                         int iAlphaMode, RSMPA_strctAxis *axisWide,
                         RSMPA_strctAxis *axisTall, IMG_strctFloats mbufRaw, IMG_strctFloats mbufMiddle,
                         IMG_strctBuffer *imgOut, char sReason[])
{
    float *pRaw;
    int iRawLength;
    float *pMiddle;
    int iMiddleLength;
    int64_t lMiddleCount;
    float fAlphaMax;
    int bPremultiply;
    int bOpaque;
    int iAlphaChannel;
    int iChannels;
    int iSampleCount;
    int i;

    /* The memory buffers unpacked into the pointer and length the body uses. */
    pRaw = mbufRaw.IMGFL_pData;
    iRawLength = mbufRaw.IMGFL_iCount;
    pMiddle = mbufMiddle.IMGFL_pData;
    iMiddleLength = mbufMiddle.IMGFL_iCount;

    /* Clear until a test below refuses. */
    Resamp_SetReason(sReason, IMG_REASON_BYTES, "");

    if (axisWide == 0 || axisTall == 0 || pRaw == 0 ||
        pMiddle == 0 || imgOut == 0)
    {   /* A missing buffer argument, not bad data: refused.  The text    */
        /* names the arrays as arrRaw and arrMiddle: refusal words kept   */
        /* unchanged for any caller that matches them.                    */
        Resamp_SetReason(sReason, IMG_REASON_BYTES,
                         "resample: axisWide, axisTall, arrRaw, arrMiddle and imgOut must all be given");
        return(FALSE);
    }

    if (!Resamp_TryCheckResize(imgIn, iNewWidth, iNewHeight, iFilter,
                               iAlphaMode, sReason))
    {   /* No image, a bad one, a bad size, filter or mode, or an   */
        /* intermediate past an array.                              */
        return(FALSE);
    }

    /* The intermediate's size, which the check kept within an int. */
    lMiddleCount = (int64_t)iNewWidth * (int64_t)imgIn->IMG_iHeight *
                   (int64_t)imgIn->IMG_iChannels;

    if ((int64_t)iMiddleLength < lMiddleCount)
    {   /* The caller's intermediate is too short. */
        Resamp_SetReason(sReason, IMG_REASON_BYTES,
                         "resample: the intermediate needs %lld samples; the buffer given holds %d",
                         (long long)lMiddleCount, iMiddleLength);
        return(FALSE);
    }

    if (!IMG_TryValidate(imgOut, sReason) ||
        imgOut->IMG_iWidth != iNewWidth || imgOut->IMG_iHeight != iNewHeight ||
        imgOut->IMG_iChannels != imgIn->IMG_iChannels ||
        imgOut->IMG_iBitsPerSample != imgIn->IMG_iBitsPerSample)
    {   /* The output picture is not exactly the result's shape: its    */
        /* width, height, channels and depth must all match, whatever   */
        /* its sample array's length.                                   */
        Resamp_SetReason(sReason, IMG_REASON_BYTES,
                         "resample: the output picture must be %dx%d with %d channels at %d bits",
                         iNewWidth, iNewHeight, imgIn->IMG_iChannels,
                         imgIn->IMG_iBitsPerSample);
        return(FALSE);
    }

    /* The two tables, built into the caller's records; a record or   */
    /* the scratch row too short is refused with its sizes.           */
    if (!RESAMP_TryBuildAxisInto(imgIn->IMG_iWidth, iNewWidth, iFilter,
                                 axisWide, IMG_Floats(pRaw, iRawLength), sReason))
    {   /* The horizontal table could not be built in the buffers given. */
        return(FALSE);
    }

    if (!RESAMP_TryBuildAxisInto(imgIn->IMG_iHeight, iNewHeight, iFilter,
                                 axisTall, IMG_Floats(pRaw, iRawLength), sReason))
    {   /* Likewise the vertical table. */
        return(FALSE);
    }

    /* The output keeps it, so it serves the whole function. */
    iChannels = imgIn->IMG_iChannels;

    /* WHICH CHANNEL IS ALPHA, OR -1 WHEN THERE IS NONE.  Exactly two   */
    /* of the four layouts carry one and in both it is LAST:            */
    /* GRAY_ALPHA is luminance then alpha, RGBA is red green blue       */
    /* then alpha.  Deriving it rather than branching on the channel    */
    /* count keeps the two cases identical in the passes below --       */
    /* premultiplying a grayscale image's one color channel is the      */
    /* same operation as premultiplying three.                          */
    if (iChannels == IMG_CHANNELS_GRAY_ALPHA ||
        iChannels == IMG_CHANNELS_RGBA)
    {   /* The last channel is coverage. */
        iAlphaChannel = iChannels - 1;
    }
    else
    {   /* One or three channels: no alpha, so the mode cannot   */
        /* matter and the passes take the plain path.            */
        iAlphaChannel = -1;
    }

    /* Premultiply only when there is something to premultiply BY.   */
    /* An image with no alpha takes the straight path whatever the   */
    /* caller asked for, which is why the mode is accepted rather    */
    /* than refused on a 1- or 3-channel image.                      */
    bPremultiply = (iAlphaMode == RESAMP_ALPHA_PREMULTIPLIED) && (iAlphaChannel >= 0);

    /* Full scale for this depth, which is what the premultiply   */
    /* divides by and the un-premultiply multiplies back.         */
    if (imgIn->IMG_iBitsPerSample == IMG_BITS_8)
    {   /* Eight-bit samples run 0 to 255. */
        fAlphaMax = 255.0f;
    }
    else
    {   /* Sixteen-bit samples run 0 to 65535. */
        fAlphaMax = 65535.0f;
    }

    /* A WHOLLY OPAQUE PICTURE TAKES THE STRAIGHT PATH, so the two modes   */
    /* agree on it exactly.  Premultiplying by full coverage leaves        */
    /* every color weight as it was; what still differs is the vertical    */
    /* pass's recovery, which multiplies the color by full scale over      */
    /* the resampled alpha -- and that alpha, a sum of float weights       */
    /* times full scale, is full scale only to within rounding, so the     */
    /* product can carry a color across a rounding step and the two        */
    /* modes part by one.  When every alpha sample is at full scale the    */
    /* premultiplied result IS the straight one, so the straight path      */
    /* gives it exactly and skips the premultiply's work as well.  The     */
    /* test reads the alpha samples once and stops at the first that is    */
    /* short of full; a picture with any such sample keeps the             */
    /* premultiplied path, where coverage really does weight the color.    */
    /* The sample count fits an int: IMG_TryValidate held the array to     */
    /* it.                                                                 */
    if (bPremultiply)
    {   /* Premultiplied was asked for on a picture with alpha. */
        bOpaque = TRUE;
        iSampleCount = (int)((int64_t)imgIn->IMG_iWidth * (int64_t)imgIn->IMG_iHeight *
                             (int64_t)iChannels);

        if (imgIn->IMG_iBitsPerSample == IMG_BITS_8)
        {   /* Eight-bit: full coverage is 255. */
            for (i = iAlphaChannel; i < iSampleCount && bOpaque; i = i + iChannels)
            {   /* One pixel's alpha sample per iteration. */
                if (imgIn->IMG_pSamples8[i] != 255)
                {   /* Short of full: coverage matters for this picture. */
                    bOpaque = FALSE;
                }
            }
        }
        else
        {   /* Sixteen-bit: full coverage is 65535. */
            for (i = iAlphaChannel; i < iSampleCount && bOpaque; i = i + iChannels)
            {   /* One pixel's alpha sample per iteration. */
                if (imgIn->IMG_pSamples16[i] != 65535)
                {   /* Short of full: coverage matters for this picture. */
                    bOpaque = FALSE;
                }
            }
        }

        if (bOpaque)
        {   /* Every pixel fully covered: the straight path's result. */
            bPremultiply = FALSE;
        }
    }

    /* THE DEPTH IS DECIDED ONCE, HERE AND AT THE VERTICAL PASS, and          */
    /* never inside a loop.  Branching per sample would cost a test           */
    /* on the hottest line in the file to save two function bodies, one per   */
    /* array type, so the test stays out here, outside the sample loops.      */
    /* THE COLOR WEIGHTS GO IN THE CALLER's SCRATCH ROW, which both axis      */
    /* builds above are finished with: it is at least the wider axis's raw    */
    /* count, and the horizontal table's stride never exceeds its own, so     */
    /* the pass allocates nothing and cannot fail.                            */
    if (imgIn->IMG_iBitsPerSample == IMG_BITS_8)
    {   /* Eight-bit source. */
        Resamp_PassHorizontal8(imgIn->IMG_pSamples8,
                               imgIn->IMG_iWidth, imgIn->IMG_iHeight, iChannels, axisWide, bPremultiply,
                               iAlphaChannel, fAlphaMax, pRaw, pMiddle);
    }
    else
    {   /* Sixteen-bit source.  IMG_TryValidate has already confirmed   */
        /* the matching array is the live one, so no null check is      */
        /* needed on either branch.                                     */
        Resamp_PassHorizontal16(imgIn->IMG_pSamples16,
                                imgIn->IMG_iWidth, imgIn->IMG_iHeight, iChannels, axisWide, bPremultiply,
                                iAlphaChannel, fAlphaMax, pRaw, pMiddle);
    }

    /* THE OUTPUT KEEPS THE SOURCE'S DEPTH, which the shape check on   */
    /* the caller's picture required: resizing is a geometry           */
    /* operation and has no business narrowing or widening a sample.   */
    if (imgIn->IMG_iBitsPerSample == IMG_BITS_8)
    {   /* Eight-bit output, clamped to 0..255; the pass cannot fail -- the   */
        /* checks above cover its every index and it allocates nothing.       */
        Resamp_PassVertical8(pMiddle, iNewWidth, imgIn->IMG_iHeight,
                             iChannels, axisTall, bPremultiply, iAlphaChannel, fAlphaMax, imgOut->IMG_pSamples8);
    }
    else
    {   /* Sixteen-bit output, clamped to 0..65535; likewise cannot fail. */
        Resamp_PassVertical16(pMiddle, iNewWidth, imgIn->IMG_iHeight,
                              iChannels, axisTall, bPremultiply, iAlphaChannel, fAlphaMax, imgOut->IMG_pSamples16);
    }

    /* The caller's picture, filled to exactly the requested geometry,   */
    /* with the same channel count and depth as the source.              */
    return(TRUE);
}

/*------------------------------------------------------------------------------*/
/* Resamp_PassHorizontal8:                                                      */
/*                                                                              */
/* The first pass over an EIGHT-BIT source: resamples every row                 */
/* across, writing the weighted sums into the float intermediate                */
/* without sample quantisation.                                                 */
/*                                                                              */
/* THE SUMS ARE LEFT AS FLOATS ON PURPOSE.  Rounding here and again             */
/* in the second pass would throw away up to half a count twice, and on a       */
/* gradient that can show as banding.  One rounding to an integer, at the       */
/* very end, is the whole reason the intermediate is not a byte array.          */
/*                                                                              */
/* THE ROW COUNT DOES NOT CHANGE in this pass -- only the width does            */
/* -- so the intermediate is iOutWidth by iSrcHeight.                           */
/*                                                                              */
/* ITS SIXTEEN-BIT TWIN IS THE NEXT FUNCTION, with uint16_t                     */
/* source samples in place of uint8_t samples.                                  */
/* Keeping them apart rather than testing the depth inside the innermost        */
/* loop is a deliberate trade, argued at the call site.                         */
/*                                                                              */
/* PREMULTIPLICATION HAPPENS HERE, ON THE WAY IN, AND IS UNDONE ONLY            */
/* AT THE FINAL WRITE.  The intermediate therefore carries color                */
/* already multiplied by coverage and alpha as itself, the form in              */
/* which a weighted sum of either is meaningful -- so the vertical              */
/* pass's sums are plain weighted sums, and alpha enters it only at             */
/* the end, where it divides the coverage back out.                             */
/*                                                                              */
/* THE MODE IS NOT TESTED PER SAMPLE.  The coverage factor depends on           */
/* the contributing PIXEL, not on the channel, so it is folded into a           */
/* copy of the weights once per output pixel and the inner loop stays           */
/* a clean dot product.  Alpha itself uses the unfolded weights,                */
/* because coverage is not scaled by coverage.                                  */
/*                                                                              */
/* NO ARGUMENT TEST: its one caller, RESAMP_TryResizeInto, has checked the      */
/* image, the sizes, the intermediate's length and built and checked the axis   */
/* before calling, so every index below is inside the buffers given.            */
/*                                                                              */
/* Arguments:                                                                   */
/*     arrSrc         : The source samples, row-major, channel-                 */
/*                      interleaved.                                            */
/*     iSrcWidth      : Source pixels across.                                   */
/*     iSrcHeight     : Source rows, and the intermediate's too.                */
/*     iChannels      : Samples per pixel, 1 to 4.                              */
/*     axisIn         : The horizontal contributor table.                       */
/*     bPremultiply   : TRUE to fold coverage into color.  Already              */
/*                      FALSE when the image has no alpha channel.              */
/*     iAlphaChannel  : Index of the alpha channel, or -1.                      */
/*     fAlphaMax      : Full scale for this depth, 255 or 65535.                */
/*     arrColorWeight : The caller's scratch row, at least the table's          */
/*                      stride (RSMPA_iMaxCount) long: one pixel's color        */
/*                      weights, coverage folded in, rewritten per pixel.       */
/*     arrDstIo       : Receives iOutWidth * iSrcHeight * iChannels             */
/*                      floats; every element is written.                       */
/*                                                                              */
/* Returns:                                                                     */
/*     void : every destination sample of arrDstIo is written; nothing is       */
/*            allocated, so nothing can fail.                                   */
/*------------------------------------------------------------------------------*/

static void Resamp_PassHorizontal8(const uint8_t arrSrc[], int iSrcWidth,
                                   int iSrcHeight, int iChannels, const RSMPA_strctAxis *axisIn, int bPremultiply,
                                   int iAlphaChannel, float fAlphaMax, float arrColorWeight[], float arrDstIo[])
{
    float *pfColorWeight;
    float fSum;
    int iOutWidth;
    int iSrcRow;
    int iDstRow;
    int iWeightBase;
    int iFirst;
    int iCount;
    int y;
    int x;
    int c;
    int i;

    /* The new width, and the color weights for one pixel kept in the   */
    /* caller's scratch row, so the pass allocates nothing.             */
    iOutWidth = axisIn->RSMPA_iOutSize;
    pfColorWeight = arrColorWeight;

    for (y = 0; y < iSrcHeight; y++)
    {   /* One source row per iteration; the table is the same for      */
        /* every one of them, which is the point of a separable pass.   */
        iSrcRow = y * iSrcWidth * iChannels;
        iDstRow = y * iOutWidth * iChannels;

        for (x = 0; x < iOutWidth; x++)
        {   /* One output pixel of this row per iteration: its run   */
            /* from the table.                                       */
            iFirst      = axisIn->RSMPA_piFirst[x];
            iCount      = axisIn->RSMPA_piCount[x];
            iWeightBase = x * axisIn->RSMPA_iMaxCount;

            if (bPremultiply)
            {   /* Fold each contributor's coverage into its weight,   */
                /* once, for every color channel to share.             */
                for (i = 0; i < iCount; i++)
                {   /* One contributor per iteration. */
                    pfColorWeight[i] =
                    axisIn->RSMPA_pfWeights[iWeightBase + i] *
                    ((float)arrSrc[iSrcRow +
                        ((iFirst + i) * iChannels) +
                        iAlphaChannel] / fAlphaMax);
                }
            }
            else
            {   /* Straight: color weights are the plain weights. */
                for (i = 0; i < iCount; i++)
                {   /* One contributor per iteration. */
                    pfColorWeight[i] =
                    axisIn->RSMPA_pfWeights[iWeightBase + i];
                }
            }

            for (c = 0; c < iChannels; c++)
            {   /* One channel per iteration, its sum starting clear. */
                fSum = 0.0f;

                if (c == iAlphaChannel)
                {   /* Coverage itself, summed with the plain weights   */
                    /* -- scaling coverage by coverage would square     */
                    /* it.  Unreachable when iAlphaChannel is -1.       */
                    for (i = 0; i < iCount; i++)
                    {   /* One contributing input pixel. */
                        fSum = fSum +
                        (axisIn->RSMPA_pfWeights[iWeightBase + i] *
                            (float)arrSrc[iSrcRow +
                            ((iFirst + i) * iChannels) +
                            c]);
                    }
                }
                else
                {   /* A color channel.  In straight mode the folded   */
                    /* factor is simply one.                           */
                    for (i = 0; i < iCount; i++)
                    {   /* One contributing input pixel. */
                        fSum = fSum +
                        (pfColorWeight[i] *
                            (float)arrSrc[iSrcRow +
                            ((iFirst + i) * iChannels) +
                            c]);
                    }
                }

                /* Stored without sample quantisation; float arithmetic still rounds. */
                arrDstIo[iDstRow + (x * iChannels) + c] = fSum;
            }
        }
    }
}

/*-------------------------------------------------------------------------------*/
/* Resamp_PassHorizontal16:                                                      */
/*                                                                               */
/* The first pass over a SIXTEEN-BIT source.  Line for line the                  */
/* previous function with a uint16_t array in place of a uint8_t one.            */
/*                                                                               */
/* THE FLOAT INTERMEDIATE IS WIDE ENOUGH AND THAT IS NOT LUCK.  A                */
/* single-precision mantissa holds every integer to 16 777 216 exactly, so a     */
/* 65 535 sample is exact, and each addition into a weighted sum rounds at       */
/* about a 256th of a count -- the sum cannot exceed the largest sample by       */
/* more than the negative lobes overshoot.  Those roundings accumulate over a    */
/* run's terms, so a long sum's error is several of them, not one; for the       */
/* short runs of an upscale it stays far below a count, and no bound is worked   */
/* out here for a wide downscale.  That is why the same intermediate serves      */
/* both depths.                                                                  */
/*                                                                               */
/* NO ARGUMENT TEST, as the previous function: its one caller,                   */
/* RESAMP_TryResizeInto, has checked the image, the sizes, the intermediate's    */
/* length and built and checked the axis before calling, so every index below    */
/* is inside the buffers given.                                                  */
/*                                                                               */
/* Arguments:                                                                    */
/*     arrSrc         : The source samples, row-major, channel-                  */
/*                      interleaved.                                             */
/*     iSrcWidth      : Source pixels across.                                    */
/*     iSrcHeight     : Source rows, and the intermediate's too.                 */
/*     iChannels      : Samples per pixel, 1 to 4.                               */
/*     axisIn         : The horizontal contributor table.                        */
/*     bPremultiply   : TRUE to fold coverage into color.                        */
/*     iAlphaChannel  : Index of the alpha channel, or -1.                       */
/*     fAlphaMax      : Full scale for this depth, 65535 here.                   */
/*     arrColorWeight : The caller's scratch row, at least the table's           */
/*                      stride long, as for the 8-bit pass.                      */
/*     arrDstIo       : Receives iOutWidth * iSrcHeight * iChannels              */
/*                      floats; every element is written.                        */
/*                                                                               */
/* Returns:                                                                      */
/*     void : every destination sample of arrDstIo is written; nothing is        */
/*            allocated, so nothing can fail.                                    */
/*-------------------------------------------------------------------------------*/

static void Resamp_PassHorizontal16(const uint16_t arrSrc[], int iSrcWidth,
                                    int iSrcHeight, int iChannels, const RSMPA_strctAxis *axisIn, int bPremultiply,
                                    int iAlphaChannel, float fAlphaMax, float arrColorWeight[], float arrDstIo[])
{
    float *pfColorWeight;
    float fSum;
    int iOutWidth;
    int iSrcRow;
    int iDstRow;
    int iWeightBase;
    int iFirst;
    int iCount;
    int y;
    int x;
    int c;
    int i;

    /* The new width, and the color weights for one pixel kept in the   */
    /* caller's scratch row, as in the 8-bit pass.                      */
    iOutWidth = axisIn->RSMPA_iOutSize;
    pfColorWeight = arrColorWeight;

    for (y = 0; y < iSrcHeight; y++)
    {   /* One source row per iteration; the table is the same for      */
        /* every one of them, which is the point of a separable pass.   */
        iSrcRow = y * iSrcWidth * iChannels;
        iDstRow = y * iOutWidth * iChannels;

        for (x = 0; x < iOutWidth; x++)
        {   /* One output pixel of this row per iteration: its run   */
            /* from the table.                                       */
            iFirst      = axisIn->RSMPA_piFirst[x];
            iCount      = axisIn->RSMPA_piCount[x];
            iWeightBase = x * axisIn->RSMPA_iMaxCount;

            if (bPremultiply)
            {   /* Fold each contributor's coverage into its weight. */
                for (i = 0; i < iCount; i++)
                {   /* One contributor per iteration. */
                    pfColorWeight[i] =
                    axisIn->RSMPA_pfWeights[iWeightBase + i] *
                    ((float)arrSrc[iSrcRow +
                        ((iFirst + i) * iChannels) +
                        iAlphaChannel] / fAlphaMax);
                }
            }
            else
            {   /* Straight: color weights are the plain weights. */
                for (i = 0; i < iCount; i++)
                {   /* One contributor per iteration. */
                    pfColorWeight[i] =
                    axisIn->RSMPA_pfWeights[iWeightBase + i];
                }
            }

            for (c = 0; c < iChannels; c++)
            {   /* One channel per iteration, its sum starting clear. */
                fSum = 0.0f;

                if (c == iAlphaChannel)
                {   /* Coverage itself, on the plain weights. */
                    for (i = 0; i < iCount; i++)
                    {   /* One contributing input pixel. */
                        fSum = fSum +
                        (axisIn->RSMPA_pfWeights[iWeightBase + i] *
                            (float)arrSrc[iSrcRow +
                            ((iFirst + i) * iChannels) +
                            c]);
                    }
                }
                else
                {   /* A color channel. */
                    for (i = 0; i < iCount; i++)
                    {   /* One contributing input pixel. */
                        fSum = fSum +
                        (pfColorWeight[i] *
                            (float)arrSrc[iSrcRow +
                            ((iFirst + i) * iChannels) +
                            c]);
                    }
                }

                /* Stored without sample quantisation; float arithmetic still rounds. */
                arrDstIo[iDstRow + (x * iChannels) + c] = fSum;
            }
        }
    }
}

/*----------------------------------------------------------------------------*/
/* Resamp_PassVertical8:                                                      */
/*                                                                            */
/* The second pass: resamples every intermediate column down, rounds          */
/* once, and clamps into the output buffer's bytes.                           */
/*                                                                            */
/* THE CLAMP IS LOAD-BEARING, NOT DEFENSIVE.  Catmull-Rom and                 */
/* Mitchell have NEGATIVE outer lobes -- that is what makes them              */
/* sharpen -- so across a hard edge the weighted sum genuinely                */
/* undershoots below zero and overshoots above 255. Unchecked integer         */
/* narrowing without the clamp WRAPS, turning an overshoot of 273 into 17     */
/* and an undershoot of -18 into 238, which reads as speckle rather than      */
/* as a missing bounds check. A direct out-of-range float-to-uint8_t          */
/* conversion in C instead has undefined behavior; the clamp avoids both.     */
/*                                                                            */
/* THE WIDTH DOES NOT CHANGE in this pass -- only the row count does.         */
/*                                                                            */
/* THIS PASS DOES NOT PREMULTIPLY AND DOES NOT NEED TO.  The                  */
/* intermediate already carries color times coverage, and that                */
/* product is the quantity a weighted sum treats correctly -- which is        */
/* the whole reason premultiplication is done on the way IN.  The sums        */
/* here are plain weighted sums, and then the product is UNDONE at the        */
/* final write, which is where this pass reads alpha.                         */
/*                                                                            */
/* THE WHOLE PIXEL IS ACCUMULATED BEFORE ANY OF IT IS WRITTEN, which          */
/* is why there is a small scratch array.  Un-premultiplying a color          */
/* channel needs that pixel's resampled ALPHA, and alpha is the LAST          */
/* channel -- so writing channels as they are computed would need the         */
/* answer before it existed.                                                  */
/*                                                                            */
/* NO ARGUMENT TEST, AND SO NO FAILURE: its one caller, RESAMP_TryResizeInto, */
/* has checked the image, the output picture's shape, the intermediate's      */
/* length and built and checked the axis before calling, so every index       */
/* below is inside the buffers given; with no allocation either, nothing is   */
/* left that could fail, and the pass returns nothing (its pixel scratch is   */
/* on the stack).                                                             */
/*                                                                            */
/* Arguments:                                                                 */
/*     arrSrc         : The float intermediate from the first pass.           */
/*     iWidth         : Pixels across, the same for both.                     */
/*     iSrcHeight     : Rows in the intermediate; passed and not read.        */
/*     iChannels      : Samples per pixel, 1 to 4.                            */
/*     axisIn         : The vertical contributor table.                       */
/*     bPremultiply   : TRUE when the intermediate carries color              */
/*                      times coverage, to be undone here.                    */
/*     iAlphaChannel  : Index of the alpha channel, or -1.                    */
/*     fAlphaMax      : Full scale for this depth, 255 here.                  */
/*     arrDstIo       : Receives iWidth * iOutHeight * iChannels              */
/*                      bytes; every element is written.                      */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the result is arrDstIo, every destination sample written,       */
/*            rounded and clamped exactly once.                               */
/*----------------------------------------------------------------------------*/

static void Resamp_PassVertical8(const float arrSrc[], int iWidth,
                                 int iSrcHeight, int iChannels, const RSMPA_strctAxis *axisIn, int bPremultiply,
                                 int iAlphaChannel, float fAlphaMax, uint8_t arrDstIo[])
{
    volatile int iUnused;
    float arrPixel[IMG_CHANNELS_RGBA];
    float fSum;
    float fAlpha;
    float fRecover;
    int iOutHeight;
    int iRowStride;
    int iWeightBase;
    int iFirst;
    int iCount;
    int y;
    int x;
    int c;
    int i;

    /* iSrcHeight is not needed here -- the table already knows the rows    */
    /* -- but is kept so the four passes take the same arguments; a dummy   */
    /* variable takes it, so the compiler does not warn of an unused one.   */
    iUnused = iSrcHeight;
    iUnused = iUnused;

    /* The new height and a row's samples.  arrPixel, the one pixel's     */
    /* scratch, is four channels: enough for every layout, and the loop   */
    /* below fills it.                                                    */
    iOutHeight = axisIn->RSMPA_iOutSize;
    iRowStride = iWidth * iChannels;

    for (y = 0; y < iOutHeight; y++)
    {   /* One output row per iteration.  The contributor run is a    */
        /* property of the ROW here, so it is read once outside the   */
        /* column loop rather than per pixel.                         */
        iFirst      = axisIn->RSMPA_piFirst[y];
        iCount      = axisIn->RSMPA_piCount[y];
        iWeightBase = y * axisIn->RSMPA_iMaxCount;

        for (x = 0; x < iWidth; x++)
        {   /* One column per iteration. */
            for (c = 0; c < iChannels; c++)
            {   /* One channel per iteration, into the scratch, its   */
                /* sum starting clear.                                */
                fSum = 0.0f;

                for (i = 0; i < iCount; i++)
                {   /* One contributing intermediate row per   */
                    /* iteration.                              */
                    fSum = fSum +
                    (axisIn->RSMPA_pfWeights[iWeightBase + i] *
                        arrSrc[((iFirst + i) * iRowStride) +
                        (x * iChannels) + c]);
                }

                /* This channel's weighted sum, not yet sample-quantised. */
                arrPixel[c] = fSum;
            }

            if (bPremultiply)
            {   /* Undo the coverage factor, so what is stored is the   */
                /* color the pixel would be if fully opaque -- which    */
                /* is what an RGBA buffer holds in this library.        */
                fAlpha = arrPixel[iAlphaChannel];

                if (fAlpha >= RESAMP_ALPHA_FLOOR)
                {   /* Enough coverage for the division to mean   */
                    /* something and to be numerically safe.      */
                    fRecover = fAlphaMax / fAlpha;

                    for (c = 0; c < iChannels; c++)
                    {   /* Color only; coverage keeps its own value. */
                        if (c != iAlphaChannel)
                        {   /* Recover the unpremultiplied color. */
                            arrPixel[c] = arrPixel[c] * fRecover;
                        }
                    }
                }
                else
                {   /* The stored alpha will round to zero, so the         */
                    /* pixel is invisible and its color is not             */
                    /* recoverable -- nor does it matter. Zero is          */
                    /* the same answer the GIF codec's round trip gives.   */
                    for (c = 0; c < iChannels; c++)
                    {   /* Color only. */
                        if (c != iAlphaChannel)
                        {   /* Nothing to recover. */
                            arrPixel[c] = 0.0f;
                        }
                    }
                }
            }

            for (c = 0; c < iChannels; c++)
            {   /* One channel per iteration, rounded and clamped. */
                arrDstIo[(y * iRowStride) + (x * iChannels) + c] =
                Resamp_ClampToByte(arrPixel[c]);
            }
        }
    }
}

/*-------------------------------------------------------------------------------*/
/* Resamp_PassVertical16:                                                        */
/*                                                                               */
/* The second pass writing SIXTEEN-BIT samples.  Line for line the               */
/* previous function with a uint16_t destination and the wider clamp.            */
/*                                                                               */
/* THE RINGING SCALES WITH THE RANGE, though the numbers look very different.    */
/* Catmull-Rom across a black-to-white step overshoots by the same FRACTION      */
/* whatever the range (in exact arithmetic; float rounding can differ between    */
/* the depths): the 8-bit edge that reaches 272.93 out of 255 becomes a 16-bit   */
/* edge reaching about 70 143 out of 65 535.  So the clamp is exactly as         */
/* load-bearing here, and an unchecked narrowing can wrap just as badly --       */
/* 70 143 narrowed to a uint16_t is 4 607, a near-black speckle on the BRIGHT    */
/* side of an edge.                                                              */
/*                                                                               */
/* NO ARGUMENT TEST, AND SO NO FAILURE, as the previous function: the caller's   */
/* checks cover every index, and nothing here allocates.                         */
/*                                                                               */
/* Arguments:                                                                    */
/*     arrSrc         : The float intermediate from the first pass.              */
/*     iWidth         : Pixels across, the same for both.                        */
/*     iSrcHeight     : Rows in the intermediate; passed and not read.           */
/*     iChannels      : Samples per pixel, 1 to 4.                               */
/*     axisIn         : The vertical contributor table.                          */
/*     bPremultiply   : TRUE when the intermediate carries color                 */
/*                      times coverage, to be undone here.                       */
/*     iAlphaChannel  : Index of the alpha channel, or -1.                       */
/*     fAlphaMax      : Full scale for this depth, 65535 here.                   */
/*     arrDstIo       : Receives iWidth * iOutHeight * iChannels                 */
/*                      uint16_t samples; every element is written.              */
/*                                                                               */
/* Returns:                                                                      */
/*     void : the result is arrDstIo, every destination sample written,          */
/*            rounded and clamped exactly once.                                  */
/*-------------------------------------------------------------------------------*/

static void Resamp_PassVertical16(const float arrSrc[], int iWidth,
                                  int iSrcHeight, int iChannels, const RSMPA_strctAxis *axisIn, int bPremultiply,
                                  int iAlphaChannel, float fAlphaMax, uint16_t arrDstIo[])
{
    volatile int iUnused;
    float arrPixel[IMG_CHANNELS_RGBA];
    float fSum;
    float fAlpha;
    float fRecover;
    int iOutHeight;
    int iRowStride;
    int iWeightBase;
    int iFirst;
    int iCount;
    int y;
    int x;
    int c;
    int i;

    /* iSrcHeight is not needed here -- the table already knows the rows    */
    /* -- but is kept so the four passes take the same arguments; a dummy   */
    /* variable takes it, so the compiler does not warn of an unused one.   */
    iUnused = iSrcHeight;
    iUnused = iUnused;

    /* The new height and a row's samples.  arrPixel, the one pixel's     */
    /* scratch, is four channels: enough for every layout, and the loop   */
    /* below fills it.                                                    */
    iOutHeight = axisIn->RSMPA_iOutSize;
    iRowStride = iWidth * iChannels;

    for (y = 0; y < iOutHeight; y++)
    {   /* One output row per iteration.  The contributor run is a    */
        /* property of the ROW here, so it is read once outside the   */
        /* column loop rather than per pixel.                         */
        iFirst      = axisIn->RSMPA_piFirst[y];
        iCount      = axisIn->RSMPA_piCount[y];
        iWeightBase = y * axisIn->RSMPA_iMaxCount;

        for (x = 0; x < iWidth; x++)
        {   /* One column per iteration. */
            for (c = 0; c < iChannels; c++)
            {   /* One channel per iteration, into the scratch, its   */
                /* sum starting clear.                                */
                fSum = 0.0f;

                for (i = 0; i < iCount; i++)
                {   /* One contributing intermediate row per   */
                    /* iteration.                              */
                    fSum = fSum +
                    (axisIn->RSMPA_pfWeights[iWeightBase + i] *
                        arrSrc[((iFirst + i) * iRowStride) +
                        (x * iChannels) + c]);
                }

                /* This channel's weighted sum, not yet sample-quantised. */
                arrPixel[c] = fSum;
            }

            if (bPremultiply)
            {   /* Undo the coverage factor.  The floor is in SAMPLE    */
                /* units and is the same 0.5 at either depth, because   */
                /* both clamps round by adding a half.                  */
                fAlpha = arrPixel[iAlphaChannel];

                if (fAlpha >= RESAMP_ALPHA_FLOOR)
                {   /* Enough coverage for the division to be safe. */
                    fRecover = fAlphaMax / fAlpha;

                    for (c = 0; c < iChannels; c++)
                    {   /* Color only; coverage keeps its own value. */
                        if (c != iAlphaChannel)
                        {   /* Recover the unpremultiplied color. */
                            arrPixel[c] = arrPixel[c] * fRecover;
                        }
                    }
                }
                else
                {   /* Invisible pixel; nothing to recover. */
                    for (c = 0; c < iChannels; c++)
                    {   /* Color only. */
                        if (c != iAlphaChannel)
                        {   /* Zero, as the GIF codec's round trip gives. */
                            arrPixel[c] = 0.0f;
                        }
                    }
                }
            }

            for (c = 0; c < iChannels; c++)
            {   /* One channel per iteration, rounded and clamped. */
                arrDstIo[(y * iRowStride) + (x * iChannels) + c] =
                Resamp_ClampToUshort(arrPixel[c]);
            }
        }
    }
}

/*-----------------------------------------------------------------------------*/
/* Resamp_ClampToByte:                                                         */
/*                                                                             */
/* Rounds one accumulated sample to nearest (a half added in a double, then    */
/* truncated) and brings it inside the eight-bit range.  This is the ONLY      */
/* place in the pipeline where a value is rounded to an integer, which spares  */
/* a two-pass resize the half count per pass an integer intermediate would     */
/* cost.  It does not make the two passes equal to one: the float sums before  */
/* it still round in their low bits.                                           */
/*                                                                             */
/* THE ORDER MATTERS: the range tests come FIRST and the rounding              */
/* only runs on a value already known to be inside.  Adding 0.5 to a           */
/* large overshoot and then casting would be a second chance to go             */
/* wrong, and testing afterwards would mean reasoning about what the           */
/* cast did to a value that could not be represented.                          */
/*                                                                             */
/* Arguments:                                                                  */
/*     fValue  : The weighted sum, which may legitimately fall                 */
/*               outside 0 to 255 wherever a sharpening kernel rings.          */
/*                                                                             */
/* Returns:                                                                    */
/*     uint8_t : Sample rounded to nearest and clamped to its full range.      */
/*-----------------------------------------------------------------------------*/

static uint8_t Resamp_ClampToByte(float fValue)
{
    if (fValue <= 0.0f)
    {   /* At or below black, which a negative lobe reaches on the   */
        /* dark side of a hard edge.                                 */
        return(0);
    }

    if (fValue >= 255.0f)
    {   /* At or above white, the same overshoot on the light side. */
        return(255);
    }

    /* Strictly inside, so adding a half and truncating rounds to    */
    /* nearest and cannot leave the byte range.  The half is added   */
    /* in a double, where the sum is exact: in a float the largest   */
    /* value below 0.5 plus 0.5 rounds up to exactly 1, so a pixel   */
    /* the vertical pass found below RESAMP_ALPHA_FLOOR, its color   */
    /* cleared, would still store an alpha of 1.                     */
    return((uint8_t)(int)((double)fValue + 0.5));
}

/*----------------------------------------------------------------------------*/
/* Resamp_ClampToUshort:                                                      */
/*                                                                            */
/* The same rounding and clamping against the sixteen-bit ceiling.            */
/*                                                                            */
/* WHY THIS IS A SECOND FUNCTION RATHER THAN ONE TAKING A MAXIMUM.            */
/* A shared helper would have to return an int for the caller to cast         */
/* anyway, which puts an unchecked narrowing back at every call site          */
/* -- exactly the thing the clamp exists to make impossible.  Two             */
/* functions each returning their own type keep the narrowing inside          */
/* the only code that has proved the value is in range.                       */
/*                                                                            */
/* Arguments:                                                                 */
/*     fValue    : The weighted sum, which may legitimately fall              */
/*                 outside 0 to 65535 wherever a kernel rings.                */
/*                                                                            */
/* Returns:                                                                   */
/*     uint16_t : Sample rounded to nearest and clamped to its full range.    */
/*----------------------------------------------------------------------------*/

static uint16_t Resamp_ClampToUshort(float fValue)
{
    if (fValue <= 0.0f)
    {   /* At or below black. */
        return(0);
    }

    if (fValue >= 65535.0f)
    {   /* At or above white. */
        return(65535);
    }

    /* Strictly inside.  The half is added in a double, where the sum    */
    /* of any float in range and a half is exact, so the addition adds   */
    /* no error to the rounding to nearest, though it cannot take back   */
    /* what the sums before it rounded -- in a float the largest value   */
    /* below 0.5 plus 0.5 rounds up to exactly 1, as the byte clamp's    */
    /* comment says.                                                     */
    return((uint16_t)(int)((double)fValue + 0.5));
}

/*-----------------------------------------------------------------------------*/
/* RSMPA_Init:                                                                 */
/*                                                                             */
/* Sets a table record to empty: every pointer null, every extent zero and     */
/* every owner flag FALSE, so a release of it frees nothing.  RESAMP_TryResize */
/* readies its two stack records with it, RESAMP_TryBuildAxis its new one,     */
/* and RSMPA_Release clears a record with it after freeing its vectors.  It    */
/* frees nothing itself, so a record still owning vectors is released first,   */
/* or they leak.                                                               */
/*                                                                             */
/* Arguments:                                                                  */
/*     axis : The record to clear.  A null pointer is ignored.                 */
/*                                                                             */
/* Returns:                                                                    */
/*     void : the record is empty; nothing is allocated or freed.              */
/*-----------------------------------------------------------------------------*/

void RSMPA_Init(RSMPA_strctAxis *axis)
{
    if (axis == NULL)
    {   /* No record: nothing to clear. */
        return;
    }

    /* Every field zero: null vectors, zero extents, no owner flag set, so   */
    /* the record is safe to release even before anything is bound to it.    */
    memset(axis, 0, sizeof(*axis));
}

/*----------------------------------------------------------------------------*/
/* RSMPA_Release:                                                             */
/*                                                                            */
/* Frees whichever of a table's three vectors its owner flags mark as its     */
/* own, clears the record, and frees the record itself when RSMPA_bOwnsRecord */
/* says it was allocated (RESAMP_TryBuildAxis's).  A vector the caller lent,  */
/* its flag FALSE, is left alone.  The caller's slot is set to NULL first, so */
/* releasing the same slot twice is safe.                                     */
/*                                                                            */
/* Arguments:                                                                 */
/*     ppAxisIo : The slot holding the table.  A null pointer, or a slot      */
/*                already NULL, is ignored.                                   */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the slot is NULL and every vector the table owned is freed.     */
/*----------------------------------------------------------------------------*/

void RSMPA_Release(RSMPA_strctAxis **ppAxisIo)
{
    RSMPA_strctAxis *axis;
    int bOwnsRecord;

    if (ppAxisIo == NULL || *ppAxisIo == NULL)
    {   /* No slot, or nothing in it -- never filled, or released already. */
        return;
    }

    /* The slot cleared first, so a second release of it does nothing; the   */
    /* record's own flag kept, since the clear below wipes it.               */
    axis = *ppAxisIo;
    *ppAxisIo = NULL;
    bOwnsRecord = axis->RSMPA_bOwnsRecord;

    if (axis->RSMPA_bOwnsFirst)
    {   /* The start array is the table's own. */
        free(axis->RSMPA_piFirst);
    }

    if (axis->RSMPA_bOwnsCount)
    {   /* The count array is the table's own. */
        free(axis->RSMPA_piCount);
    }

    if (axis->RSMPA_bOwnsWeights)
    {   /* The weight array is the table's own. */
        free(axis->RSMPA_pfWeights);
    }

    /* The record cleared to empty, so a caller's own record can be bound   */
    /* to new vectors and used again.                                       */
    RSMPA_Init(axis);

    if (bOwnsRecord)
    {   /* A record RESAMP_TryBuildAxis allocated: freed too. */
        free(axis);
    }
}

/*-------------------------------------------------------------------------------*/
/* Resamp_Allocate:                                                              */
/*                                                                               */
/* A zero-filled array of iCount elements, the caller's to free.  A negative     */
/* count, a zero element size, or a byte size past SIZE_MAX is refused with      */
/* NULL.  A count of zero still allocates one element, so a successful call      */
/* never returns NULL and NULL always means failure; that element is not part    */
/* of the array.                                                                 */
/*                                                                               */
/* Arguments:                                                                    */
/*     iCount       : Elements wanted, zero or more.                             */
/*     uElementSize : Bytes per element, not zero.                               */
/*                                                                               */
/* Returns:                                                                      */
/*     void * : the zeroed array, or NULL when refused or out of memory.         */
/*-------------------------------------------------------------------------------*/

static void *Resamp_Allocate(int iCount, size_t uElementSize)
{
    size_t uCount;

    /* Tested in elements, before calloc multiplies them into bytes. */
    if (iCount < 0 || uElementSize == 0 ||
        (size_t)iCount > SIZE_MAX / uElementSize)
    {   /* A negative count, a zero size, or a byte size calloc could not   */
        /* be handed: refused.                                              */
        return(NULL);
    }

    /* The count as a size_t; an empty array is given one element, so its   */
    /* pointer is not NULL and NULL keeps meaning failure.                  */
    uCount = (size_t)iCount;

    if (uCount == 0)
    {   /* Zero elements asked for: one allocated, not part of the array. */
        uCount = 1;
    }

    /* Zero-filled; the caller frees it and keeps the element count itself. */
    return(calloc(uCount, uElementSize));
}

/*----------------------------------------------------------------------------*/
/* Resamp_Signed32:                                                           */
/*                                                                            */
/* Turns a 32-bit unsigned result back into the signed int it stands for,     */
/* without an out-of-range conversion (whose result C leaves to the           */
/* implementation).  RESAMP_ClampIndex uses it for iSize - 1, worked          */
/* unsigned.                                                                  */
/*                                                                            */
/* Arguments:                                                                 */
/*     uValue : The low 32 bits of a result worked in unsigned arithmetic.    */
/*                                                                            */
/* Returns:                                                                   */
/*     int : the signed value those bits stand for.                           */
/*----------------------------------------------------------------------------*/

static int Resamp_Signed32(uint32_t uValue)
{
    /* A value an int can hold converts as it is; both casts below stay in   */
    /* range.                                                                */
    if (uValue <= INT32_MAX)
    {   /* Zero or positive: the same value. */
        return((int)uValue);
    }

    /* Above INT32_MAX: the negative value it stands for, worked as -1 minus   */
    /* its distance from UINT32_MAX, which reaches INT32_MIN without           */
    /* overflowing.                                                            */
    return(-1 - (int)(UINT32_MAX - uValue));
}

/*-----------------------------------------------------------------------------*/
/* Resamp_SetReason:                                                           */
/*                                                                             */
/* Writes a refusal, or an empty string, into the caller's reason buffer,      */
/* formatted and cut to fit; every function in this file reports through it    */
/* or through Resamp_PrefixReason.  A null buffer is ignored: the TRUE / FALSE */
/* result still carries the outcome.                                           */
/*                                                                             */
/* Arguments:                                                                  */
/*     sReason         : The caller's reason buffer, or NULL.                  */
/*     iReasonCapacity : Its size in bytes, the terminator included; every     */
/*                       caller passes IMG_REASON_BYTES.                       */
/*     sFormat         : A printf format, then its values.                     */
/*                                                                             */
/* Returns:                                                                    */
/*     void : the text, NUL-terminated and cut to fit, or nothing written.     */
/*-----------------------------------------------------------------------------*/

static void Resamp_SetReason(char sReason[], int iReasonCapacity,
                             const char *sFormat, ...)
{
    va_list args;

    /* No buffer, or no room in it: nothing written. */
    if (sReason == NULL || iReasonCapacity <= 0)
    {   /* Nothing to write into; the caller's result still says it failed. */
        return;
    }

    /* Formatted and cut to the buffer; the last byte is also set to NUL,   */
    /* which a C99 vsnprintf has done already.                              */
    va_start(args, sFormat);
    vsnprintf(sReason, (size_t)iReasonCapacity, sFormat, args);
    va_end(args);
    sReason[iReasonCapacity - 1] = '\0';
}

/*-------------------------------------------------------------------------------*/
/* Resamp_PrefixReason:                                                          */
/*                                                                               */
/* Puts a short context ("resample: the source image is not usable: ") in front  */
/* of the reason a called function wrote, in the same buffer, cutting the end    */
/* of the older text when the two do not fit.  Used where the refusal comes      */
/* from IMG_TryValidate or IMG_TryAllocate.                                      */
/*                                                                               */
/* Arguments:                                                                    */
/*     sReason         : The buffer holding that reason, or NULL.                */
/*     iReasonCapacity : Its size in bytes, the terminator included.             */
/*     sFormat         : The prefix's printf format, then its values; what it    */
/*                       formats to is cut at sPrefix's size, below.             */
/*                                                                               */
/* Returns:                                                                      */
/*     void : the prefix, then as much of the older reason as fits.              */
/*-------------------------------------------------------------------------------*/

static void Resamp_PrefixReason(char sReason[], int iReasonCapacity,
                                const char *sFormat, ...)
{
    char sPrefix[sizeof(int) * CHAR_BIT * 2 + 32];
    size_t uPrefix;
    size_t uDetail;
    size_t uCapacity;
    va_list args;

    /* No buffer, or no room in it: nothing to prefix. */
    if (sReason == NULL || iReasonCapacity <= 0)
    {   /* The caller's FALSE still reports the failure. */
        return;
    }

    /* The prefix formatted into its own buffer -- sized for fixed text and   */
    /* two ints at their longest -- its length taken, and the room for text   */
    /* in sReason worked out.                                                 */
    va_start(args, sFormat);
    vsnprintf(sPrefix, sizeof(sPrefix), sFormat, args);
    va_end(args);
    sPrefix[sizeof(sPrefix) - 1] = '\0';
    uPrefix = strlen(sPrefix);
    uCapacity = (size_t)iReasonCapacity - 1;

    if (uPrefix > uCapacity)
    {   /* A prefix longer than the whole buffer: only its start is kept. */
        uPrefix = uCapacity;
    }

    /* How much of the older reason fits after the prefix. */
    uDetail = strlen(sReason);

    if (uDetail > uCapacity - uPrefix)
    {   /* The older reason is longer than the room left: its end is cut. */
        uDetail = uCapacity - uPrefix;
    }

    /* The older reason moved right by the prefix's length (memmove, as the   */
    /* two ranges overlap), the prefix copied in front, the string ended.     */
    memmove(sReason + uPrefix, sReason, uDetail);
    memcpy(sReason, sPrefix, uPrefix);
    sReason[uPrefix + uDetail] = '\0';
}
