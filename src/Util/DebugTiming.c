/*----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                           */
/* Copyright (c) 2026 B. C. Services                                          */
/*                                                                            */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for  */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.        */
/*----------------------------------------------------------------------------*/
/* DebugTiming.c -- DEBUG builds only: the screen encoder's per-stage times.  */
/*----------------------------------------------------------------------------*/
/* The counters, the switch and the clock the encoder's stage timing uses;    */
/* DebugTiming.h says what they are for, why they are globals, and why each   */
/* stage is timed over a whole row.  A release build compiles this file to    */
/* nothing.                                                                   */
/*                                                                            */
/* WHAT A FIGURE MEANS, AND WHAT IT COSTS.  A stage's raw figure is the sum   */
/* of the times between the clock reads on either side of it, so each time    */
/* it is timed it also holds about one clock read's cost.  The estimate       */
/* takes that cost off -- the stage's own count of timings, priced by         */
/* DBGT_ClockReadNs, measured on the machine it runs on.  The helper's own    */
/* whole-encode figure is taken outside all of it, so it still includes the   */
/* reads made: seven or so a changed row, and the report gives their count    */
/* and price.                                                                 */
/*----------------------------------------------------------------------------*/

/* POSIX.1-2008 for the monotonic clock, before any system header. */
#define _POSIX_C_SOURCE 200809L

/* This module's own header, which also carries the DEBUG test. */
#include "DebugTiming.h"

#if defined(DEBUG) && DEBUG

/* The monotonic clock, and the fixed-width integers the counters use. */
#include <stdint.h>
#include <time.h>

/* The project's flag values; no external library here requires stdbool. */
#ifndef FALSE
#define FALSE 0                              // the project's false
#endif
#ifndef TRUE
#define TRUE (!FALSE)                        // the project's true
#endif

/*----------------------------------------------------------------------------*/
/* The module's limits -- documentation table.                                */
/*----------------------------------------------------------------------------*/
#define DBGT_NS_PER_SECOND INT64_C(1000000000)  // nanoseconds in a second, the timespec's two fields folded together
#define DBGT_CALIBRATE_READS (256)              // clock reads timed together by DBGT_ClockReadNs: enough to average one read's cost, a few tens of microseconds to half a millisecond in all

/*----------------------------------------------------------------------------*/
/* The shared DEBUG globals -- documentation table.  Declared in              */
/* DebugTiming.h; defined here, once.                                         */
/*----------------------------------------------------------------------------*/
int DBGT_bJpegTiming = FALSE;                         // TRUE while the encoder times its stages; off until the screen helper's --timing sets it
int64_t DBGT_arrJpegStageNs[DBGT_JPEG_STAGES];        // raw nanoseconds per stage since the last clear; zero at start, as every file-scope array is
int64_t DBGT_arrJpegStageReads[DBGT_JPEG_STAGES];     // the times each stage was timed since the last clear; zero at start likewise
int64_t DBGT_lClockReads = 0;                         // the clock reads DBGT_NowNs has made since the last clear
int64_t DBGT_lJpegBlocks = 0;                         // the blocks the encoder has coded since the last clear, added by it a row at a time

/* The file-private helper, declared ahead -- documentation table. */
static int64_t Dbgt_ReadClockNs(void);                // the monotonic clock in nanoseconds, NOT counted

/*----------------------------------------------------------------------------*/
/* Dbgt_ReadClockNs:                                                          */
/*                                                                            */
/* The monotonic clock in nanoseconds, uncounted: the one place the module    */
/* reads the clock, so the counted read and the calibration read the same     */
/* way, and the calibration's own reads do not swell the count it is used to  */
/* price.                                                                     */
/*                                                                            */
/* Arguments:                                                                 */
/*     None.                                                                  */
/*                                                                            */
/* Returns:                                                                   */
/*     int64_t : nanoseconds on the monotonic clock.                          */
/*----------------------------------------------------------------------------*/
static int64_t Dbgt_ReadClockNs(void)
{
    struct timespec ts;

    /* The monotonic clock, which a clock set cannot move; it does not fail   */
    /* on Linux for this clock id.                                            */
    clock_gettime(CLOCK_MONOTONIC, &ts);

    /* Seconds and nanoseconds folded into one count of nanoseconds. */
    return((int64_t)ts.tv_sec * DBGT_NS_PER_SECOND + (int64_t)ts.tv_nsec);
}

/*----------------------------------------------------------------------------*/
/* DBGT_NowNs:                                                                */
/*                                                                            */
/* The monotonic clock in nanoseconds, the read counted in DBGT_lClockReads   */
/* so the report can say how many reads the timing made.  The encoder takes   */
/* the mark that starts a run of stages with this.                            */
/*                                                                            */
/* Arguments:                                                                 */
/*     None.                                                                  */
/*                                                                            */
/* Returns:                                                                   */
/*     int64_t : nanoseconds on the monotonic clock.                          */
/*----------------------------------------------------------------------------*/
int64_t DBGT_NowNs(void)
{
    /* One more read for the report's count. */
    DBGT_lClockReads++;

    /* The clock itself. */
    return(Dbgt_ReadClockNs());
}

/*----------------------------------------------------------------------------*/
/* DBGT_AddJpegStage:                                                         */
/*                                                                            */
/* Ends one timed stage and begins the next with a single clock read: the     */
/* time since the caller's mark is added to the stage, the stage's count of   */
/* timings goes up by one, and the mark becomes now.  So stages that follow   */
/* one another -- a row's load, its DCTs, its quantiser, its entropy coding   */
/* -- cost one read each rather than two, and nothing between them goes       */
/* uncounted.                                                                 */
/*                                                                            */
/* Arguments:                                                                 */
/*     iStage   : the stage the time belongs to, a DBGT_JPEG_ index.  One     */
/*                outside the table is ignored, the mark still moved.         */
/*     plMarkNs : the caller's mark: read as the stage's start, written with  */
/*                the time just read, the next stage's start.                 */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the stage's counter and the caller's mark are what change.      */
/*----------------------------------------------------------------------------*/
void DBGT_AddJpegStage(int iStage, int64_t *plMarkNs)
{
    int64_t lNowNs;

    /* The stage's end, counted, which is also the next one's start. */
    lNowNs = DBGT_NowNs();

    if (iStage >= 0 && iStage < DBGT_JPEG_STAGES)
    {   /* A stage the table has: its time added, and one more timing --   */
        /* one more read's cost inside that time -- counted.               */
        DBGT_arrJpegStageNs[iStage] += lNowNs - *plMarkNs;
        DBGT_arrJpegStageReads[iStage]++;
    }

    /* The next stage begins where this one ended. */
    *plMarkNs = lNowNs;
}

/*----------------------------------------------------------------------------*/
/* DBGT_ClearJpeg:                                                            */
/*                                                                            */
/* Every stage counter, the block count and the read counts back to zero, so  */
/* the next encode's figures are its own.  The screen helper clears before    */
/* each frame's encode and reads the counters after it; an encode the helper  */
/* retries after growing its output buffer is therefore one frame's figures,  */
/* both tries together, as its whole-encode figure is.                        */
/*                                                                            */
/* Arguments:                                                                 */
/*     None.                                                                  */
/*                                                                            */
/* Returns:                                                                   */
/*     void : the counters are what change.                                   */
/*----------------------------------------------------------------------------*/
void DBGT_ClearJpeg(void)
{
    int i;

    for (i = 0; i < DBGT_JPEG_STAGES; i++)
    {   /* One stage's two counters per iteration. */
        DBGT_arrJpegStageNs[i] = 0;
        DBGT_arrJpegStageReads[i] = 0;
    }

    /* The block count and the reads. */
    DBGT_lJpegBlocks = 0;
    DBGT_lClockReads = 0;
}

/*----------------------------------------------------------------------------*/
/* DBGT_ClockReadNs:                                                          */
/*                                                                            */
/* What one clock read costs, measured now: DBGT_CALIBRATE_READS reads timed  */
/* together and the time divided among them.  Measured rather than assumed    */
/* because the cost differs by machine and kernel -- a clock the kernel       */
/* hands to user space directly costs a fraction of a microsecond, one that   */
/* needs a system call (WSL 1's, about 2 us) several times that -- and it is  */
/* what DBGT_EstimateJpegStageNs takes off.  Its own reads are not counted.   */
/*                                                                            */
/* Arguments:                                                                 */
/*     None.                                                                  */
/*                                                                            */
/* Returns:                                                                   */
/*     int64_t : nanoseconds per clock read, rounded to the nearest.          */
/*----------------------------------------------------------------------------*/
int64_t DBGT_ClockReadNs(void)
{
    int64_t lStartNs;
    int64_t lEndNs;
    int i;

    /* The span's start. */
    lStartNs = Dbgt_ReadClockNs();
    lEndNs = lStartNs;

    for (i = 0; i < DBGT_CALIBRATE_READS; i++)
    {   /* One timed read per iteration.  Each overwrites the span's end, so   */
        /* the last one is where the span stops and the span from the start    */
        /* holds exactly DBGT_CALIBRATE_READS reads.                           */
        lEndNs = Dbgt_ReadClockNs();
    }

    /* The average cost of one read, rounded to the nearest nanosecond. */
    return((lEndNs - lStartNs + DBGT_CALIBRATE_READS / 2) / DBGT_CALIBRATE_READS);
}

/*----------------------------------------------------------------------------*/
/* DBGT_EstimateJpegStageNs:                                                  */
/*                                                                            */
/* A stage's time since the last clear: its raw figure less one read's cost   */
/* for each time it was timed.  Every block is inside the raw figure (the     */
/* encoder times whole rows), so nothing is scaled.  An estimate the          */
/* subtraction would make negative -- a stage too short for the clock to see  */
/* -- is zero.                                                                */
/*                                                                            */
/* Arguments:                                                                 */
/*     iStage   : the stage, a DBGT_JPEG_ index; one outside the table is 0.  */
/*     lClockNs : one clock read's cost, from DBGT_ClockReadNs.               */
/*                                                                            */
/* Returns:                                                                   */
/*     int64_t : the estimated nanoseconds; 0 for a stage never timed.        */
/*----------------------------------------------------------------------------*/
int64_t DBGT_EstimateJpegStageNs(int iStage, int64_t lClockNs)
{
    int64_t lNs;

    if (iStage < 0 || iStage >= DBGT_JPEG_STAGES)
    {   /* Not a stage: nothing to estimate. */
        return(0);
    }

    /* The raw time less its own reads' cost; a stage never timed has both   */
    /* counters at zero and stays zero.                                      */
    lNs = DBGT_arrJpegStageNs[iStage] - DBGT_arrJpegStageReads[iStage] * lClockNs;

    if (lNs < 0)
    {   /* Shorter than the reads that timed it: below what the clock can say. */
        lNs = 0;
    }

    /* The stage's estimated time over the frame. */
    return(lNs);
}

#else

/* Strict C requires a translation unit that is not empty.  This type emits   */
/* neither code nor data in a release object.                                 */
typedef int Dbgt_intDisabledUnit;

#endif
