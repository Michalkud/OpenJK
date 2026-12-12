/*
===========================================================================
Copyright (C) 1999 - 2005, Id Software, Inc.
Copyright (C) 2000 - 2013, Raven Software, Inc.
Copyright (C) 2001 - 2013, Activision, Inc.
Copyright (C) 2005 - 2015, ioquake3 contributors
Copyright (C) 2013 - 2015, OpenJK contributors

This file is part of the OpenJK source code.

OpenJK is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License version 2 as
published by the Free Software Foundation.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, see <http://www.gnu.org/licenses/>.
===========================================================================
*/

// tr_draw.c
#include "../server/exe_headers.h"
#include "tr_common.h"
#include "tr_local.h"

/*
=============
RE_StretchRaw / RE_UploadCinematic

Vulkan: RE_StretchRaw is in tr_backend.cpp (uploads into tr.scratchImage[client] and draws it
through tr.cinematicShader with RE_StretchPic), RE_UploadCinematic is in vk_image.cpp.
=============
*/

/*
=============
R_ReadLastFrame

Reads the last finished frame back from the GPU, like the screenshots do (vk_read_pixels), into
'buffer' (at least width*height*4 bytes): packed RGB, bottom row first (glReadPixels order).
SP calls this outside the backend's frame (savegame thumbnail), after the frame was presented, so
it reads the command buffer that rendered the last frame. Returns qfalse if there is no such frame.
=============
*/
static qboolean R_ReadLastFrame( byte *buffer, int width, int height )
{
	if ( !vk.active || !vk.cmd || vk.frame_count ) {
		return qfalse;	// no device, or a frame is being recorded right now
	}

	vk_tess_t *saved = vk.cmd;

	if ( vk.cmd->waitForFence && vk.cmd->swapchain_image_acquired ) {
		// submitted but not presented yet (R_IssuePendingRenderCommands ended the frame early):
		// read it exactly like the screenshots do
	}
	else if ( vk.fboActive && !vk.capture.image ) {
		// the last frame was presented and vk_present_frame() moved on to the next command buffer;
		// the previous one rendered it (its fence stays signaled until vk_begin_frame reuses it),
		// and the offscreen color image (read by vk_read_pixels) still holds that frame
		vk.cmd = &vk.tess[ ( vk.cmd_index + NUM_COMMAND_BUFFERS - 1 ) % NUM_COMMAND_BUFFERS ];
	}
	else {
		// SPVK TODO: without r_fbo the last frame is in a swapchain image that was already presented
		// (no longer ours to read), and with r_ext_supersample the capture image is only rendered for
		// screenshots: no readback here, the savegame thumbnail stays black. Fix: request a capture
		// (backEnd.screenshotMask) and read it in RB_SwapBuffers, as r_streamFile does.
		return qfalse;
	}

	const qboolean ok = vk.cmd->waitForFence;
	if ( ok ) {
		vk_queue_wait_idle();
		vk_read_pixels( buffer, width, height );
	}

	vk.cmd = saved;
	return ok;
}

/*
=============
RE_GetScreenShot

SP savegame thumbnail: w x h RGBA, resampled from the last frame.
=============
*/
void RE_GetScreenShot(byte *buffer, int w, int h)
{
	byte		*source;
	byte		*src, *dst;
	int			memcount;

	int			x, y;
	int			r, g, b;
	float		xScale, yScale;
	int			xx, yy;

	const int	width = gls.captureWidth;
	const int	height = gls.captureHeight;

	if ( width <= 0 || height <= 0 ) {
		Com_Memset( buffer, 0, w * h * 4 );
		return;
	}

	source = (byte *)R_Malloc( width * height * 4, TAG_TEMP_WORKSPACE, qfalse );
	if ( !R_ReadLastFrame( source, width, height ) ) {
		Com_Memset( buffer, 0, w * h * 4 );
		R_Free( source );
		return;
	}
	memcount = width * 3 * height;

	// gamma correct
	if(glConfig.deviceSupportsGamma)
		R_GammaCorrect(source, memcount);

	// resample from source
	xScale = width / (4.0*w);
	yScale = height / (3.0*h);
	for ( y = 0 ; y < h ; y++ ) {
		for ( x = 0 ; x < w ; x++ ) {
			r = g = b = 0;
			for ( yy = 0 ; yy < 3 ; yy++ ) {
				for ( xx = 0 ; xx < 4 ; xx++ ) {
					src = source + 3 * ( width * (int)( (y*3+yy)*yScale ) + (int)( (x*4+xx)*xScale ) );
					r += src[0];
					g += src[1];
					b += src[2];
				}
			}
			dst = buffer + 4 * ((h - y - 1) * w + x );
			dst[0] = r / 12;
			dst[1] = g / 12;
			dst[2] = b / 12;
			dst[3] = 255;
		}
	}

	R_Free(source);
}

// this is just a chunk of code from RE_TempRawImage_ReadFromFile() below, subroutinised so I can call it
//	from the screen dissolve code as well...
//
static byte *RE_ReSample(byte *pbLoadedPic,			int iLoadedWidth,	int iLoadedHeight,
						 byte *pbReSampleBuffer,	int *piWidth,		int *piHeight
						)
{
	byte *pbReturn = NULL;

	// if not resampling, just return some values and return...
	//
	if ( pbReSampleBuffer == NULL || (iLoadedWidth == *piWidth && iLoadedHeight == *piHeight) )
	{
		// if not resampling, we're done, just return the loaded size...
		//
		*piWidth = iLoadedWidth;
		*piHeight= iLoadedHeight;
		pbReturn = pbLoadedPic;
	}
	else
	{
		// resample from pbLoadedPic to pbReSampledBuffer...
		//
		float	fXStep = (float)iLoadedWidth / (float)*piWidth;
		float	fYStep = (float)iLoadedHeight/ (float)*piHeight;
		int		iTotPixelsPerDownSample = (int)ceil(fXStep) * (int)ceil(fYStep);

		int 	r,g,b;

		byte	*pbDst = pbReSampleBuffer;

		for ( int y=0; y<*piHeight; y++ )
		{
			for ( int x=0; x<*piWidth; x++ )
			{
				r=g=b=0;

				for ( float yy = (float)y*fYStep; yy < (float)(y+1)*fYStep ; yy+=1 )
				{
					for ( float xx = (float)x*fXStep; xx < (float)(x+1)*fXStep ; xx+=1 )
					{
						byte *pbSrc = pbLoadedPic + 4 * ( ((int)yy * iLoadedWidth) + (int)xx );

						assert(pbSrc < pbLoadedPic + (iLoadedWidth * iLoadedHeight * 4) );

						r += pbSrc[0];
						g += pbSrc[1];
						b += pbSrc[2];
					}
				}

				assert(pbDst < pbReSampleBuffer + (*piWidth * *piHeight * 4));

				pbDst[0] = r / iTotPixelsPerDownSample;
				pbDst[1] = g / iTotPixelsPerDownSample;
				pbDst[2] = b / iTotPixelsPerDownSample;
				pbDst[3] = 255;
				pbDst += 4;
			}
		}

		// set return value...
		//
		pbReturn = pbReSampleBuffer;
	}

	return pbReturn;
}


// this is so the server (or anyone else) can get access to raw pixels if they really need to,
//	currently it's only used by the server so that savegames can embed a graphic in the auto-save files
//	(which can't do a screenshot since they're saved out before the level is drawn).
//
// by default, the pic will be returned as the original dims, but if pbReSampleBuffer != NULL then it's assumed to
//	be a big enough buffer to hold the resampled image, which also means that the width and height params are read as
//	inputs (as well as still being inherently outputs) and the pic is scaled to that size, and to that buffer.
//
// the return value is either NULL, or a pointer to the pixels to use (which may be either the pbReSampleBuffer param,
//	or the local ptr below).
//
// In either case, you MUST call the free-up function afterwards ( RE_TempRawImage_CleanUp() ) to get rid of any temp
//	memory after you've finished with the pic.
//
// Note: ALWAYS use the return value if != NULL, even if you passed in a declared resample buffer. This is because the
//	resample will get skipped if the values you want are the same size as the pic that it loaded, so it'll return a
//	different buffer.
//
// the vertflip param is used for those functions that expect things in OpenGL's upside-down pixel-read format (sigh)
//
// (not brilliantly fast, but it's only used for weird stuff anyway)
//
byte* pbLoadedPic = NULL;

byte* RE_TempRawImage_ReadFromFile(const char *psLocalFilename, int *piWidth, int *piHeight, byte *pbReSampleBuffer, qboolean qbVertFlip)
{
	RE_TempRawImage_CleanUp();	// jic

	byte *pbReturn = NULL;

	if (psLocalFilename && piWidth && piHeight)
	{
		int	 iLoadedWidth, iLoadedHeight;

		R_LoadImage( psLocalFilename, &pbLoadedPic, &iLoadedWidth, &iLoadedHeight);
		if ( pbLoadedPic )
		{
			pbReturn = RE_ReSample(	pbLoadedPic,		iLoadedWidth,	iLoadedHeight,
									pbReSampleBuffer,	piWidth,		piHeight);
		}
	}

	if (pbReturn && qbVertFlip)
	{
		unsigned int *pSrcLine = (unsigned int *) pbReturn;
		unsigned int *pDstLine = (unsigned int *) pbReturn + (*piHeight * *piWidth );	// *4 done by compiler (longs)
					   pDstLine-= *piWidth;	// point at start of last line, not first after buffer

		for (int iLineCount=0; iLineCount<*piHeight/2; iLineCount++)
		{
			for (int x=0; x<*piWidth; x++)
			{
				unsigned int l = pSrcLine[x];
				pSrcLine[x] = pDstLine[x];
				pDstLine[x] = l;
			}
			pSrcLine += *piWidth;
			pDstLine -= *piWidth;
		}
	}

	return pbReturn;
}

void RE_TempRawImage_CleanUp(void)
{
	if ( pbLoadedPic )
	{
		R_Free( pbLoadedPic );
		pbLoadedPic = NULL;
	}
}



// SPVK TODO: screen dissolve (level transition wipe) not ported: no wipe, see below.
/*
=============
Screen dissolve (level transition wipe)

The SP dissolve is not ported. It read the screen back at init time (outside the
backend's frame), then drew immediate-mode quads from the frontend (RE_ProcessDissolve is called
from SCR_UpdateScreen) with a mid-2D depth clear and depth-masked blits (depth-write-only with
alpha test LT_80, then DEPTHFUNC_EQUAL for the old screen image). A Vulkan port needs a backend
render command, pipelines for those state bits and a render-pass depth clear. Until then there
is no wipe: RE_InitDissolve() returns qfalse and RE_ProcessDissolve() returns qfalse.
=============
*/

// return = qtrue while still processing, for those interested...
//
qboolean RE_ProcessDissolve(void)
{
	return qfalse;
}

// return = qtrue(success) else fail, for those interested...
//
qboolean RE_InitDissolve(qboolean bForceCircularExtroWipe)
{
	return qfalse;
}
