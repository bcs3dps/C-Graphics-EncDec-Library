/*--------------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                               */
/* Copyright (c) 2026 B. C. Services                                              */
/*                                                                                */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for      */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.            */
/*--------------------------------------------------------------------------------*/
/* ImageFrameSet.c -- an animation: several frames and their timing  (FRM_)       */
/*--------------------------------------------------------------------------------*/
/* Only one format in this library is animated -- GIF -- so this type exists      */
/* solely for the GIF codec: GIF_TryDecodeFrames and GIF_TryEncodeFrames, their   */
/* buffer forms, and the public helpers the encoder is built from (the stack,     */
/* delta, check, quantise and one-frame write).  It is defined here with the      */
/* core types rather than alongside the GIF codec, as a type that appears in      */
/* public signatures is part of the public surface.                               */
/*                                                                                */
/* FRAMES ARE PRE-COMPOSITED, AND THAT IS THE IMPORTANT DESIGN DECISION HERE.     */
/*                                                                                */
/* A GIF frame on the wire is not a picture.  It is a PATCH: a sub-rectangle      */
/* of pixels, plus a disposal method saying what is to be done with that          */
/* frame's own area once it has been shown, before the next frame is drawn        */
/* (leave it, restore it to the background color, or restore it to what was       */
/* there before this frame).  A decoder that handed those patches straight to     */
/* the caller would be handing over half a                                        */
/* GIF decoder's work along with them, and every consumer would have to           */
/* reimplement canvas composition -- badly, and differently each time.            */
/*                                                                                */
/* So the decoder resolves all of that and every element of FRM_ppFrames is       */
/* a COMPLETE image of identical dimensions, ready to blit.  This is what stb     */
/* does, and it lets a caller use each frame without doing GIF disposal work.     */
/* This decoder's BACKGROUND method clears its rectangle to zero RGBA;            */
/* PREVIOUS restores saved samples.                                               */
/*                                                                                */
/* The cost is memory: an animation of N frames holds N full images rather        */
/* than N patches.  That is accepted deliberately.  A caller who genuinely        */
/* needs the patch stream is decoding GIF internals, not consuming images,        */
/* and is better served by reading the codec than by a leaky buffer type.         */
/*                                                                                */
/* A caller that does not care about animation never touches this type at         */
/* all: GIF_TryDecode returns frame 0 as a plain IMG_strctBuffer.                 */
/*                                                                                */
/* PORTABILITY: nothing here is Windows-specific, and nothing in this library     */
/* is -- that constraint is the reason it exists.                                 */
/*--------------------------------------------------------------------------------*/

/* Our frame-set and image records and the library's TRUE / FALSE; then       */
/* limits.h for CHAR_BIT (the prefix's size), stdarg.h and stdio.h for the    */
/* bounded reason text, stdlib.h for free, string.h for the prefix's moves.   */
#include "ImageFrameSet.h"
#include "../ImagingDefs.h"
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The prefix needs literal text, a terminator and an int's decimal digits.     */
/* An int's bit count safely bounds its decimal digit count without a guessed   */
/* scratch-buffer size or a variable-length array.                              */
#define FRM_PREFIX_SIZE (sizeof("frame  is invalid: ") + sizeof(int) * CHAR_BIT) // bytes sufficient for the frame-index prefix

/* Private functions -- documentation table. */
static void Frm_SetReason(char sReason[], int iReasonSize,
                           const char *sFormat, ...); // format bounded diagnostic text without allocating

/*----------------------------------------------------------------------------*/
/* FRM_Init:                                                                  */
/*                                                                            */
/* Sets a record up as an empty set that owns nothing, ready for a caller to  */
/* fill in.  It writes the fields only, so a set that still owns something    */
/* must be released first or what it owns is lost.                            */
/*                                                                            */
/* Arguments:                                                                 */
/*     frm : the caller's record, which needs no setup first; a null pointer  */
/*           does nothing.                                                    */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the record is empty and owns no image, array or record.         */
/*----------------------------------------------------------------------------*/
void FRM_Init(FRM_strctFrameSet *frm)
{
    if (frm == 0)
    {   /* There is no record to initialize. */
        return;
    }

    /* Empty pointers and ownership are explicit; the loop count starts at   */
    /* FRM_LOOP_FOREVER for endless play.                                    */
    frm->FRM_ppFrames = 0;
    frm->FRM_piDelaysMs = 0;
    frm->FRM_iFrameCount = 0;
    frm->FRM_iDelayCount = 0;
    frm->FRM_iLoopCount = FRM_LOOP_FOREVER;
    frm->FRM_bOwnsImages = FALSE;
    frm->FRM_bOwnsFrames = FALSE;
    frm->FRM_bOwnsDelays = FALSE;
    frm->FRM_bOwnsRecord = FALSE;
}

/*------------------------------------------------------------------------------*/
/* FRM_TryValidate:                                                             */
/*                                                                              */
/* Checks an animation handed in from outside for the invariants an             */
/* encoder relies on: both arrays present and the same length, at               */
/* least one frame, no null frame, every frame individually valid,              */
/* and every frame the same size and shape as the first.                        */
/*                                                                              */
/* The same-size check is the one that matters most.  GIF's own                 */
/* structure guarantees it after composition, but this type can also            */
/* be built by hand by a caller assembling an animation to encode,              */
/* and a mismatched frame would otherwise surface as a corrupt output           */
/* file rather than as a refusal.  Catching it here turns a puzzling            */
/* bad GIF into a sentence.                                                     */
/*                                                                              */
/* Delays are NOT validated beyond the array length, as a zero delay            */
/* is legal on the wire and GifCodec.c's encoder tests what it can              */
/* write: negative, and not a whole number of its units, are refused            */
/* there.                                                                       */
/*                                                                              */
/* Arguments:                                                                   */
/*     frmIn    : The animation to check.  A null pointer is refused with a     */
/*                reason, so an encoder can answer like any other bad input.    */
/*     sReason  : A buffer of IMG_REASON_BYTES, or null to skip the text;       */
/*                receives "" when the animation is sound, or a short           */
/*                description of the first problem found, naming the            */
/*                offending frame index where there is one.                     */
/*                                                                              */
/* Returns:                                                                     */
/*     int     : TRUE when the structural checks pass; FALSE otherwise.  The    */
/*               GIF-specific delay and color limits are the encoder's own,     */
/*               and neither the arrays' real allocated sizes nor the           */
/*               ownership flags are inspected.                                 */
/*------------------------------------------------------------------------------*/
int FRM_TryValidate(const FRM_strctFrameSet *frmIn, char sReason[])
{
    const IMG_strctBuffer *imgFirst;
    const IMG_strctBuffer *imgThis;
    char sPrefix[FRM_PREFIX_SIZE];
    size_t iPrefixLength;
    size_t iCopyLength;
    size_t iSpace;
    int i;

    /* Clear until a test below finds the first problem. */
    Frm_SetReason(sReason, IMG_REASON_BYTES, "%s", "");

    if (frmIn == 0)
    {   /* No animation at all: reported with a reason, like every problem here. */
        Frm_SetReason(sReason, IMG_REASON_BYTES, "%s", "frame set is null");
        return(FALSE);
    }

    if (frmIn->FRM_ppFrames == 0)
    {   /* The frame array was never built, so there is nothing to encode. */
        Frm_SetReason(sReason, IMG_REASON_BYTES, "%s", "frame set has no frame array");
        return(FALSE);
    }

    if (frmIn->FRM_piDelaysMs == 0)
    {   /* This type carries one delay per frame, so a set without the   */
        /* array cannot say how long any frame stays.  A GIF itself      */
        /* may carry no timing (its Graphic Control Extension is         */
        /* optional); the decoder still fills this array, with zero.     */
        Frm_SetReason(sReason, IMG_REASON_BYTES, "%s", "frame set has no delay array");
        return(FALSE);
    }

    if (frmIn->FRM_iFrameCount < 1)
    {   /* Zero frames would produce a GIF no viewer can display. */
        Frm_SetReason(sReason, IMG_REASON_BYTES, "%s", "frame set holds no frames");
        return(FALSE);
    }

    if (frmIn->FRM_iFrameCount > FRM_MAX_FRAMES)
    {   /* Absurd frame count -- treat as corruption rather than attempting it. */
        Frm_SetReason(sReason, IMG_REASON_BYTES,
                       "frame set holds %d frames, which exceeds the limit of %d",
                       frmIn->FRM_iFrameCount, FRM_MAX_FRAMES);
        return(FALSE);
    }

    if (frmIn->FRM_iDelayCount != frmIn->FRM_iFrameCount)
    {   /* Arrays out of step: some frame would have no delay or a delay would have no frame. */
        Frm_SetReason(sReason, IMG_REASON_BYTES, "frame set has %d frames but %d delays",
                       frmIn->FRM_iFrameCount, frmIn->FRM_iDelayCount);
        return(FALSE);
    }

    if (frmIn->FRM_iLoopCount < 0)
    {   /* Negative play counts have no encoding; zero already means "forever". */
        Frm_SetReason(sReason, IMG_REASON_BYTES, "loop count %d is negative",
                       frmIn->FRM_iLoopCount);
        return(FALSE);
    }

    /* Frame 0 sets the shape every other frame must match. */
    imgFirst = frmIn->FRM_ppFrames[0];

    /* Every complete frame must be safe to index and match that first shape. */
    for (i = 0; i < frmIn->FRM_iFrameCount; i++)
    {   /* One frame per iteration: each must be a valid buffer in its   */
        /* own right AND agree with frame 0 on geometry.                 */
        imgThis = frmIn->FRM_ppFrames[i];

        if (imgThis == 0)
        {   /* A hole in the frame array -- almost always a half-built caller-side set. */
            Frm_SetReason(sReason, IMG_REASON_BYTES, "frame %d is null", i);
            return(FALSE);
        }

        if (!IMG_TryValidate(imgThis, sReason))
        {   /* The frame is individually malformed; pass its own reason up with the index. */
            if (sReason != 0 && IMG_REASON_BYTES > 0)
            {   /* Prefix in place using a bounded temporary prefix, rather   */
                /* than allocating a second full reason on an error path.     */
                /* (The size half of the test is always true, the reason      */
                /* buffer being the positive constant IMG_REASON_BYTES: a     */
                /* guard that cannot fire, and harmless.)                     */
                sPrefix[0] = '\0';
                snprintf(sPrefix, sizeof(sPrefix), "frame %d is invalid: ", i);
                sPrefix[sizeof(sPrefix) - 1] = '\0';

                /* Keep exactly the leading text that fits the reason   */
                /* buffer, reserving its final terminator.              */
                iSpace = (size_t)IMG_REASON_BYTES - 1;
                iPrefixLength = strlen(sPrefix);
                if (iPrefixLength > iSpace)
                {   /* Only a buffer smaller than the prefix would land here:   */
                    /* unreachable at IMG_REASON_BYTES's size, kept should      */
                    /* the constant shrink.                                     */
                    iPrefixLength = iSpace;
                }

                /* The original reason is already terminated by the image   */
                /* validator; trim its tail before shifting it right.       */
                iCopyLength = strlen(sReason);
                if (iCopyLength > iSpace - iPrefixLength)
                {   /* Leave room for the diagnostic prefix, not a second buffer. */
                    iCopyLength = iSpace - iPrefixLength;
                }

                /* memmove is required because source and destination overlap. */
                memmove(sReason + iPrefixLength, sReason, iCopyLength);
                memcpy(sReason, sPrefix, iPrefixLength);
                sReason[iPrefixLength + iCopyLength] = '\0';
            }

            /* The image failure remains a frame-set failure, even if the   */
            /* caller chose not to collect a diagnostic string.             */
            return(FALSE);
        }

        if (imgThis->IMG_iWidth != imgFirst->IMG_iWidth
            || imgThis->IMG_iHeight != imgFirst->IMG_iHeight)
        {   /* Composition should have made every frame identical in size; this one is not. */
            Frm_SetReason(sReason, IMG_REASON_BYTES, "frame %d is %dx%d but frame 0 is %dx%d",
                           i, imgThis->IMG_iWidth, imgThis->IMG_iHeight,
                           imgFirst->IMG_iWidth, imgFirst->IMG_iHeight);
            return(FALSE);
        }

        if (imgThis->IMG_iChannels != imgFirst->IMG_iChannels
            || imgThis->IMG_iBitsPerSample != imgFirst->IMG_iBitsPerSample)
        {   /* Mixed pixel formats across frames would need a per-frame   */
            /* conversion the encoder does not do.                        */
            Frm_SetReason(sReason, IMG_REASON_BYTES,
                           "frame %d has %d channels at %d bits, but frame 0 has %d channels at %d bits",
                           i, imgThis->IMG_iChannels, imgThis->IMG_iBitsPerSample,
                           imgFirst->IMG_iChannels, imgFirst->IMG_iBitsPerSample);
            return(FALSE);
        }
    }

    /* Every frame is present, valid and the same shape as the first, and   */
    /* the delay array lines up with it: the structural checks pass.        */
    return(TRUE);
}

/*----------------------------------------------------------------------------*/
/* FRM_FrameCount:                                                            */
/*                                                                            */
/* Returns the number of frames in an animation.  Trivial, and named          */
/* anyway so that call sites read as intent and so a caller never has         */
/* to decide between FRM_iFrameCount and FRM_iDelayCount                      */
/* -- which are equal on a validated set, but only on a validated             */
/* one, and picking the wrong one by habit is how that stops being            */
/* true unnoticed.                                                            */
/*                                                                            */
/* Public surface, kept for callers outside the library; inside it the GIF    */
/* codec reads FRM_iFrameCount itself.                                        */
/*                                                                            */
/* Arguments:                                                                 */
/*     frmIn  : An animation, validated for the count to mean anything.  A    */
/*              null set, or one with no frame array, gives zero.             */
/*                                                                            */
/* Returns:                                                                   */
/*     int    : Frame count, always at least 1 on a validated set.            */
/*              Zero for a null set or absent frame array.                    */
/*----------------------------------------------------------------------------*/
int FRM_FrameCount(const FRM_strctFrameSet *frmIn)
{
    if (frmIn == 0 || frmIn->FRM_ppFrames == 0)
    {   /* A null set, or one with no frame array: zero, which no   */
        /* validated set can give, so a caller can tell it apart.   */
        return(0);
    }

    /* The frame array is the authority; the delay array only mirrors   */
    /* its length, and only once validation has said so.                */
    return(frmIn->FRM_iFrameCount);
}

/*----------------------------------------------------------------------------*/
/* FRM_Release:                                                               */
/*                                                                            */
/* Frees what the set's ownership flags say it owns -- the frame images, the  */
/* frame array, the delay array, the record itself -- and nothing borrowed.   */
/* Owned image entries must be distinct, and for a partly built set every     */
/* slot within the frame count must hold an image or null.  Owned image       */
/* slots are cleared even in a borrowed frame array; a borrowed record is     */
/* emptied for reuse.                                                         */
/*                                                                            */
/* Arguments:                                                                 */
/*     ppFrm : where the caller holds the set; a null slot, or one holding    */
/*             null, does nothing.                                            */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the caller's slot is nulled, and nothing is owned through it    */
/*            any more.                                                       */
/*----------------------------------------------------------------------------*/
void FRM_Release(FRM_strctFrameSet **ppFrm)
{
    FRM_strctFrameSet *frm;
    int bOwnsRecord;
    int i;

    if (ppFrm == 0 || *ppFrm == 0)
    {   /* Repeated cleanup or an unconstructed output owns nothing. */
        return;
    }

    /* Remember record ownership before clearing the carrier. */
    frm = *ppFrm;
    bOwnsRecord = frm->FRM_bOwnsRecord;

    if (frm->FRM_bOwnsImages && frm->FRM_ppFrames != 0)
    {   /* Each owned image must be released before its pointer array goes. */
        for (i = 0; i < frm->FRM_iFrameCount; i++)
        {   /* One distinct owned image slot per iteration; null slots are safe. */
            IMG_Release(&frm->FRM_ppFrames[i]);
        }
    }

    if (frm->FRM_bOwnsFrames)
    {   /* The array may be owned independently of the images it refers to. */
        free(frm->FRM_ppFrames);
    }

    if (frm->FRM_bOwnsDelays)
    {   /* Delay storage has its own independent allocation lifetime. */
        free(frm->FRM_piDelaysMs);
    }

    /* Borrowed records are reusable; revoke the releasing caller's slot too. */
    FRM_Init(frm);
    *ppFrm = 0;

    if (bOwnsRecord)
    {   /* A heap carrier transferred to this set is the final allocation. */
        free(frm);
    }
}

/*-----------------------------------------------------------------------------*/
/* Frm_SetReason:                                                              */
/*                                                                             */
/* Write optional bounded diagnostic text without allocating on failure paths. */
/*                                                                             */
/* Arguments:                                                                  */
/*     sReason     : writable text buffer, or null to suppress text.           */
/*     iReasonSize : byte capacity including the terminator; nonpositive       */
/*                   suppresses text.                                          */
/*     sFormat     : trusted printf format owned by this module.               */
/*     ...         : values matching that format.                              */
/*                                                                             */
/* Returns:                                                                    */
/*     void : nonempty supplied storage contains terminated, possibly          */
/*            truncated text; suppressed output is untouched.                  */
/*-----------------------------------------------------------------------------*/
static void Frm_SetReason(char sReason[], int iReasonSize,
                           const char *sFormat, ...)
{
    va_list args;

    if (sReason == 0 || iReasonSize < 1)
    {   /* Status remains meaningful without a diagnostic string. */
        return;
    }

    /* Keep even an encoding-error result initialized and terminated. */
    sReason[0] = '\0';
    va_start(args, sFormat);
    vsnprintf(sReason, (size_t)iReasonSize, sFormat, args);
    va_end(args);
    sReason[iReasonSize - 1] = '\0';
}
