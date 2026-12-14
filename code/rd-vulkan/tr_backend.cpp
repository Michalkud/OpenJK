/*
===========================================================================
Copyright (C) 1999 - 2005, Id Software, Inc.
Copyright (C) 2000 - 2013, Raven Software, Inc.
Copyright (C) 2001 - 2013, Activision, Inc.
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

#include "../server/exe_headers.h"

#include "tr_local.h"
#include "tr_common.h"

backEndData_t	*backEndData;
backEndState_t	backEnd;

// SP: RF_DISTORTION is drawn by the Vulkan refraction pass (RB_DrawSurfs: refractionFill /
// vk_refraction_extract), not by SP's GL stencil capture (RB_CaptureScreenImage / RB_DistortionFill).
// SPVK TODO: tr_distortionAlpha/Stretch/PrePost/Negate (tr_shadows.cpp, SP refexport) are not wired into the refraction pass.

// Whether the current hardware supports dynamic glows/flares (SP global; Vulkan uses vk.dglowActive).
bool g_bDynamicGlowSupported = false;

extern void RB_RenderWorldEffects( void );
extern int skyboxportal;	// tr_scene.cpp

//number of possible surfs we can postrender.
//note that postrenders lack much of the optimization that the standard sort-render crap does,
//so it's slower.
//SP: entities with RF_FORCE_ENT_ALPHA are drawn after everything else (their forced blend
//relies on it, see ForceAlpha in vk_shade_geometry.cpp). RF_DISTORTION goes to the refraction pass.
#define MAX_POST_RENDERS	128

extern qboolean	rb_scissor2DActive;	// RB_Scissor
extern VkRect2D	rb_scissor2D;

static drawSurf_t *g_postRenders[MAX_POST_RENDERS];
static int g_numPostRenders = 0;

/*
================
RB_Hyperspace

A player has predicted a teleport, but hasn't arrived yet
================
*/
static void RB_Hyperspace(void) {
	color4ub_t c;

	if ( !backEnd.isHyperspace ) {
		// do initialization shit
	}

	if ( tess.shader != tr.whiteShader ) {
		RB_EndSurface();
		vk_set_2d();
		RB_BeginSurface( tr.whiteShader, 0 );
	}

#ifdef USE_VBO
	VBO_UnBind();
#endif

	vk_set_2d();

	c[0] = c[1] = c[2] = ( backEnd.refdef.time & 255 );
	c[3] = 255;

	RB_AddQuadStamp2( backEnd.refdef.x, backEnd.refdef.y, backEnd.refdef.width, backEnd.refdef.height,
		0.0, 0.0, 0.0, 0.0, c );

	RB_EndSurface();

	tess.numIndexes = 0;
	tess.numVertexes = 0;

	backEnd.isHyperspace = qtrue;
}

#ifdef USE_PMLIGHT
static void RB_LightingPass(void);
#endif

/*
=================
RB_BeginDrawingView

Any mirrored or portaled views have already been drawn, so prepare
to actually render the visible surfaces for this view
=================
*/
static void RB_BeginDrawingView( void ) {

	// sync with gl if needed
	if ( r_finish->integer == 1 && !glState.finishCalled ) {
		vk_queue_wait_idle();

		glState.finishCalled = qtrue;
	} else if ( r_finish->integer == 0 ) {
		glState.finishCalled = qtrue;
	}

	// we will need to change the projection matrix before drawing
	// 2D images again
	backEnd.projection2D = qfalse;
	rb_scissor2DActive = qfalse;	// SP: RB_SetGL2D reset the scissor to the full screen

	// force depth range and viewport/scissor updates
	vk.cmd->depth_range = DEPTH_RANGE_COUNT;

	// ensures that depth writes are enabled for the depth clear
	//vk_clear_depthstencil_attachments(r_shadows->integer == 2 ? qtrue : qfalse);
	vk_clear_depthstencil_attachments(qtrue);

	// SP: clear the view's color for fastsky / sky portal / global fog
	if ( vk.clearAttachment && !backEnd.isGlowPass ) {
		qboolean clearColor = qfalse;

		if ( skyboxportal )
		{
			if ( backEnd.refdef.rdflags & RDF_SKYBOXPORTAL )
			{	// portal scene, clear whatever is necessary
				if ( r_fastsky->integer || ( backEnd.refdef.rdflags & RDF_NOWORLDMODEL ) )
				{	// fastsky: clear color
					clearColor = qtrue;
				}
			}
		}
		else if ( r_fastsky->integer && !( backEnd.refdef.rdflags & RDF_NOWORLDMODEL ) )
		{
			clearColor = qtrue;	// FIXME: only if sky shaders have been used
		}

		if ( !( backEnd.refdef.rdflags & RDF_NOWORLDMODEL ) && r_DynamicGlow->integer
			&& tr.world && tr.world->globalFog != -1 )
		{ //this is because of a bug in multiple scenes I think, it needs to clear for the second scene but it doesn't normally.
			clearColor = qtrue;
		}

		if ( clearColor ) {
			// try clearing first with the world fog color, then finally a default
			vec4_t color = { 0.3f, 0.3f, 0.3f, 1.0f };	// FIXME: get color of sky

			if ( tr.world && tr.world->globalFog != -1 ) {
				const fog_t *fog = &tr.world->fogs[tr.world->globalFog];
				VectorCopy( fog->parms.color, color );
			}
			vk_clear_color_attachments( color );
		}
	}

	if ( backEnd.refdef.rdflags & RDF_HYPERSPACE ) {
		RB_Hyperspace();

		backEnd.projection2D = qfalse;

		// force depth range and viewport/scissor updates
		vk.cmd->depth_range = DEPTH_RANGE_COUNT;
	} else {
		backEnd.isHyperspace = qfalse;
	}

	glState.faceCulling = -1;		// force face culling to set next time

	// we will only draw a sun if there was sky rendered in this view
	backEnd.skyRenderedThisView = qfalse;
}

/*
==================
RB_RenderDrawSurfListInternal

drawSurfs: contiguous list, or NULL and drawSurfPtrs: list of pointers (the SP post-render list).
deferPost: collect RF_FORCE_ENT_ALPHA entity surfaces into g_postRenders instead of drawing them.
==================
*/
static void RB_ReflectionPass( qboolean opaque, drawSurf_t *drawSurfs, int numDrawSurfs );

// screen-space reflections can run for this view
static qboolean RB_ReflectionAllowed( void )
{
	return (qboolean)( vk.ssrActive && r_ssr->integer && vk.renderPassIndex != RENDER_PASS_SCREENMAP
		&& !backEnd.viewParms.portalView && !backEnd.viewParms.ssrCubeFace
		&& !( backEnd.refdef.rdflags & ( RDF_NOWORLDMODEL | RDF_SKYBOXPORTAL ) ) );
}

/*
** RB_SsrFloorShader: an opaque textures/ world shader without a reflection of its own (r_ssrFloors): it gets
** one on its floors (ssr.frag, identity_color 0.25: surfaces facing up only)
*/
qboolean RB_SsrFloorShader( const shader_t *shader )
{
	return (qboolean)( r_ssrFloors->value > 0.0f && shader->ssrReflect <= 0.0f && !shader->ssrReflectSet
		&& shader->normalMapStage >= 0 && !shader->isSky && !shader->useDistortion && shader->sort <= SS_OPAQUE );
}

/*
** RB_ReflectiveModel: a model surface that gets a screen-space reflection (r_ssrModels): glossy and opaque,
** CPU-skinned (ssr.vert has no bones; r_vbo_models), not hidden, see-through or the player's own body
*/
static qboolean RB_ReflectiveModel( const shader_t *shader, int entityNum )
{
	const trRefEntity_t *ent;

	if ( shader->ssrReflectModel <= 0.0f || r_ssrModels->value <= 0.0f || r_vbo_models->integer )
		return qfalse;
	if ( entityNum == REFENTITYNUM_WORLD || entityNum < 0 || entityNum >= backEnd.refdef.num_entities )
		return qfalse;
	if ( shader->sort > SS_OPAQUE || shader->useDistortion )
		return qfalse;
	ent = &backEnd.refdef.entities[entityNum];
	if ( ent->e.renderfx & ( RF_DEPTHHACK | RF_DISINTEGRATE1 | RF_DISINTEGRATE2 | RF_FORCE_ENT_ALPHA | RF_THIRD_PERSON ) )
		return qfalse;
	return qtrue;
}

static void RB_RenderDrawSurfListInternal( drawSurf_t *drawSurfs, drawSurf_t **drawSurfPtrs, int numDrawSurfs, qboolean deferPost ) {
	shader_t		*shader, *oldShader;
	int				i, fogNum, oldFogNum, entityNum, oldEntityNum, dlighted, oldDlighted, reType, oldReType;
	Vk_Depth_Range	depthRange;
	drawSurf_t		*drawSurf;
	unsigned int	oldSort;
	float			oldShaderSort, originalTime;
	CBoneCache		*oldBoneCache = nullptr;

#ifdef USE_VANILLA_SHADOWFINISH
	qboolean		didShadowPass;

	if ( backEnd.isGlowPass )
	{ //only shadow on initial passes
		didShadowPass = true;
	}
#endif

	// save original time for entity shader offsets
	originalTime = backEnd.refdef.floatTime;

	oldEntityNum			= -1;
	backEnd.currentEntity	= &tr.worldEntity;
	oldShader				= NULL;
	oldSort					= MAX_UINT;
	oldShaderSort			= -1;
	depthRange				= DEPTH_RANGE_NORMAL;
	oldFogNum				= -1;
	oldDlighted				= qfalse;
	oldReType				= -1;
	qboolean				push_constant;
#ifdef USE_VANILLA_SHADOWFINISH
	didShadowPass			= qfalse;
#endif

	if ( deferPost ) {
		backEnd.pc.c_surfaces	+= numDrawSurfs;
	}

	for (i = 0; i < numDrawSurfs; i++)
	{
		drawSurf = drawSurfPtrs ? drawSurfPtrs[i] : &drawSurfs[i];

		R_DecomposeSort(drawSurf->sort, &entityNum, &shader, &fogNum, &dlighted);

		// SP: RF_FORCE_ENT_ALPHA entities must render last
		if ( deferPost && entityNum != REFENTITYNUM_WORLD && g_numPostRenders < MAX_POST_RENDERS &&
			( backEnd.refdef.entities[entityNum].e.renderfx & RF_FORCE_ENT_ALPHA ) )
		{
			g_postRenders[g_numPostRenders++] = drawSurf;
			//continue without bothering to begin a draw surf
			continue;
		}

		if (vk.renderPassIndex == RENDER_PASS_SCREENMAP && entityNum != REFENTITYNUM_WORLD && backEnd.refdef.entities[entityNum].e.renderfx & RF_DEPTHHACK) {
			continue;
		}

		// check if we have amy dynamic glow surfaces before dglow pass
		if( !backEnd.hasGlowSurfaces && vk.dglowActive && !backEnd.isGlowPass && shader->hasGlow )
			backEnd.hasGlowSurfaces = qtrue;

		// screen-space reflections: note the reflective world surfaces in the main pass,
		// and draw only them in a reflection pass
		if ( backEnd.reflectionFill || vk.renderPassIndex != RENDER_PASS_SCREENMAP )
		{
			// without vk_reflect, only opaque surfaces: a blended one (glass) gets its reflection at the end
			// of the frame, over effects in front of it that are not in the depth buffer
			const qboolean reflective = (qboolean)( ( entityNum == REFENTITYNUM_WORLD && shader->ssrReflect > 0.0f
				&& ( shader->ssrReflectSet || shader->sort <= SS_OPAQUE ) && !shader->isSky && !shader->useDistortion )
				|| ( entityNum == REFENTITYNUM_WORLD && RB_SsrFloorShader( shader ) )
				|| RB_ReflectiveModel( shader, entityNum ) );
			const qboolean opaque = (qboolean)( shader->sort <= SS_OPAQUE );

			if ( !backEnd.reflectionFill ) {
				if ( reflective && !backEnd.isGlowPass && !backEnd.refractionFill && !backEnd.viewParms.ssrCubeFace ) {
					tr.ssrSeenFrame = tr.frameCount;	// the front end keeps drawing the cube map (r_ssrCube)
					if ( opaque )
						backEnd.hasReflectionOpaque = qtrue;
					else
						backEnd.hasReflectionBlend = qtrue;
				}
			}
			else if ( !reflective || ( backEnd.reflectionOpaque ? !opaque : ( opaque && backEnd.reflectionOpaqueDone ) ) )
			{
				shader = oldShader;
				entityNum = oldEntityNum;
				fogNum = oldFogNum;
				dlighted = oldDlighted;
				continue;
			}
		}

		// if we're rendering glowing objects, but this shader has no stages with glow, skip it!
		if ( backEnd.isGlowPass && !shader->hasGlow )
		{
			shader = oldShader;
			entityNum = oldEntityNum;
			fogNum = oldFogNum;
			dlighted = oldDlighted;
			continue;
		}

		if ( vk.vboGhoul2Active && *drawSurf->surface == SF_MDX )
		{
			if ( ((CRenderableSurface*)drawSurf->surface)->boneCache != oldBoneCache )
			{
				RB_EndSurface();
				RB_BeginSurface( shader, fogNum );
				oldBoneCache = ((CRenderableSurface*)drawSurf->surface)->boneCache;
				vk.cmd->bones_ubo_offset = RB_GetBoneUboOffset((CRenderableSurface*)drawSurf->surface);
			}
		}

		if (drawSurf->sort == oldSort && backEnd.refractionFill == shader->useDistortion ) {
			// fast path, same as previous sort
			rb_surfaceTable[*drawSurf->surface](drawSurf->surface);
			continue;
		}

		//oldSort = drawSurf->sort;

		//
		// change the tess parameters if needed
		// a "entityMergable" shader is a shader that can have surfaces from seperate
		// entities merged into a single batch, like smoke and blood puff sprites

		push_constant = qfalse;

		reType = (entityNum == REFENTITYNUM_WORLD) ? -1 : backEnd.refdef.entities[entityNum].e.reType;

		//if (((oldSort ^ drawSurf->sort) & ~QSORT_REFENTITYNUM_MASK) || !shader->entityMergable) {
		if ( shader != oldShader || fogNum != oldFogNum || dlighted != oldDlighted
			|| ( entityNum != oldEntityNum && ( !tess.entityMergable || reType != oldReType ) ) )
		{
			//if (oldShader != NULL) {
				RB_EndSurface();
			//}

			// the first surface past the opaque sorts: ambient occlusion on what is solid, before anything blended
			// or any effect is drawn over it (a saber, a glow, smoke and glass must not be darkened) ...
			if ( deferPost && drawSurfs && !backEnd.reflectionFill && !backEnd.refractionFill && !backEnd.isGlowPass
				&& !backEnd.aoDone && shader->sort > SS_OPAQUE && vk_ao_allowed() )
			{
				backEnd.aoDone = qtrue;
				vk_end_render_pass();
				vk_ambient_occlusion();
				oldEntityNum = -1; // force matrix setup
			}

			// ... then reflections on the opaque surfaces before it,
			// so that what is drawn over them from now on (blended, without depth) stays on top
			if ( deferPost && drawSurfs && !backEnd.reflectionFill && !backEnd.refractionFill && !backEnd.isGlowPass
				&& backEnd.hasReflectionOpaque && !backEnd.reflectionOpaqueDone && shader->sort > SS_OPAQUE
				&& RB_ReflectionAllowed() )
			{
				RB_ReflectionPass( qtrue, drawSurfs, i );
				oldEntityNum = -1; // force matrix setup
			}
#ifdef USE_PMLIGHT
#define INSERT_POINT SS_FOG
			if (backEnd.refdef.numLitSurfs && !backEnd.reflectionFill && oldShaderSort < INSERT_POINT && shader->sort >= INSERT_POINT) {
				RB_LightingPass();

				oldEntityNum = -1; // force matrix setup
			}
			oldShaderSort = shader->sort;
#endif

#ifdef USE_VANILLA_SHADOWFINISH
			if (!didShadowPass && shader && shader->sort > SS_BANNER)
			{
				RB_ShadowFinish();
				didShadowPass = qtrue;
			}
#endif
			RB_BeginSurface(shader, fogNum);
			oldShader = shader;
			oldFogNum = fogNum;
			oldDlighted = dlighted;
			oldReType = reType;

			push_constant = qtrue;
		}

		oldSort = drawSurf->sort;

		//
		// change the modelview matrix if needed
		//
		if (entityNum != oldEntityNum)
		{
			depthRange = DEPTH_RANGE_NORMAL;

			if (entityNum != REFENTITYNUM_WORLD)
			{
				backEnd.currentEntity = &backEnd.refdef.entities[entityNum];
				backEnd.refdef.floatTime = originalTime - backEnd.currentEntity->e.shaderTime;

				// set up the transformation matrix
				R_RotateForEntity(backEnd.currentEntity, &backEnd.viewParms, &backEnd.ori );

				if ( backEnd.currentEntity->e.renderfx & RF_NODEPTH ) {
					// No depth at all, very rare but some things for seeing through walls
					depthRange = DEPTH_RANGE_ZERO;
				}

				if (backEnd.currentEntity->e.renderfx & RF_DEPTHHACK) {
					// hack the depth range to prevent view model from poking into walls
					depthRange = DEPTH_RANGE_WEAPON;
				}
			}
			else
			{
				backEnd.currentEntity = &tr.worldEntity;
				backEnd.refdef.floatTime = originalTime;
				backEnd.ori  = backEnd.viewParms.world;
			}

			// we have to reset the shaderTime as well otherwise image animations on
			// the world (like water) continue with the wrong frame
			tess.shaderTime = backEnd.refdef.floatTime - tess.shader->timeOffset;

			vk_set_depthrange( depthRange );

			if ( push_constant ) {
				Com_Memcpy(vk_world.modelview_transform, backEnd.ori.modelViewMatrix, 64);
				vk_update_mvp(NULL);
			}

			oldEntityNum = entityNum;
		}

		qboolean isDistortionShader = (qboolean)
			((shader->useDistortion == qtrue) || (backEnd.currentEntity && backEnd.currentEntity->e.renderfx & RF_DISTORTION));

		if ( backEnd.refractionFill != isDistortionShader ) {
			// (not the render pass index: after a reflection pass the main surfaces go on in the refraction render pass)
			if ( vk.refractionActive && !backEnd.refractionFill && !backEnd.hasRefractionSurfaces )
				backEnd.hasRefractionSurfaces = qtrue;

			// skip refracted surfaces in main pass, 
			// and non-refracted surfaces in refraction pass 
			continue;	
		}

		// add the triangles for this surface
		rb_surfaceTable[*drawSurf->surface](drawSurf->surface);
	}

	// draw the contents of the last shader batch
	if (oldShader != NULL) {
		RB_EndSurface();
	}

	backEnd.refdef.floatTime = originalTime;

	// go back to the world modelview matrix
	Com_Memcpy(vk_world.modelview_transform, backEnd.viewParms.world.modelViewMatrix, 64);
	//vk_update_mvp();
	vk_set_depthrange(DEPTH_RANGE_NORMAL);

#ifdef USE_VANILLA_SHADOWFINISH
	if (!didShadowPass)
	{
		RB_ShadowFinish();
		didShadowPass = qtrue;
	}
#endif
}

/*
==================
RB_RenderDrawSurfList
==================
*/
void RB_RenderDrawSurfList( drawSurf_t *drawSurfs, int numDrawSurfs ) {
	g_numPostRenders = 0;

	RB_RenderDrawSurfListInternal( drawSurfs, NULL, numDrawSurfs, qtrue );

	// SP: now draw the post-render surfaces (RF_FORCE_ENT_ALPHA entities), after everything else
	if ( g_numPostRenders > 0 ) {
		const int numPostRenders = g_numPostRenders;

		RB_RenderDrawSurfListInternal( NULL, g_postRenders, numPostRenders, qfalse );
		g_numPostRenders = 0;
	}
}

#ifdef USE_PMLIGHT
/*
=================
RB_BeginDrawingLitView
=================
*/
static void RB_BeginDrawingLitSurfs( void )
{
	// we will need to change the projection matrix before drawing
	// 2D images again
	backEnd.projection2D = qfalse;

	// we will only draw a sun if there was sky rendered in this view
	backEnd.skyRenderedThisView = qfalse;

	// force depth range and viewport/scissor updates
	vk.cmd->depth_range = DEPTH_RANGE_COUNT;

	glState.faceCulling = -1;		// force face culling to set next time
}

/*
==================
RB_RenderLitSurfList
==================
*/
static void RB_RenderLitSurfList( dlight_t *dl ) {
	shader_t		*shader, *oldShader;
	int				fogNum;
	int				entityNum, oldEntityNum;
	Vk_Depth_Range	depthRange;
	const litSurf_t *litSurf;
	unsigned int	oldSort;
	double			originalTime; // -EC-

	// save original time for entity shader offsets
	originalTime = backEnd.refdef.floatTime;

	// draw everything
	oldEntityNum			= -1;
	backEnd.currentEntity	= &tr.worldEntity;
	oldShader				= NULL;
	oldSort					= MAX_UINT;
	depthRange				= DEPTH_RANGE_NORMAL;

	tess.dlightUpdateParams = qtrue;

	for (litSurf = dl->head; litSurf; litSurf = litSurf->next) {
		//if ( litSurf->sort == sort ) {
		if (litSurf->sort == oldSort) {
			// fast path, same as previous sort
			rb_surfaceTable[*litSurf->surface](litSurf->surface);
			continue;
		}

		R_DecomposeLitSort(litSurf->sort, &entityNum, &shader, &fogNum);

		if (vk.renderPassIndex == RENDER_PASS_SCREENMAP && entityNum != REFENTITYNUM_WORLD && backEnd.refdef.entities[entityNum].e.renderfx & RF_DEPTHHACK) {
			continue;
		}

		// anything BEFORE opaque is sky/portal, anything AFTER it should never have been added
		//assert( shader->sort == SS_OPAQUE );
		// !!! but MIRRORS can trip that assert, so just do this for now
		//if ( shader->sort < SS_OPAQUE )
		//	continue;

		//
		// change the tess parameters if needed
		// a "entityMergable" shader is a shader that can have surfaces from seperate
		// entities merged into a single batch, like smoke and blood puff sprites
		if (((oldSort ^ litSurf->sort) & ~QSORT_REFENTITYNUM_MASK) || !tess.entityMergable) {
			if (oldShader != NULL) {
				RB_EndSurface();
			}
			RB_BeginSurface(shader, fogNum);
			oldShader = shader;
		}

		oldSort = litSurf->sort;

		//
		// change the modelview matrix if needed
		//
		if (entityNum != oldEntityNum) {
			depthRange = DEPTH_RANGE_NORMAL;

			if (entityNum != REFENTITYNUM_WORLD) {
				backEnd.currentEntity = &backEnd.refdef.entities[entityNum];

				/*if (backEnd.currentEntity->intShaderTime)
					backEnd.refdef.floatTime = originalTime - (double)(backEnd.currentEntity->e.shaderTime.i) * 0.001;
				else*/
				backEnd.refdef.floatTime = originalTime - (double)backEnd.currentEntity->e.shaderTime;

				// set up the transformation matrix
				R_RotateForEntity(backEnd.currentEntity, &backEnd.viewParms, &backEnd.ori );

				if ( backEnd.currentEntity->e.renderfx & RF_NODEPTH ) {
					// No depth at all, very rare but some things for seeing through walls
					depthRange = DEPTH_RANGE_ZERO;
				}

				if (backEnd.currentEntity->e.renderfx & RF_DEPTHHACK) {
					// hack the depth range to prevent view model from poking into walls
					depthRange = DEPTH_RANGE_WEAPON;
				}
			}
			else {
				backEnd.currentEntity = &tr.worldEntity;
				backEnd.refdef.floatTime = originalTime;
				backEnd.ori = backEnd.viewParms.world;
			}

			// we have to reset the shaderTime as well otherwise image animations on
			// the world (like water) continue with the wrong frame
			tess.shaderTime = backEnd.refdef.floatTime - tess.shader->timeOffset;

			// set up the dynamic lighting
			R_TransformDlights(1, dl, &backEnd.ori );
			tess.dlightUpdateParams = qtrue;

			vk_set_depthrange( depthRange );

			Com_Memcpy(vk_world.modelview_transform, backEnd.ori.modelViewMatrix, 64);
			vk_update_mvp(NULL);

			oldEntityNum = entityNum;
		}

		// add the triangles for this surface
		rb_surfaceTable[*litSurf->surface](litSurf->surface);
	}

	// draw the contents of the last shader batch
	if (oldShader != NULL) {
		RB_EndSurface();
	}

	backEnd.refdef.floatTime = originalTime;

	// go back to the world modelview matrix
	Com_Memcpy(vk_world.modelview_transform, backEnd.viewParms.world.modelViewMatrix, 64);
	//vk_update_mvp();

	vk_set_depthrange(DEPTH_RANGE_NORMAL);
}
#endif // USE_PMLIGHT

/*
=============
RE_StretchRaw

FIXME: not exactly backend
Stretches a raw 32 bit power of 2 bitmap image over the given screen rectangle.
Used for cinematics.
=============
*/
void RE_StretchRaw ( int x, int y, int w, int h, int cols, int rows, const byte *data, int client, qboolean dirty )
{
	int			i, j;
	int			start, end;

	if (!tr.registered) {
		return;
	}

	start = 0;
	if (r_speeds->integer) {
		start = ri.Milliseconds();
	}

	// make sure rows and cols are powers of 2
	for (i = 0; (1 << i) < cols; i++)
	{
		;
	}
	for (j = 0; (1 << j) < rows; j++)
	{
		;
	}

	if ((1 << i) != cols || (1 << j) != rows) {
		Com_Error(ERR_DROP, "Draw_StretchRaw: size not a power of 2: %i by %i", cols, rows);
	}

	RE_UploadCinematic( cols, rows, (byte*)data, client, dirty );

	if (r_speeds->integer) {
		end = ri.Milliseconds();
		ri.Printf(PRINT_ALL, "RE_UploadCinematic( %i, %i ): %i msec\n", cols, rows, end - start);
	}

	tr.cinematicShader->stages[0]->bundle[0].image[0] = tr.scratchImage[client];
	RE_StretchPic(x, y, w, h, 0.5f / cols, 0.5f / rows, 1.0f - 0.5f / cols, 1.0f - 0.5 / rows, tr.cinematicShader->index);
}

/*
=============
RB_SetColor

=============
*/
const void	*RB_SetColor( const void *data ) {
	const setColorCommand_t	*cmd;

	cmd = (const setColorCommand_t *)data;

	backEnd.color2D[0] = cmd->color[0] * 255;
	backEnd.color2D[1] = cmd->color[1] * 255;
	backEnd.color2D[2] = cmd->color[2] * 255;
	backEnd.color2D[3] = cmd->color[3] * 255;

	return (const void *)(cmd + 1);
}

/*
=============
RB_StretchPic
=============
*/
const void *RB_StretchPic ( const void *data ) {
	const stretchPicCommand_t	*cmd;
	shader_t *shader;

	cmd = (const stretchPicCommand_t *)data;

	shader = cmd->shader;
	if ( shader != tess.shader ) {
		RB_EndSurface();
		backEnd.currentEntity = &backEnd.entity2D;
		vk_set_2d(); // set correct shader time before RB_BeginSurface() on 3D->2D transition
		RB_BeginSurface( shader, 0 );
	}

#ifdef USE_VBO
	VBO_UnBind();
#endif

	vk_set_2d();

	if ( vk.bloomActive ) {
		vk_bloom();
	}

	RB_AddQuadStamp2( cmd->x, cmd->y, cmd->w, cmd->h, cmd->s1, cmd->t1,
		cmd->s2, cmd->t2, backEnd.color2D );

	return (const void *)(cmd + 1);
}

/*
=============
RB_DrawRotatePic
=============
*/
const void *RB_RotatePic ( const void *data )
{
	const rotatePicCommand_t	*cmd;
	shader_t *shader;

	cmd = (const rotatePicCommand_t *)data;

	shader = cmd->shader;

	// SP: no image check here (SP draws the rotated pic whatever its first stage is)
	{
		if ( shader != tess.shader ) {
			RB_EndSurface();
			backEnd.currentEntity = &backEnd.entity2D;
			vk_set_2d(); // set correct shader time before RB_BeginSurface() on 3D->2D transition
			RB_BeginSurface( shader, 0 );
		}

		vk_set_2d();

		RB_CHECKOVERFLOW( 4, 6 );
		int numVerts = tess.numVertexes;
		int numIndexes = tess.numIndexes;

		float angle = DEG2RAD( cmd-> a );
		float s = sinf( angle );
		float c = cosf( angle );

		matrix3_t m = {
			{ c, s, 0.0f },
			{ -s, c, 0.0f },
			{ cmd->x + cmd->w, cmd->y, 1.0f }
		};

		tess.numVertexes += 4;
		tess.numIndexes += 6;

		tess.indexes[ numIndexes + 0 ] = numVerts + 3;
		tess.indexes[ numIndexes + 1 ] = numVerts + 0;
		tess.indexes[ numIndexes + 2 ] = numVerts + 2;
		tess.indexes[ numIndexes + 3 ] = numVerts + 2;
		tess.indexes[ numIndexes + 4 ] = numVerts + 0;
		tess.indexes[ numIndexes + 5 ] = numVerts + 1;

		byteAlias_t *baDest = NULL, *baSource = (byteAlias_t *)&backEnd.color2D;
		baDest = (byteAlias_t *)&tess.vertexColors[numVerts + 0]; baDest->ui = baSource->ui;
		baDest = (byteAlias_t *)&tess.vertexColors[numVerts + 1]; baDest->ui = baSource->ui;
		baDest = (byteAlias_t *)&tess.vertexColors[numVerts + 2]; baDest->ui = baSource->ui;
		baDest = (byteAlias_t *)&tess.vertexColors[numVerts + 3]; baDest->ui = baSource->ui;

		tess.xyz[ numVerts + 0 ][0] = m[0][0] * (-cmd->w) + m[2][0];
		tess.xyz[ numVerts + 0 ][1] = m[0][1] * (-cmd->w) + m[2][1];
		tess.xyz[ numVerts + 0 ][2] = 0;

		tess.xyz[ numVerts + 1 ][0] = m[2][0];
		tess.xyz[ numVerts + 1 ][1] = m[2][1];
		tess.xyz[ numVerts + 1 ][2] = 0;

		tess.xyz[ numVerts + 2 ][0] = m[1][0] * (cmd->h) + m[2][0];
		tess.xyz[ numVerts + 2 ][1] = m[1][1] * (cmd->h) + m[2][1];
		tess.xyz[ numVerts + 2 ][2] = 0;

		tess.xyz[ numVerts + 3 ][0] = m[0][0] * (-cmd->w) + m[1][0] * (cmd->h) + m[2][0];
		tess.xyz[ numVerts + 3 ][1] = m[0][1] * (-cmd->w) + m[1][1] * (cmd->h) + m[2][1];
		tess.xyz[ numVerts + 3 ][2] = 0;

		tess.texCoords[0][ numVerts + 0 ][0] = cmd->s1;
		tess.texCoords[0][ numVerts + 0 ][1] = cmd->t1;
		tess.texCoords[0][ numVerts + 1 ][0] = cmd->s2;
		tess.texCoords[0][ numVerts + 1 ][1] = cmd->t1;
		tess.texCoords[0][ numVerts + 2 ][0] = cmd->s2;
		tess.texCoords[0][ numVerts + 2 ][1] = cmd->t2;
		tess.texCoords[0][ numVerts + 3 ][0] = cmd->s1;
		tess.texCoords[0][ numVerts + 3 ][1] = cmd->t2;

		return (const void *)(cmd + 1);

	}

	return (const void *)(cmd + 1);
}

/*
=============
RB_DrawRotatePic2
=============
*/
const void *RB_RotatePic2 ( const void *data )
{
	const rotatePicCommand_t	*cmd;
	shader_t *shader;

	cmd = (const rotatePicCommand_t *)data;

	shader = cmd->shader;

	// FIXME is this needed
	if ( shader->numUnfoggedPasses )
	{
		// SP: no image check here
		{
			if ( shader != tess.shader ) {
				RB_EndSurface();
				backEnd.currentEntity = &backEnd.entity2D;
				vk_set_2d(); // set correct shader time before RB_BeginSurface() on 3D->2D transition
				RB_BeginSurface( shader, 0 );
			}

			vk_set_2d();

			RB_CHECKOVERFLOW( 4, 6 );
			int numVerts = tess.numVertexes;
			int numIndexes = tess.numIndexes;

			float angle = DEG2RAD( cmd-> a );
			float s = sinf( angle );
			float c = cosf( angle );

			matrix3_t m = {
				{ c, s, 0.0f },
				{ -s, c, 0.0f },
				{ cmd->x, cmd->y, 1.0f }
			};

			tess.numVertexes += 4;
			tess.numIndexes += 6;

			tess.indexes[ numIndexes + 0 ] = numVerts + 3;
			tess.indexes[ numIndexes + 1 ] = numVerts + 0;
			tess.indexes[ numIndexes + 2 ] = numVerts + 2;
			tess.indexes[ numIndexes + 3 ] = numVerts + 2;
			tess.indexes[ numIndexes + 4 ] = numVerts + 0;
			tess.indexes[ numIndexes + 5 ] = numVerts + 1;

			byteAlias_t *baDest = NULL, *baSource = (byteAlias_t *)&backEnd.color2D;
			baDest = (byteAlias_t *)&tess.vertexColors[numVerts + 0]; baDest->ui = baSource->ui;
			baDest = (byteAlias_t *)&tess.vertexColors[numVerts + 1]; baDest->ui = baSource->ui;
			baDest = (byteAlias_t *)&tess.vertexColors[numVerts + 2]; baDest->ui = baSource->ui;
			baDest = (byteAlias_t *)&tess.vertexColors[numVerts + 3]; baDest->ui = baSource->ui;

			tess.xyz[ numVerts + 0 ][0] = m[0][0] * (-cmd->w * 0.5f) + m[1][0] * (-cmd->h * 0.5f) + m[2][0];
			tess.xyz[ numVerts + 0 ][1] = m[0][1] * (-cmd->w * 0.5f) + m[1][1] * (-cmd->h * 0.5f) + m[2][1];
			tess.xyz[ numVerts + 0 ][2] = 0;

			tess.xyz[ numVerts + 1 ][0] = m[0][0] * (cmd->w * 0.5f) + m[1][0] * (-cmd->h * 0.5f) + m[2][0];
			tess.xyz[ numVerts + 1 ][1] = m[0][1] * (cmd->w * 0.5f) + m[1][1] * (-cmd->h * 0.5f) + m[2][1];
			tess.xyz[ numVerts + 1 ][2] = 0;

			tess.xyz[ numVerts + 2 ][0] = m[0][0] * (cmd->w * 0.5f) + m[1][0] * (cmd->h * 0.5f) + m[2][0];
			tess.xyz[ numVerts + 2 ][1] = m[0][1] * (cmd->w * 0.5f) + m[1][1] * (cmd->h * 0.5f) + m[2][1];
			tess.xyz[ numVerts + 2 ][2] = 0;

			tess.xyz[ numVerts + 3 ][0] = m[0][0] * (-cmd->w * 0.5f) + m[1][0] * (cmd->h * 0.5f) + m[2][0];
			tess.xyz[ numVerts + 3 ][1] = m[0][1] * (-cmd->w * 0.5f) + m[1][1] * (cmd->h * 0.5f) + m[2][1];
			tess.xyz[ numVerts + 3 ][2] = 0;

			tess.texCoords[0][ numVerts + 0 ][0] = cmd->s1;
			tess.texCoords[0][ numVerts + 0 ][1] = cmd->t1;
			tess.texCoords[0][ numVerts + 1 ][0] = cmd->s2;
			tess.texCoords[0][ numVerts + 1 ][1] = cmd->t1;
			tess.texCoords[0][ numVerts + 2 ][0] = cmd->s2;
			tess.texCoords[0][ numVerts + 2 ][1] = cmd->t2;
			tess.texCoords[0][ numVerts + 3 ][0] = cmd->s1;
			tess.texCoords[0][ numVerts + 3 ][1] = cmd->t2;

			return (const void *)(cmd + 1);
		}
	}

	return (const void *)(cmd + 1);
}

/*
=============
RB_Scissor

SP: clip the following 2D drawing to a rectangle in window pixels (top-left origin);
x < 0 resets it to the full screen. Like GL's RB_SetGL2D, the 2D scissor is dropped
whenever a 3D view starts (RB_BeginDrawingView) and at the start of the frame (RB_DrawBuffer).
=============
*/
qboolean	rb_scissor2DActive = qfalse;
VkRect2D	rb_scissor2D;

const void *RB_Scissor ( const void *data )
{
	const scissorCommand_t	*cmd;
	VkRect2D				r;

	cmd = (const scissorCommand_t *)data;

	// finish the 2D drawing done with the previous scissor
	RB_EndSurface();

	vk_set_2d();

	if ( cmd->x >= 0 )
	{
		// window pixels -> render target pixels (the 2D viewport covers vk.renderWidth x vk.renderHeight)
		const float sx = glConfig.vidWidth > 0 ? (float)vk.renderWidth / (float)glConfig.vidWidth : 1.0f;
		const float sy = glConfig.vidHeight > 0 ? (float)vk.renderHeight / (float)glConfig.vidHeight : 1.0f;
		int x0 = (int)( cmd->x * sx );
		int y0 = (int)( cmd->y * sy );
		int x1 = (int)( ( cmd->x + cmd->w ) * sx );
		int y1 = (int)( ( cmd->y + cmd->h ) * sy );

		if ( x0 < 0 ) x0 = 0;
		if ( y0 < 0 ) y0 = 0;
		if ( x1 > (int)vk.renderWidth ) x1 = vk.renderWidth;
		if ( y1 > (int)vk.renderHeight ) y1 = vk.renderHeight;
		if ( x1 < x0 ) x1 = x0;
		if ( y1 < y0 ) y1 = y0;

		r.offset.x = x0;
		r.offset.y = y0;	// Vulkan's origin is top-left: no flip (GL used vidHeight - y - h)
		r.extent.width = x1 - x0;
		r.extent.height = y1 - y0;

		rb_scissor2D = r;
		rb_scissor2DActive = qtrue;
	}
	else
	{
		rb_scissor2DActive = qfalse;
		get_scissor_rect( &r );
	}

	// get_scissor_rect() (vk_init.cpp) returns rb_scissor2D when backEnd.projection2D && rb_scissor2DActive
	// apply it now; vk_update_depth_range() re-applies get_scissor_rect() when the depth range is
	// forced (3D->2D switch), so get_scissor_rect() must honour rb_scissor2D in 2D (see vk_init.cpp)
	qvkCmdSetScissor( vk.cmd->command_buffer, 0, 1, &r );
	vk.cmd->scissor_rect = r;

	return (const void *)(cmd + 1);
}

#ifdef USE_PMLIGHT
static void RB_LightingPass( void )
{
	dlight_t* dl;
	int	i;

#ifdef USE_VBO
	//VBO_Flush();
	//tess.allowVBO = qfalse; // for now
#endif

	tess.dlightPass = qtrue;

	for (i = 0; i < backEnd.viewParms.num_dlights; i++)
	{
		dl = &backEnd.viewParms.dlights[i];
		if (dl->head)
		{
			tess.light = dl;
			RB_RenderLitSurfList(dl);
		}
	}

	tess.dlightPass = qfalse;

	backEnd.viewParms.num_dlights = 0;
}
#endif

/*
** vk_ssr_sprites: the glowing sprites of the view that its screen-space reflections show (r_ssrSprites, ssr.frag).
** Sprites, lines and saber blades with an additive shader: blaster bolts, sparks, fire, glows. Blended, they write no
** depth, so the screen's reflection cannot find them where they are; ssr.frag traces its ray past each of them
** instead, as a ball (a sprite), a capsule (a blade) or a line with its texture stretched along it (a bolt), in the
** colour it is drawn with. The SSR_MAX_SPRITES brightest, biggest and nearest
*/
static void vk_ssr_sprites( vkUniformCamera_t *uniform, const trRefdef_t *refdef, const viewParms_t *viewParms )
{
	float	score[SSR_MAX_SPRITES];
	int		count = 0;
	int		i, k;

	uniform->ssrSpriteParams[0] = 0.0f;
	if ( !r_ssr->integer || r_ssrSprites->value <= 0.0f || viewParms->ssrCubeFace || viewParms->portalView
		|| ( refdef->rdflags & RDF_NOWORLDMODEL ) )
		return;

	for ( i = 0; i < refdef->num_entities; i++ ) {
		const refEntity_t	*e = &refdef->entities[i].e;
		const shader_t		*sh;
		const shaderStage_t	*st;
		const image_t		*image;
		vec3_t				a, b, rgb, mid;
		float				radius, kind, dist, bright, s;
		int					slot;

		if ( e->reType != RT_SPRITE && e->reType != RT_LINE && e->reType != RT_SABER_GLOW )
			continue;
		if ( e->renderfx & ( RF_FIRST_PERSON | RF_DEPTHHACK ) )	// the view weapon's
			continue;
		radius = e->radius;
		if ( radius <= 0.0f || radius > 64.0f )	// a flash over the whole view, not a thing in the room
			continue;

		sh = R_GetShaderByHandle( e->customShader );
		if ( !sh || sh == tr.defaultShader || !sh->stages[0] || !sh->stages[0]->active )
			continue;
		st = sh->stages[0];
		if ( ( st->stateBits & GLS_DSTBLEND_BITS ) != GLS_DSTBLEND_ONE )	// added: it glows
			continue;

		// its colour: the entity's, where the stage takes it from there, in the hue of the texture
		switch ( st->bundle[0].rgbGen ) {
		case CGEN_ENTITY:
		case CGEN_EXACT_VERTEX:
		case CGEN_VERTEX:
			VectorSet( rgb, e->shaderRGBA[0] / 255.0f, e->shaderRGBA[1] / 255.0f, e->shaderRGBA[2] / 255.0f );
			break;
		case CGEN_CONST:
			VectorSet( rgb, st->bundle[0].constantColor[0] / 255.0f, st->bundle[0].constantColor[1] / 255.0f,
				st->bundle[0].constantColor[2] / 255.0f );
			break;
		default:
			VectorSet( rgb, 1.0f, 1.0f, 1.0f );
			break;
		}
		if ( ( st->stateBits & GLS_SRCBLEND_BITS ) == GLS_SRCBLEND_SRC_ALPHA
			&& ( st->bundle[0].alphaGen == AGEN_ENTITY || st->bundle[0].alphaGen == AGEN_VERTEX ) )
			VectorScale( rgb, e->shaderRGBA[3] / 255.0f, rgb );
		image = st->bundle[0].image[0];
		if ( image ) {
			const float m = MAX( image->avgColor[0], MAX( image->avgColor[1], image->avgColor[2] ) );
			if ( m > 0.01f ) {
				rgb[0] *= image->avgColor[0] / m;
				rgb[1] *= image->avgColor[1] / m;
				rgb[2] *= image->avgColor[2] / m;
			}
		}
		bright = MAX( rgb[0], MAX( rgb[1], rgb[2] ) );
		if ( bright < 0.02f )
			continue;

		VectorCopy( e->origin, a );
		kind = 0.0f;
		if ( e->reType == RT_LINE ) {
			VectorCopy( e->oldorigin, b );
			kind = 1.0f;
		} else if ( e->reType == RT_SABER_GLOW ) {
			VectorMA( a, e->saberLength, e->axis[0], b );
		} else {
			VectorCopy( a, b );
		}

		VectorAdd( a, b, mid );
		VectorScale( mid, 0.5f, mid );
		dist = Distance( mid, refdef->vieworg );
		if ( dist > 4096.0f )
			continue;

		s = bright * ( radius + 0.25f * Distance( a, b ) ) / MAX( dist, 64.0f );
		if ( count < SSR_MAX_SPRITES ) {
			slot = count++;
		} else {
			slot = 0;
			for ( k = 1; k < SSR_MAX_SPRITES; k++ )
				if ( score[k] < score[slot] )
					slot = k;
			if ( score[slot] >= s )
				continue;
		}
		score[slot] = s;

		VectorCopy( a, uniform->ssrSprites[slot * 3 + 0] );
		uniform->ssrSprites[slot * 3 + 0][3] = radius;
		VectorCopy( b, uniform->ssrSprites[slot * 3 + 1] );
		uniform->ssrSprites[slot * 3 + 1][3] = kind;
		VectorCopy( rgb, uniform->ssrSprites[slot * 3 + 2] );
		uniform->ssrSprites[slot * 3 + 2][3] = 0.0f;
	}

	uniform->ssrSpriteParams[0] = (float)count;
	uniform->ssrSpriteParams[1] = Com_Clamp( 0.0f, 4.0f, r_ssrSprites->value );
}

static void vk_update_camera_constants( const trRefdef_t *refdef, const viewParms_t *viewParms )
{
	// set
	vkUniformCamera_t uniform = {};

	Com_Memcpy( uniform.viewOrigin, refdef->vieworg, sizeof( vec3_t) );
	uniform.viewOrigin[3] = refdef->floatTime;

	// environment mapping (tcGen environment), read by gen_frag.tmpl with USE_ENV
	uniform.envParams[0] = r_envPerPixel->integer ? 1.0f : 0.0f;
	uniform.envParams[1] = Com_Clamp( 0.0f, 1.0f, r_envFresnel->value );
	uniform.envParams[2] = Com_Clamp( 0.0f, 8.0f, r_envStrength->value );
	uniform.envParams[3] = 1.0f; // the values above are set

	// screen-space reflections (ssr.frag): the same world -> clip transform as get_mvp_transform() for the world
	if ( r_ssr->modified ) {
		r_ssr->modified = qfalse;
		if ( r_ssr->integer && !vk.ssrActive )
			ri.Printf( PRINT_WARNING, "r_ssr: screen-space reflections need r_fbo 1 and r_ext_multisample 0, then vid_restart\n" );
	}
	{
		float proj[16];

		Com_Memcpy( proj, viewParms->projectionMatrix, sizeof( proj ) );
		proj[5] = -proj[5];
		myGlMultMatrix( viewParms->world.modelViewMatrix, proj, uniform.ssrViewProj );

		uniform.ssrParams[0] = Com_Clamp( 0.0f, 4.0f, r_ssrStrength->value );
		uniform.ssrParams[1] = viewParms->projectionMatrix[10];
		uniform.ssrParams[2] = viewParms->projectionMatrix[14];
		uniform.ssrParams[3] = (float)r_ssr->integer;	// 2, 3: show the color or depth copy (ssr.frag)
	}

	uniform.ssrCubeParams[3] = fabsf( viewParms->projectionMatrix[5] ) * 0.5f;	// ssr.frag's blur

	vk_ssr_sprites( &uniform, refdef, viewParms );

	// the cube map to fall back to (r_ssrCube): only a recent one, from near here
	if ( vk.ssrCubeActive && r_ssrCube->integer > 0 && vk.ssrCube.read >= 0 && !viewParms->ssrCubeFace ) {
		const int c = vk.ssrCube.read;
		const int faces = MIN( r_ssrCube->integer, 6 );
		const int maxAge = 2 * ( ( 6 + faces - 1 ) / faces ) + 2;

		if ( tr.frameCount - vk.ssrCube.readFrame <= maxAge
			&& DistanceSquared( vk.ssrCube.origin[c], refdef->vieworg ) < 512.0f * 512.0f ) {
			VectorCopy( vk.ssrCube.origin[c], uniform.ssrCubeOrigin );
			uniform.ssrCubeOrigin[3] = 1.0f;
			uniform.ssrCubeParams[0] = vk.ssrCube.proj10[c];
			uniform.ssrCubeParams[1] = vk.ssrCube.proj14[c];
			uniform.ssrCubeParams[2] = (float)vk.ssrCube.size;
		}
	}

	/*
	const float* p = viewParms->projectionMatrix;
	float proj[16];
	Com_Memcpy(proj, p, 64);

	proj[5] = -p[5];
	//myGlMultMatrix(vk_world.modelview_transform, proj, uniform.mvp);
	myGlMultMatrix(viewParms->world.modelViewMatrix, proj, uniform.mvp);
	*/

	vk.cmd->camera_ubo_offset = vk_append_uniform( &uniform, sizeof(uniform), vk.uniform_camera_item_size );
}

static void vk_update_entity_light_constants( vkUniformEntity_t &uniform, const trRefEntity_t *refEntity ) 
{
	static const float normalizeFactor = 1.0f / 255.0f;

	VectorScale(refEntity->ambientLight, normalizeFactor, uniform.ambientLight);
	VectorScale(refEntity->directedLight, normalizeFactor, uniform.directedLight);
	VectorCopy(refEntity->lightDir, uniform.localLightOrigin);

	uniform.localLightOrigin[3] = 0.0f;
}

static void vk_update_entity_matrix_constants( vkUniformEntity_t &uniform, const trRefEntity_t *refEntity ) 
{
	orientationr_t ori;

	// backend ref cant be right
	/*if ( refEntity == &tr.worldEntity ) {
		ori = backEnd.viewParms.world;
		Matrix16Identity( uniform.modelMatrix );
	}else{
		R_RotateForEntity( refEntity, &backEnd.viewParms, &ori );
		Matrix16Copy( ori.modelMatrix, uniform.modelMatrix );
	}*/

	R_RotateForEntity(refEntity, &backEnd.viewParms, &ori);
	Matrix16Copy(ori.modelMatrix, uniform.modelMatrix);
	VectorCopy(ori.viewOrigin, uniform.localViewOrigin);

	Com_Memcpy( &uniform.localViewOrigin, ori.viewOrigin, sizeof( vec3_t) );
	uniform.localViewOrigin[3] = 0.0f;
}

static void vk_update_entity_constants( const trRefdef_t *refdef ) {
	uint32_t i;
	Com_Memset( vk.cmd->entity_ubo_offset, 0, sizeof(vk.cmd->entity_ubo_offset) );

	for ( i = 0; i < refdef->num_entities; i++ ) {
		trRefEntity_t *ent = &refdef->entities[i];

		R_SetupEntityLighting( refdef, ent );

		vkUniformEntity_t uniform = {};
		vk_update_entity_light_constants( uniform, ent );
		vk_update_entity_matrix_constants( uniform, ent );

		vk.cmd->entity_ubo_offset[i] = vk_append_uniform( &uniform, sizeof(uniform), vk.uniform_entity_item_size );
	}

	const trRefEntity_t *ent = &tr.worldEntity;
	vkUniformEntity_t uniform = {};
	vk_update_entity_light_constants( uniform, ent );
	vk_update_entity_matrix_constants( uniform, ent );

	vk.cmd->entity_ubo_offset[REFENTITYNUM_WORLD] = vk_append_uniform( &uniform, sizeof(uniform), vk.uniform_entity_item_size );
}

static void vk_update_ghoul2_constants( const trRefdef_t *refdef ) {
	uint32_t i;

	if ( !vk.vboGhoul2Active )
		return;

	for ( i = 0; i < refdef->num_entities; i++ )
	{
		const trRefEntity_t *ent = &refdef->entities[i];
		if (ent->e.reType != RT_MODEL)
			continue;

		model_t *model = R_GetModelByHandle(ent->e.hModel);
		if (!model)
			continue;

		switch (model->type)
		{
		case MOD_MDXM:
		case MOD_BAD:
		{
			// Transform Bones and upload them
			RB_TransformBones( ent, refdef );
		}
		break;

		default:
			break;
		}
	}

}

static void vk_update_fog_constants(const trRefdef_t* refdef)
{
	uint32_t i;
	size_t size;
	vkUniformFog_t uniform = {};

	uniform.num_fogs = tr.world ? ( tr.world->numfogs - 1 ) : 0;

	size = sizeof(vec4_t);

	for ( i = 0; i < MIN(uniform.num_fogs, 16); ++i )
	{
		const fog_t *fog = tr.world->fogs + i + 1;
		vkUniformFogEntry_t *fogData = uniform.fogs + i;

		VectorCopy4( fog->surface, fogData->plane );
		VectorCopy4( fog->color, fogData->color );
		fogData->depthToOpaque = sqrtf(-logf(1.0f / 255.0f)) / fog->parms.depthForOpaque;
		fogData->hasPlane = fog->hasSurface;
	}

	size += (i * sizeof(vkUniformFogEntry_t));

	vk.cmd->fogs_ubo_offset = vk_append_uniform( &uniform, size, vk.uniform_fogs_item_size );
}

static void RB_UpdateUniformConstants( const trRefdef_t *refdef, const viewParms_t *viewParms ) 
{
	vk_update_camera_constants( refdef, viewParms );

	if ( vk.vboGhoul2Active ) 
	{
		vk_update_entity_constants( refdef );
		vk_update_ghoul2_constants( refdef );
	}

	vk_update_fog_constants( refdef );
}

/*
=============
RB_ReflectionPass

screen-space reflections (r_ssr): the reflective world surfaces among drawSurfs[0..numDrawSurfs) are drawn
again by ssr.frag, over what has been drawn, from a copy of its color and depth. opaque: the opaque ones,
else the blended ones and, if not done yet, the opaque ones. The main surfaces go on in the render pass it leaves.
=============
*/
static void RB_ReflectionPass( qboolean opaque, drawSurf_t *drawSurfs, int numDrawSurfs )
{
	vk_end_render_pass();

	vk_refraction_extract();
	vk_ssr_depth_copy();

	backEnd.reflectionFill = qtrue;
	backEnd.reflectionOpaque = opaque;
	vk_begin_post_refraction_extract_render_pass();
	// the refraction render pass is compatible with the main one (only load/store ops differ):
	// keep the main index, so the surfaces drawn after this use the main pipelines, not new variants
	vk.renderPassIndex = RENDER_PASS_MAIN;

	RB_RenderDrawSurfListInternal( drawSurfs, NULL, numDrawSurfs, qfalse );

	backEnd.reflectionFill = qfalse;
	backEnd.reflectionOpaqueDone = qtrue; // either way, the opaque ones are done now
}

/*
=============
RB_DrawSsrCubeFace

a face of the reflection cube map (r_ssrCube, R_RenderSsrCubeFaces): the surfaces alone, into the cube,
then back to the main pass where it was, with the view before it (the world effects after it draw with that)
=============
*/
static void RB_DrawSsrCubeFace( const drawSurfsCommand_t *cmd )
{
	const int face = cmd->viewParms.ssrCubeFace - 1;
	trRefdef_t savedRefdef;
	viewParms_t savedViewParms;
	orientationr_t savedOri;
	uint32_t savedCameraOffset;

	if ( !vk.ssrCubeActive || vk.ssrCube.memory == VK_NULL_HANDLE || vk.renderPassIndex == RENDER_PASS_SCREENMAP )
		return;

	savedRefdef = backEnd.refdef;
	savedViewParms = backEnd.viewParms;
	savedOri = backEnd.ori;
	savedCameraOffset = vk.cmd->camera_ubo_offset;

	backEnd.refdef = cmd->refdef;
	backEnd.viewParms = cmd->viewParms;

	backEnd.hasGlowSurfaces = qfalse;
	backEnd.isGlowPass = qfalse;
	backEnd.hasRefractionSurfaces = qfalse;
	backEnd.hasReflectionOpaque = qfalse;
	backEnd.hasReflectionBlend = qfalse;
	backEnd.reflectionOpaqueDone = qfalse;

#ifdef USE_VBO
	VBO_UnBind();
#endif

	vk_end_render_pass();
	vk_ssr_cube_begin_face( face );

	RB_UpdateUniformConstants( &backEnd.refdef, &backEnd.viewParms );
	RB_BeginDrawingView();
	RB_RenderDrawSurfList( cmd->drawSurfs, cmd->numDrawSurfs );
	RB_EndSurface();

#ifdef USE_VBO
	VBO_UnBind();
#endif

	vk_end_render_pass();
	vk_ssr_cube_end_face( face, backEnd.viewParms.ori.origin,
		backEnd.viewParms.projectionMatrix[10], backEnd.viewParms.projectionMatrix[14] );

	// on with the main pass, keeping what it has (as after the refraction copy)
	vk_begin_post_refraction_extract_render_pass();
	vk.renderPassIndex = RENDER_PASS_MAIN;

	backEnd.refdef = savedRefdef;
	backEnd.viewParms = savedViewParms;
	backEnd.ori = savedOri;
	if ( savedCameraOffset != vk.cmd->camera_ubo_offset ) {
		// the uniforms of the view before (camera, entities, fogs), again
		RB_UpdateUniformConstants( &backEnd.refdef, &backEnd.viewParms );
	}

	backEnd.hasGlowSurfaces = qfalse;
	backEnd.hasRefractionSurfaces = qfalse;
	backEnd.hasReflectionOpaque = qfalse;
	backEnd.hasReflectionBlend = qfalse;
}

/*
=============
RB_DrawSurfs

=============
*/
const void	*RB_DrawSurfs( const void *data ) {
	const drawSurfsCommand_t	*cmd;

	RB_EndSurface(); // finish any 2D drawing if needed

	cmd = (const drawSurfsCommand_t *)data;

	if ( cmd->viewParms.ssrCubeFace ) {
		RB_DrawSsrCubeFace( cmd );
		return (const void *)( cmd + 1 );
	}

	backEnd.refdef = cmd->refdef;
	backEnd.viewParms = cmd->viewParms;

	backEnd.hasGlowSurfaces = qfalse;
	backEnd.isGlowPass = qfalse;
	backEnd.aoDone = qfalse;

	backEnd.hasRefractionSurfaces = qfalse;
	backEnd.hasReflectionOpaque = qfalse;
	backEnd.hasReflectionBlend = qfalse;
	backEnd.reflectionOpaqueDone = qfalse;

#ifdef USE_VBO
	VBO_UnBind();
#endif

	RB_UpdateUniformConstants( &backEnd.refdef, &backEnd.viewParms );

	// clear the z buffer, set the modelview, etc
	RB_BeginDrawingView();

	RB_RenderDrawSurfList( cmd->drawSurfs, cmd->numDrawSurfs );

#ifdef USE_VBO
	VBO_UnBind();
#endif

	if ( r_drawSun->integer ) {
		RB_DrawSun( 0.1f, tr.sunShader );
	}

#ifndef USE_VANILLA_SHADOWFINISH
	RB_ShadowFinish();
#endif

	RB_RenderFlares();

#ifdef USE_PMLIGHT
	if ( backEnd.refdef.numLitSurfs ) {
		RB_BeginDrawingLitSurfs();
		RB_LightingPass();
	}
#endif

	// draw main system development information (surface outlines, etc)
	R_DebugGraphics();
	vk_ddgi_debug_draw();

	if ( cmd->refdef.switchRenderPass ) {
		vk_end_render_pass();
		vk_begin_main_render_pass();
		backEnd.screenMapDone = qtrue;
	}

	// ambient occlusion, when no surface past the opaque sorts came to trigger it (nothing blended in this view)
	if ( !backEnd.aoDone && vk_ao_allowed() ) {
		backEnd.aoDone = qtrue;
		vk_end_render_pass();
		vk_ambient_occlusion();
	}

	// screen-space reflections (r_ssr) still to do: on blended surfaces, and on opaque ones when nothing
	// came after the opaque sorts; before refraction, which then sees them
	if ( ( backEnd.hasReflectionBlend || ( backEnd.hasReflectionOpaque && !backEnd.reflectionOpaqueDone ) )
		&& RB_ReflectionAllowed() ) {
		RB_ReflectionPass( qfalse, cmd->drawSurfs, cmd->numDrawSurfs );
	}

	// refraction / distortion pass
	if ( backEnd.hasRefractionSurfaces ) {
		vk_end_render_pass();
	
		// extract/copy offscreen color attachment to make it usable as input
		vk_refraction_extract();

		backEnd.refractionFill = qtrue;	
		vk_begin_post_refraction_extract_render_pass();

		RB_RenderDrawSurfList( cmd->drawSurfs, cmd->numDrawSurfs );
		backEnd.refractionFill = qfalse;
	}

	// checked in previous RB_RenderDrawSurfList() if there is at least one glowing surface
	if ( vk.dglowActive && !( backEnd.refdef.rdflags & RDF_NOWORLDMODEL ) && backEnd.hasGlowSurfaces )
	{
		vk_end_render_pass();

		backEnd.isGlowPass = qtrue;
		vk_begin_dglow_extract_render_pass();

		RB_RenderDrawSurfList( cmd->drawSurfs, cmd->numDrawSurfs );

		vk_begin_dglow_blur();
		backEnd.isGlowPass = qfalse;
	}

	//TODO Maybe check for rdf_noworld stuff but q3mme has full 3d ui
	backEnd.doneSurfaces = qtrue; // for bloom

	return (const void*)(cmd + 1);
}

/*
=============
RB_DrawBuffer

=============
*/
const void	*RB_DrawBuffer( const void *data ) {
	const drawBufferCommand_t	*cmd;

	cmd = (const drawBufferCommand_t *)data;

	vk_begin_frame();

	vk_set_depthrange(DEPTH_RANGE_NORMAL);

	// force depth range and viewport/scissor updates
	vk.cmd->depth_range = DEPTH_RANGE_COUNT;

	rb_scissor2DActive = qfalse;

	// SP: LA goggles / global fog / r_clear clears (the depth buffer is cleared per view)
	if ( vk.clearAttachment ) {
		vec4_t		color = { 1, 0, 0.5, 1 };	// default q3 pink
		qboolean	doClear = qtrue;

		if ( !( backEnd.refdef.rdflags & RDF_NOWORLDMODEL ) && tr.world && ( tr.refdef.rdflags & RDF_doLAGoggles ) )
		{
			const fog_t		*fog = &tr.world->fogs[tr.world->numfogs];

			VectorCopy( fog->parms.color, color );
		}
		else if ( !( backEnd.refdef.rdflags & RDF_NOWORLDMODEL ) && tr.world && tr.world->globalFog != -1 && tr.sceneCount )//don't clear during menus, wait for real scene
		{
			const fog_t		*fog = &tr.world->fogs[tr.world->globalFog];

			VectorCopy( fog->parms.color, color );
		}
		else if ( r_clear->integer )
		{	// clear screen for debugging
			int i = r_clear->integer;
			if ( i == 42 ) {
				i = Q_irand( 0, 8 );
			}
			switch ( i )
			{
			default:
				VectorSet( color, 1.0f, 0.0f, 0.5f );	// default q3 pink
				break;
			case 1:
				VectorSet( color, 1.0f, 0.0f, 0.0f );	//red
				break;
			case 2:
				VectorSet( color, 0.0f, 1.0f, 0.0f );	//green
				break;
			case 3:
				VectorSet( color, 1.0f, 1.0f, 0.0f );	//yellow
				break;
			case 4:
				VectorSet( color, 0.0f, 0.0f, 1.0f );	//blue
				break;
			case 5:
				VectorSet( color, 0.0f, 1.0f, 1.0f );	//cyan
				break;
			case 6:
				VectorSet( color, 1.0f, 0.0f, 1.0f );	//magenta
				break;
			case 7:
				VectorSet( color, 1.0f, 1.0f, 1.0f );	//white
				break;
			case 8:
				VectorSet( color, 0.0f, 0.0f, 0.0f );	//black
				break;
			}
		}
		else
		{
			doClear = qfalse;
		}

		if ( doClear ) {
			color[3] = 1.0f;
			backEnd.projection2D = qtrue; // to ensure we have viewport that occupies entire window
			vk_clear_color_attachments( color );
			backEnd.projection2D = qfalse;
		}
	}
	return (const void *)(cmd + 1);
}

/*
=============
RB_StreamFrame

Coop bot dashboard: every r_streamMsec the finished frame is written as a JPEG to the
file named by r_streamFile (written to <file>.tmp, then renamed, so a reader never sees half a frame).
Off unless r_streamFile is set.

Vulkan: RB_StreamFrameDue() runs before vk_end_frame() and, when a frame is due, sets a
backEnd.screenshotMask bit so that vk_end_frame() renders the dedicated capture image too
(it exists with r_ext_supersample); RB_StreamFrame() then reads the frame back with
vk_read_pixels() after the submit and before vk_present_frame(), like the screenshots.
=============
*/
#ifndef SCREENSHOT_STREAM
#define SCREENSHOT_STREAM	( 1 << 4 )	// not in tr_local.h's SCREENSHOT_* enum: r_streamFile frame
#endif

static cvar_t	*r_streamFile, *r_streamMsec, *r_streamQuality;
static int		rb_streamNextTime;
static qboolean	rb_streamDue;

static void RB_StreamFrameDue( void ) {
	if ( !r_streamFile ) {
		r_streamFile = ri.Cvar_Get( "r_streamFile", "", 0 );
		r_streamMsec = ri.Cvar_Get( "r_streamMsec", "200", 0 );
		r_streamQuality = ri.Cvar_Get( "r_streamQuality", "60", 0 );
	}
	rb_streamDue = qfalse;
	if ( !r_streamFile->string[0] ) {
		return;
	}
	const int now = ri.Milliseconds();
	if ( now < rb_streamNextTime ) {
		return;
	}
	rb_streamNextTime = now + ( r_streamMsec->integer > 20 ? r_streamMsec->integer : 20 );
	rb_streamDue = qtrue;
	backEnd.screenshotMask |= SCREENSHOT_STREAM;	// makes vk_end_frame() fill the capture image
}

static void RB_StreamFrame( void ) {
	if ( !rb_streamDue ) {
		return;
	}
	rb_streamDue = qfalse;
	backEnd.screenshotMask &= ~SCREENSHOT_STREAM;

	if ( !vk.cmd->waitForFence ) {
		return;	// nothing was submitted this frame
	}

	const int width = gls.captureWidth, height = gls.captureHeight;
	if ( width <= 0 || height <= 0 ) {
		return;
	}
	// vk_read_pixels() writes packed RGB rows (no padding), bottom row first like glReadPixels
	byte *pixels = (byte *)R_Malloc( width * height * 4, TAG_TEMP_WORKSPACE, qfalse );
	vk_read_pixels( pixels, width, height );

	const int bufSize = width * height * 3 + 4096;
	byte *jpg = (byte *)R_Malloc( bufSize, TAG_TEMP_WORKSPACE, qfalse );
	const size_t len = RE_SaveJPGToBuffer( jpg, bufSize, r_streamQuality->integer, width, height, pixels, 0, false );

	char tmpName[MAX_OSPATH];
	Com_sprintf( tmpName, sizeof( tmpName ), "%s.tmp", r_streamFile->string );
	FILE *f = fopen( tmpName, "wb" );
	if ( f ) {
		fwrite( jpg, 1, len, f );
		fclose( f );
		rename( tmpName, r_streamFile->string );
	}
	R_Free( jpg );
	R_Free( pixels );
}

/*
=============
RB_SwapBuffers

=============
*/
const void	*RB_SwapBuffers( const void *data ) {
	const swapBuffersCommand_t	*cmd;

	// finish any 2D drawing if needed
	RB_EndSurface();

	// SP: no ResetGhoul2RenderableSurfaceHeap() here, SP's tr_ghoul2.cpp AllocRS() is a ring buffer

	// texture swapping test
	if ( r_showImages->integer ) {
		RB_ShowImages(tr.images.items, tr.images.count);
	}

	cmd = (const swapBuffersCommand_t *)data;

	tr.needScreenMap = 0;

	RB_StreamFrameDue();

	vk_end_frame();

	if ( backEnd.doneSurfaces && !glState.finishCalled ) {
		vk_queue_wait_idle();
	}

	RB_StreamFrame();

	if (backEnd.screenshotMask && vk.cmd->waitForFence) {
		if (backEnd.screenshotMask & SCREENSHOT_TGA && backEnd.screenshotTGA[0]) {
			R_TakeScreenshot(0, 0, gls.captureWidth, gls.captureHeight, backEnd.screenshotTGA);
			if (!backEnd.screenShotTGAsilent) {
				ri.Printf(PRINT_ALL, "Wrote %s\n", backEnd.screenshotTGA);
			}
		}
		if (backEnd.screenshotMask & SCREENSHOT_JPG && backEnd.screenshotJPG[0]) {
			R_TakeScreenshotJPEG(0, 0, gls.captureWidth, gls.captureHeight, backEnd.screenshotJPG);
			if (!backEnd.screenShotJPGsilent) {
				ri.Printf(PRINT_ALL, "Wrote %s\n", backEnd.screenshotJPG);
			}
		}
		if (backEnd.screenshotMask & SCREENSHOT_PNG && backEnd.screenshotPNG[0]) {
			R_TakeScreenshotPNG(0, 0, gls.captureWidth, gls.captureHeight, backEnd.screenshotPNG);
			if (!backEnd.screenShotPNGsilent) {
				ri.Printf(PRINT_ALL, "Wrote %s\n", backEnd.screenshotPNG);
			}
		}
		// SP: no SCREENSHOT_AVI / RB_TakeVideoFrameCmd (SP has no video capture in its refexport)

		backEnd.screenshotJPG[0] = '\0';
		backEnd.screenshotTGA[0] = '\0';
		backEnd.screenshotPNG[0] = '\0';
		backEnd.screenshotMask = 0;
	}

	vk_present_frame();

	backEnd.projection2D = qfalse;
	backEnd.doneSurfaces = qfalse;
	backEnd.doneBloom = qfalse;
	//backEnd.drawConsole = qfalse;

	return (const void *)(cmd + 1);
}

const void	*RB_WorldEffects( const void *data )
{
	const setModeCommand_t	*cmd;	// SP: RE_RenderWorldEffects queues a setModeCommand_t

	cmd = (const setModeCommand_t *)data;

	// Always flush the tess buffer
	if ( tess.shader && tess.numIndexes )
		RB_EndSurface();

	RB_RenderWorldEffects();

	if ( tess.shader )
		RB_BeginSurface( tess.shader, tess.fogNum );

	return (const void *)(cmd + 1);
}

/*
=============
RB_ClearColor
=============
*/
static const void *RB_ClearColor( const void *data )
{
	const clearColorCommand_t* cmd = (const clearColorCommand_t*)data;

	backEnd.projection2D = qtrue;

	if ( r_fastsky->integer )
		vk_clear_color_attachments( (float*)tr.clearColor );
	else if ( tr.world && tr.world->globalFog != -1 )
		vk_clear_color_attachments( (float*)tr.world->fogs[tr.world->globalFog].color );

	backEnd.projection2D = qfalse;

	return (const void*)(cmd + 1);
}

/*
====================
RB_ExecuteRenderCommands
====================
*/
void RB_ExecuteRenderCommands( const void *data ) {
	int		t1, t2;

	t1 = ri.Milliseconds();

	while ( 1 ) {
		data = PADP(data, sizeof(void *));

		switch ( *(const int *)data ) {
		case RC_SET_COLOR:
			data = RB_SetColor( data );
			break;
		case RC_STRETCH_PIC:
			data = RB_StretchPic( data );
			break;
		case RC_ROTATE_PIC:
			data = RB_RotatePic( data );
			break;
		case RC_ROTATE_PIC2:
			data = RB_RotatePic2( data );
			break;
		case RC_SCISSOR:
			data = RB_Scissor( data );
			break;
		case RC_DRAW_SURFS:
			data = RB_DrawSurfs( data );
			break;
		case RC_DRAW_BUFFER:
			data = RB_DrawBuffer( data );
			break;
		case RC_SWAP_BUFFERS:
			data = RB_SwapBuffers( data );
			break;
		case RC_WORLD_EFFECTS:
			data = RB_WorldEffects( data );
			break;
		case RC_CLEARCOLOR:
			data = RB_ClearColor(data);
			break;
		case RC_END_OF_LIST:
		default:
			// stop rendering
			vk_end_frame();
			t2 = ri.Milliseconds();
			backEnd.pc.msec = t2 - t1;
			return;
		}
	}

}
