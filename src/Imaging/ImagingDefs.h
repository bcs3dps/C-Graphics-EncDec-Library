/*----------------------------------------------------------------------------*/
/* SPDX-License-Identifier: MIT OR GPL-2.0-or-later                           */
/* Copyright (c) 2026 B. C. Services                                          */
/*                                                                            */
/* Dual-licensed at the recipient's choice -- see LICENSE in this folder for  */
/* the full terms of both licences.  GPL-2.0 full text in GPL-2.0.txt.        */
/*----------------------------------------------------------------------------*/
/* ImagingDefs.h -- the native image library's boolean convention.            */
/*----------------------------------------------------------------------------*/

/* Include once even when several image modules share these definitions. */
#ifndef IMG_IMAGINGDEFS_H
#define IMG_IMAGINGDEFS_H

/*----------------------------------------------------------------------------*/
/* The library has no dependency requiring stdbool.h. A result is an int,     */
/* tested for truth rather than compared with one particular true value.      */
/*----------------------------------------------------------------------------*/
#ifndef FALSE
#define FALSE 0       // no result, failed operation or false condition
#endif
#ifndef TRUE
#define TRUE (!FALSE) // successful operation or true condition
#endif

/*----------------------------------------------------------------------------*/
/* THE REASON BUFFER'S ONE SIZE.  Every function that can refuse ends with    */
/* the caller's char sReason[], which must hold IMG_REASON_BYTES bytes: the   */
/* library writes a refusal's text there, cut to fit and always terminated,   */
/* and there is no capacity argument to pass.  The longest single refusal is  */
/* about 170 characters before its numbers are filled in, and a prefixed      */
/* refusal (a frame's or a block's position put in front of the inner         */
/* reason) can pass 256, so the size leaves room for both.  A caller that     */
/* wants no text may pass NULL.                                               */
/*----------------------------------------------------------------------------*/
#define IMG_REASON_BYTES 512  // bytes of every caller's reason buffer, the terminator included

#endif
