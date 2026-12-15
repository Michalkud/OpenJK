/*
===========================================================================
DDGI (r_ddgi): the lightmaps lit at run time instead of the baked ones.

- Direct light: the map's light entities (point, linear, spot), q3map_surfacelight
  surfaces (as points, like q3map subdivides them) and a q3map_sun, each with a
  shadow ray (ray queries against the world), per lightmap texel. Computed once,
  again when r_ddgiScale / r_ddgiAreaScale change.
- Indirect light: a grid of irradiance probes (Dynamic Diffuse Global Illumination,
  Majercik et al. 2019). Each frame r_ddgiProbes probes cast rays; a hit gives
  back the hit surface's albedo times its direct light (from the texels above)
  plus the probes' own irradiance there (more bounces over time). Probes keep
  irradiance and distance moments in octahedral tiles; the distance moments stop
  light leaking through walls.
- The lightmap texels get direct + indirect and are copied into the lightmap
  images, so every shader that uses a lightmap shows it without changes.

The world's geometry comes from the bsp lumps (patches tessellated here), not from
the renderer's surfaces, whose tessellation depends on the LOD. Doors and other
brush models are not in the acceleration structure; their lightmap texels are lit
where the bsp has them.
===========================================================================
*/

#include "tr_local.h"

#include "shaders/spirv/ddgi_direct.h"
#include "shaders/spirv/ddgi_trace.h"
#include "shaders/spirv/ddgi_blend.h"
#include "shaders/spirv/ddgi_blend_dist.h"
#include "shaders/spirv/ddgi_lightmap.h"

#include <vector>
#include <string>

#define DDGI_LM_SIZE		128
#define DDGI_RAYS			128
#define DDGI_MAX_PROBES		32768
#define DDGI_MAX_LIGHTS		32768
#define DDGI_CELL_SIZE		256.0f
#define DDGI_PATCH_TESS		8
#define DDGI_IRR_TILE		8
#define DDGI_DIST_TILE		16
#define DDGI_DIRECT_SLICE	32768	// texels of direct light per frame
#define DDGI_TEXEL_EXACT	0		// the pixel's centre is on its polygon
#define DDGI_TEXEL_EDGE		1		// within a pixel of it: lit on the polygon's plane (or the nearest point of a curve)
#define DDGI_TEXEL_SOLID	2		// within a pixel, its plane point in solid: the nearest point, darkened
#define DDGI_TEXEL_GUTTER	3		// no polygon of its own: a neighbour's texel (never sampled)
#define DDGI_BINDINGS		21
#define DDGI_TS				6		// timestamps per frame: start, trace, irradiance, distance, lightmap, end

typedef struct {
	VkBuffer		buffer;
	VkDeviceMemory	memory;
	VkDeviceSize	size;
} ddgiBuffer_t;

typedef struct {
	float	rot[3][4];
	uint32_t frame;
	uint32_t probeOffset;
	uint32_t probeCount;
	uint32_t mode;
	float	hysteresis;
	float	pointScale;
	float	areaScale;
	float	sky;
	float	indirect;
	float	normalBias;
	float	viewBias;
	uint32_t texelOffset;
} ddgiPush_t;

typedef struct {
	float	gridOrigin[4];
	float	gridSpacing[4];
	int		gridDims[4];
	int		counts[4];
	float	cellOrigin[4];
	int		cellDims[4];
	float	sunDir[4];
	float	sunColor[4];
	int		lm[4];
} ddgiParams_t;

static struct {
	qboolean		ready;

	ddgiBuffer_t	positions, indices, tris, lmuv, lights, cells, lightList, rayData;
	ddgiBuffer_t	probeState, activeProbes, texels, direct, lmOut, baked, params;
	ddgiBuffer_t	probeSummary;	// r_ddgiDebug 5, 6: per probe mean irradiance, state (host visible)
	ddgiBuffer_t	blasBuffer, tlasBuffer, instances;
	VkAccelerationStructureKHR blas, blasPatches, tlas;
	int				numSolidTris;	// the triangles before the patches' ones
	vec3_t			gridOrigin;		// the probe grid, for r_ddgiDebug 5, 6
	float			*probeSummaryPtr;	// probeSummary, mapped
	int				gridDims[3];
	ddgiBuffer_t	blasPatchBuffer;

	VkImage			irrImage, distImage;
	VkDeviceMemory	irrMemory, distMemory;
	VkImageView		irrView, distView;
	VkSampler		sampler;

	VkDescriptorSetLayout setLayout;
	VkDescriptorPool pool;
	VkDescriptorSet	set;
	VkPipelineLayout layout;
	VkPipeline		pDirect, pTrace, pBlendIrr, pBlendDist, pLightmap;

	int				numProbes, numActive, numTexels, numPages, numLights;
	int				lmScale, lmSize;	// DDGI's lightmap pages: r_ddgiLmScale times the baked ones (DDGI_LM_SIZE), set while loading
	float			spacing;
	int				probeCursor;
	uint32_t		frame;
	qboolean		directDone;
	int				directCursor;
	float			directPointScale, directAreaScale;
	qboolean		showingBaked;

	// GPU time of the DDGI work (r_ddgiStats): two timestamps per frame slot
	VkQueryPool		queries;
	float			timestampPeriod;
	qboolean		queryWritten[NUM_COMMAND_BUFFERS];
	double			gpuMsSum[DDGI_TS];
	int				gpuMsCount;
} ddgi;

// DDGI's images of the lightmap pages (the baked lightmaps' images are never written; each points to its page's one)
static std::vector<image_t *>	s_images;

// CPU copies for ddgi_fit: the raw baked lightmaps (each texel repeated to DDGI's size), the pixels that have a texel
static std::vector<byte>		s_bakedRaw;
static std::vector<uint32_t>	s_texelPixels;
static std::vector<float>		s_texelDebug;	// per pixel: pos, normal, quality, surface
static std::string				s_surfDebug;	// per surface: index, type, shader
static std::vector<float>		s_lightDebug;	// the lights as the shaders get them
static std::vector<float>		s_triDebug;		// per triangle: 3 corners, surface
static std::vector<byte>		s_probeInSolid;	// r_ddgiDebug 6: probes in a solid leaf

static PFN_vkGetBufferDeviceAddress						pGetBufferDeviceAddress;
static PFN_vkCreateAccelerationStructureKHR				pCreateAccelerationStructure;
static PFN_vkDestroyAccelerationStructureKHR			pDestroyAccelerationStructure;
static PFN_vkGetAccelerationStructureBuildSizesKHR		pGetAccelerationStructureBuildSizes;
static PFN_vkCmdBuildAccelerationStructuresKHR			pCmdBuildAccelerationStructures;
static PFN_vkGetAccelerationStructureDeviceAddressKHR	pGetAccelerationStructureDeviceAddress;
static PFN_vkCreateComputePipelines						pCreateComputePipelines;
static PFN_vkCmdDispatch								pCmdDispatch;
static PFN_vkCmdClearColorImage							pCmdClearColorImage;
static PFN_vkCmdCopyBuffer								pCmdCopyBuffer;
static PFN_vkCreateQueryPool							pCreateQueryPool;
static PFN_vkDestroyQueryPool							pDestroyQueryPool;
static PFN_vkCmdResetQueryPool							pCmdResetQueryPool;
static PFN_vkCmdWriteTimestamp							pCmdWriteTimestamp;
static PFN_vkGetQueryPoolResults						pGetQueryPoolResults;

static qboolean ddgi_load_functions( void )
{
#define DDGI_FUNC( var, type, name ) var = (type)qvkGetDeviceProcAddr( vk.device, name ); if ( !var ) return qfalse;
	DDGI_FUNC( pGetBufferDeviceAddress, PFN_vkGetBufferDeviceAddress, "vkGetBufferDeviceAddress" );
	DDGI_FUNC( pCreateAccelerationStructure, PFN_vkCreateAccelerationStructureKHR, "vkCreateAccelerationStructureKHR" );
	DDGI_FUNC( pDestroyAccelerationStructure, PFN_vkDestroyAccelerationStructureKHR, "vkDestroyAccelerationStructureKHR" );
	DDGI_FUNC( pGetAccelerationStructureBuildSizes, PFN_vkGetAccelerationStructureBuildSizesKHR, "vkGetAccelerationStructureBuildSizesKHR" );
	DDGI_FUNC( pCmdBuildAccelerationStructures, PFN_vkCmdBuildAccelerationStructuresKHR, "vkCmdBuildAccelerationStructuresKHR" );
	DDGI_FUNC( pGetAccelerationStructureDeviceAddress, PFN_vkGetAccelerationStructureDeviceAddressKHR, "vkGetAccelerationStructureDeviceAddressKHR" );
	DDGI_FUNC( pCreateComputePipelines, PFN_vkCreateComputePipelines, "vkCreateComputePipelines" );
	DDGI_FUNC( pCmdDispatch, PFN_vkCmdDispatch, "vkCmdDispatch" );
	DDGI_FUNC( pCmdClearColorImage, PFN_vkCmdClearColorImage, "vkCmdClearColorImage" );
	DDGI_FUNC( pCmdCopyBuffer, PFN_vkCmdCopyBuffer, "vkCmdCopyBuffer" );
	DDGI_FUNC( pCreateQueryPool, PFN_vkCreateQueryPool, "vkCreateQueryPool" );
	DDGI_FUNC( pDestroyQueryPool, PFN_vkDestroyQueryPool, "vkDestroyQueryPool" );
	DDGI_FUNC( pCmdResetQueryPool, PFN_vkCmdResetQueryPool, "vkCmdResetQueryPool" );
	DDGI_FUNC( pCmdWriteTimestamp, PFN_vkCmdWriteTimestamp, "vkCmdWriteTimestamp" );
	DDGI_FUNC( pGetQueryPoolResults, PFN_vkGetQueryPoolResults, "vkGetQueryPoolResults" );
#undef DDGI_FUNC
	return qtrue;
}

/*
=============================================================================
buffers, images
=============================================================================
*/

static void ddgi_alloc_memory( VkMemoryRequirements req, VkMemoryPropertyFlags props, qboolean deviceAddress, VkDeviceMemory *memory )
{
	VkMemoryAllocateInfo alloc;
	VkMemoryAllocateFlagsInfo flags;

	Com_Memset( &flags, 0, sizeof( flags ) );
	flags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
	flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;

	Com_Memset( &alloc, 0, sizeof( alloc ) );
	alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	alloc.pNext = deviceAddress ? &flags : NULL;
	alloc.allocationSize = req.size;
	alloc.memoryTypeIndex = vk_find_memory_type( req.memoryTypeBits, props );
	VK_CHECK( qvkAllocateMemory( vk.device, &alloc, NULL, memory ) );
}

static void ddgi_create_buffer( ddgiBuffer_t *b, VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags props )
{
	VkBufferCreateInfo desc;
	VkMemoryRequirements req;

	if ( size < 16 )
		size = 16;

	Com_Memset( &desc, 0, sizeof( desc ) );
	desc.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	desc.size = size;
	desc.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
	desc.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	VK_CHECK( qvkCreateBuffer( vk.device, &desc, NULL, &b->buffer ) );

	qvkGetBufferMemoryRequirements( vk.device, b->buffer, &req );
	ddgi_alloc_memory( req, props, qtrue, &b->memory );
	VK_CHECK( qvkBindBufferMemory( vk.device, b->buffer, b->memory, 0 ) );
	b->size = size;
}

// a device-local buffer with data, through a host-visible one
static void ddgi_create_buffer_data( ddgiBuffer_t *b, const void *data, VkDeviceSize size, VkBufferUsageFlags usage )
{
	ddgiBuffer_t staging;
	VkCommandBuffer cmd;
	VkBufferCopy region;
	void *ptr;

	ddgi_create_buffer( b, size, usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT );
	if ( !data || !size )
		return;

	ddgi_create_buffer( &staging, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT );
	VK_CHECK( qvkMapMemory( vk.device, staging.memory, 0, VK_WHOLE_SIZE, 0, &ptr ) );
	Com_Memcpy( ptr, data, (size_t)size );
	qvkUnmapMemory( vk.device, staging.memory );

	cmd = vk_begin_command_buffer();
	region.srcOffset = 0;
	region.dstOffset = 0;
	region.size = size;
	pCmdCopyBuffer( cmd, staging.buffer, b->buffer, 1, &region );
	vk_end_command_buffer( cmd, __func__ );

	qvkDestroyBuffer( vk.device, staging.buffer, NULL );
	qvkFreeMemory( vk.device, staging.memory, NULL );
}

static void ddgi_destroy_buffer( ddgiBuffer_t *b )
{
	if ( b->buffer != VK_NULL_HANDLE )
		qvkDestroyBuffer( vk.device, b->buffer, NULL );
	if ( b->memory != VK_NULL_HANDLE )
		qvkFreeMemory( vk.device, b->memory, NULL );
	Com_Memset( b, 0, sizeof( *b ) );
}

static VkDeviceAddress ddgi_address( const ddgiBuffer_t *b )
{
	VkBufferDeviceAddressInfo info;
	Com_Memset( &info, 0, sizeof( info ) );
	info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
	info.buffer = b->buffer;
	return pGetBufferDeviceAddress( vk.device, &info );
}

static void ddgi_create_image( int width, int height, VkFormat format, VkImage *image, VkDeviceMemory *memory, VkImageView *view )
{
	VkImageCreateInfo desc;
	VkImageViewCreateInfo vdesc;
	VkMemoryRequirements req;

	Com_Memset( &desc, 0, sizeof( desc ) );
	desc.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	desc.imageType = VK_IMAGE_TYPE_2D;
	desc.format = format;
	desc.extent.width = width;
	desc.extent.height = height;
	desc.extent.depth = 1;
	desc.mipLevels = 1;
	desc.arrayLayers = 1;
	desc.samples = VK_SAMPLE_COUNT_1_BIT;
	desc.tiling = VK_IMAGE_TILING_OPTIMAL;
	desc.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	desc.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	desc.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	VK_CHECK( qvkCreateImage( vk.device, &desc, NULL, image ) );

	qvkGetImageMemoryRequirements( vk.device, *image, &req );
	ddgi_alloc_memory( req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, qfalse, memory );
	VK_CHECK( qvkBindImageMemory( vk.device, *image, *memory, 0 ) );

	Com_Memset( &vdesc, 0, sizeof( vdesc ) );
	vdesc.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	vdesc.image = *image;
	vdesc.viewType = VK_IMAGE_VIEW_TYPE_2D;
	vdesc.format = format;
	vdesc.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	vdesc.subresourceRange.levelCount = 1;
	vdesc.subresourceRange.layerCount = 1;
	VK_CHECK( qvkCreateImageView( vk.device, &vdesc, NULL, view ) );
}

static void ddgi_image_to_general( VkCommandBuffer cmd, VkImage image )
{
	VkImageMemoryBarrier b;
	Com_Memset( &b, 0, sizeof( b ) );
	b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	b.srcAccessMask = 0;
	b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
	b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
	b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.image = image;
	b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	b.subresourceRange.levelCount = 1;
	b.subresourceRange.layerCount = 1;
	qvkCmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		0, 0, NULL, 0, NULL, 1, &b );
}

static void ddgi_barrier( VkCommandBuffer cmd, VkPipelineStageFlags src, VkPipelineStageFlags dst, VkAccessFlags srcAccess, VkAccessFlags dstAccess )
{
	VkMemoryBarrier b;
	b.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	b.pNext = NULL;
	b.srcAccessMask = srcAccess;
	b.dstAccessMask = dstAccess;
	qvkCmdPipelineBarrier( cmd, src, dst, 0, 1, &b, 0, NULL, 0, NULL );
}

/*
=============================================================================
the world from the bsp
=============================================================================
*/

typedef struct {
	vec3_t	xyz;
	vec3_t	normal;
	float	lm[2];
} ddgiVert_t;

typedef struct {
	std::vector<float>		positions;		// 4 per vertex
	std::vector<uint32_t>	indices;
	std::vector<float>		tris;			// 8 per triangle
	std::vector<uint32_t>	patchIndices;	// patches: after the other triangles, a BLAS of their own
	std::vector<float>		patchTris;
	std::vector<int>		triSurf, patchTriSurf;	// for ddgi_fit dump
	std::vector<float>		lmuv;			// 2 per vertex
	std::vector<float>		lights;			// 16 per light

	// lightmap texels: best coverage per pixel
	std::vector<float>		texPos, texNormal, texQuality, texWeight;
	std::vector<byte>		texClass;		// DDGI_TEXEL_*
	std::vector<int>		texSurf;		// the surface a pixel's texel came from
	int						curSurf;
	qboolean				curPlanar;		// texels outside the polygon: on its plane (as q3map lights them)
	const world_t			*world;
} ddgiBuild_t;

static void ddgi_bezier( float t, float w[3] )
{
	w[0] = ( 1.0f - t ) * ( 1.0f - t );
	w[1] = 2.0f * t * ( 1.0f - t );
	w[2] = t * t;
}

// a patch's control grid as a triangle mesh of DDGI_PATCH_TESS segments per 3x3 sub-patch
static void ddgi_tessellate_patch( const mapVert_t *cp, int width, int height, std::vector<ddgiVert_t> &verts, std::vector<int> &tris )
{
	const int subW = ( width - 1 ) / 2, subH = ( height - 1 ) / 2;
	const int vw = subW * DDGI_PATCH_TESS + 1, vh = subH * DDGI_PATCH_TESS + 1;
	int x, y;

	if ( subW <= 0 || subH <= 0 )
		return;

	verts.resize( vw * vh );
	for ( y = 0; y < vh; y++ ) {
		const int py = MIN( y / DDGI_PATCH_TESS, subH - 1 );
		const float v = ( y - py * DDGI_PATCH_TESS ) / (float)DDGI_PATCH_TESS;
		float wv[3];
		ddgi_bezier( v, wv );
		for ( x = 0; x < vw; x++ ) {
			const int px = MIN( x / DDGI_PATCH_TESS, subW - 1 );
			const float u = ( x - px * DDGI_PATCH_TESS ) / (float)DDGI_PATCH_TESS;
			ddgiVert_t *out = &verts[y * vw + x];
			float wu[3];
			int i, j;

			ddgi_bezier( u, wu );
			Com_Memset( out, 0, sizeof( *out ) );
			for ( j = 0; j < 3; j++ ) {
				for ( i = 0; i < 3; i++ ) {
					const mapVert_t *c = &cp[( py * 2 + j ) * width + px * 2 + i];
					const float w = wu[i] * wv[j];
					VectorMA( out->xyz, w, c->xyz, out->xyz );
					VectorMA( out->normal, w, c->normal, out->normal );
					out->lm[0] += w * c->lightmap[0][0];
					out->lm[1] += w * c->lightmap[0][1];
				}
			}
			VectorNormalize( out->normal );
		}
	}

	for ( y = 0; y < vh - 1; y++ ) {
		for ( x = 0; x < vw - 1; x++ ) {
			const int a = y * vw + x, b = a + 1, c = a + vw, d = c + 1;
			tris.push_back( a ); tris.push_back( c ); tris.push_back( b );
			tris.push_back( b ); tris.push_back( c ); tris.push_back( d );
		}
	}
}

// albedo of a shader: the mean colour of its first texture that is not a lightmap
static void ddgi_shader_albedo( const shader_t *sh, vec3_t out )
{
	int i, b;

	VectorSet( out, 0.5f, 0.5f, 0.5f );
	for ( i = 0; i < MAX_SHADER_STAGES; i++ ) {
		const shaderStage_t *st = sh->stages[i];
		if ( !st || !st->active )
			break;
		for ( b = 0; b < NUM_TEXTURE_BUNDLES; b++ ) {
			const textureBundle_t *bundle = &st->bundle[b];
			const image_t *img = bundle->image[0];
			if ( !img || bundle->isLightmap || img == tr.whiteImage || img == tr.blackImage )
				continue;
			VectorCopy( img->avgColor, out );
			out[0] = Com_Clamp( 0.0f, 0.9f, out[0] );
			out[1] = Com_Clamp( 0.0f, 0.9f, out[1] );
			out[2] = Com_Clamp( 0.0f, 0.9f, out[2] );
			return;
		}
	}
}

static qboolean ddgi_occluder( const shader_t *sh, const dshader_t *dsh )
{
	int i;

	if ( !sh || sh->isSky || ( sh->surfaceFlags & ( SURF_NODRAW | SURF_SKY ) ) )
		return qfalse;
	if ( dsh && ( dsh->surfaceFlags & ( SURF_NODRAW | SURF_SKY ) ) )
		return qfalse;
	if ( sh->sort > SS_OPAQUE || ( sh->contentFlags & CONTENTS_TRANSLUCENT ) )
		return qfalse;
	for ( i = 0; i < MAX_SHADER_STAGES; i++ ) {
		if ( !sh->stages[i] || !sh->stages[i]->active )
			break;
		if ( sh->stages[i]->stateBits & ( GLS_ATEST_GT_0 | GLS_ATEST_LT_80 | GLS_ATEST_GE_80 | GLS_ATEST_GE_C0 ) )
			return qfalse;	// grates, foliage: no alpha in the rays (yet)
	}
	return qtrue;
}

// best texel coverage: a pixel takes the triangle point nearest to its centre. The distances that decide
// what a texel covers (and how dark it is) are in baked luxels (DDGI_LM_SIZE per page), so the pages of
// r_ddgiLmScale > 1 keep the extent of the baked ones; their pixels are ddgi.lmScale of them finer
static mnode_t *ddgi_point_in_leaf( const world_t &w, const vec3_t p );

static void ddgi_raster_triangle( ddgiBuild_t &b, int page, const ddgiVert_t *v0, const ddgiVert_t *v1, const ddgiVert_t *v2 )
{
	const int LM = ddgi.lmSize, scale = ddgi.lmScale;
	const float S = (float)LM;
	const float ax = v0->lm[0] * S, ay = v0->lm[1] * S;
	const float bx = v1->lm[0] * S, by = v1->lm[1] * S;
	const float cx = v2->lm[0] * S, cy = v2->lm[1] * S;
	const float area = ( bx - ax ) * ( cy - ay ) - ( cx - ax ) * ( by - ay );
	int x0, x1, y0, y1, x, y;

	if ( fabs( area ) < 1e-8f )
		return;

	x0 = MAX( 0, (int)floor( MIN( ax, MIN( bx, cx ) ) - scale ) );
	y0 = MAX( 0, (int)floor( MIN( ay, MIN( by, cy ) ) - scale ) );
	x1 = MIN( LM - 1, (int)ceil( MAX( ax, MAX( bx, cx ) ) + scale ) );
	y1 = MIN( LM - 1, (int)ceil( MAX( ay, MAX( by, cy ) ) + scale ) );

	for ( y = y0; y <= y1; y++ ) {
		for ( x = x0; x <= x1; x++ ) {
			const float px = x + 0.5f, py = y + 0.5f;
			float w0 = ( ( bx - px ) * ( cy - py ) - ( cx - px ) * ( by - py ) ) / area;
			float w1 = ( ( cx - px ) * ( ay - py ) - ( ax - px ) * ( cy - py ) ) / area;
			float w2 = 1.0f - w0 - w1;
			float qx, qy, dist, s;
			size_t pix;
			vec3_t n;

			float uw0 = w0, uw1 = w1, uw2 = w2;
			// nearest point of the triangle (barycentrics clamped)
			if ( w0 < 0 ) w0 = 0;
			if ( w1 < 0 ) w1 = 0;
			if ( w2 < 0 ) w2 = 0;
			s = w0 + w1 + w2;
			w0 /= s; w1 /= s; w2 /= s;
			qx = w0 * ax + w1 * bx + w2 * cx;
			qy = w0 * ay + w1 * by + w2 * cy;
			dist = sqrtf( ( qx - px ) * ( qx - px ) + ( qy - py ) * ( qy - py ) ) / scale;	// baked luxels
			if ( dist > 1.0f )
				continue;

			pix = (size_t)page * LM * LM + y * LM + x;
			if ( dist >= b.texQuality[pix] )
				continue;

			b.texQuality[pix] = dist;
			b.texSurf[pix] = b.curSurf;
			b.texWeight[pix] = 1.0f;
			b.texClass[pix] = dist > 0.0f ? DDGI_TEXEL_EDGE : DDGI_TEXEL_EXACT;
			if ( b.curPlanar && dist > 0.0f ) {
				// q3map lights a luxel outside the polygon on its plane; when that point is in solid,
				// the luxel darkens with its distance from the polygon (measured against the baked maps)
				vec3_t e;
				for ( int k = 0; k < 3; k++ )
					e[k] = uw0 * v0->xyz[k] + uw1 * v1->xyz[k] + uw2 * v2->xyz[k] + v0->normal[k] * 1.0f;
				if ( ddgi_point_in_leaf( *b.world, e )->cluster >= 0 ) {
					w0 = uw0; w1 = uw1; w2 = uw2;
				} else {
					b.texWeight[pix] = Com_Clamp( 0.1f, 1.0f, 1.0f - ( dist - 0.45f ) * ( 0.9f / 0.55f ) );
					b.texClass[pix] = DDGI_TEXEL_SOLID;
				}
			}
			b.texPos[pix * 3 + 0] = w0 * v0->xyz[0] + w1 * v1->xyz[0] + w2 * v2->xyz[0];
			b.texPos[pix * 3 + 1] = w0 * v0->xyz[1] + w1 * v1->xyz[1] + w2 * v2->xyz[1];
			b.texPos[pix * 3 + 2] = w0 * v0->xyz[2] + w1 * v1->xyz[2] + w2 * v2->xyz[2];
			n[0] = w0 * v0->normal[0] + w1 * v1->normal[0] + w2 * v2->normal[0];
			n[1] = w0 * v0->normal[1] + w1 * v1->normal[1] + w2 * v2->normal[1];
			n[2] = w0 * v0->normal[2] + w1 * v1->normal[2] + w2 * v2->normal[2];
			VectorNormalize( n );
			VectorCopy( n, &b.texNormal[pix * 3] );
		}
	}
}

static void ddgi_add_area_lights( ddgiBuild_t &b, const vec3_t p0, const vec3_t p1, const vec3_t p2, const vec3_t normal, const vec3_t color, float value )
{
	vec3_t e1, e2, c;
	float area;

	VectorSubtract( p1, p0, e1 );
	VectorSubtract( p2, p0, e2 );
	CrossProduct( e1, e2, c );
	area = 0.5f * VectorLength( c );
	if ( area <= 0.0f || b.lights.size() / 16 >= DDGI_MAX_LIGHTS )
		return;

	if ( area > 64.0f * 64.0f ) {
		// split at the middle of the longest edge
		vec3_t m, e3;
		const float l1 = VectorLengthSquared( e1 ), l2 = VectorLengthSquared( e2 );
		VectorSubtract( p2, p1, e3 );
		const float l3 = VectorLengthSquared( e3 );
		if ( l1 >= l2 && l1 >= l3 ) {
			VectorAdd( p0, p1, m ); VectorScale( m, 0.5f, m );
			ddgi_add_area_lights( b, p0, m, p2, normal, color, value );
			ddgi_add_area_lights( b, m, p1, p2, normal, color, value );
		} else if ( l2 >= l3 ) {
			VectorAdd( p0, p2, m ); VectorScale( m, 0.5f, m );
			ddgi_add_area_lights( b, p0, p1, m, normal, color, value );
			ddgi_add_area_lights( b, m, p1, p2, normal, color, value );
		} else {
			VectorAdd( p1, p2, m ); VectorScale( m, 0.5f, m );
			ddgi_add_area_lights( b, p0, p1, m, normal, color, value );
			ddgi_add_area_lights( b, p0, m, p2, normal, color, value );
		}
		return;
	}

	{
		// q3map: photons = intensity * area * 0.25, / d^2, times both cosines
		const float photons = value * area * 0.25f;
		float l[16];
		Com_Memset( l, 0, sizeof( l ) );
		l[0] = ( p0[0] + p1[0] + p2[0] ) / 3.0f + normal[0] * 2.0f;
		l[1] = ( p0[1] + p1[1] + p2[1] ) / 3.0f + normal[1] * 2.0f;
		l[2] = ( p0[2] + p1[2] + p2[2] ) / 3.0f + normal[2] * 2.0f;
		l[3] = 3.0f;	// LIGHT_AREA
		l[4] = color[0] * photons / 255.0f;
		l[5] = color[1] * photons / 255.0f;
		l[6] = color[2] * photons / 255.0f;
		l[7] = MIN( 4096.0f, sqrtf( photons ) + 16.0f );	// under one lightmap step beyond
		VectorCopy( normal, &l[12] );
		b.lights.insert( b.lights.end(), l, l + 16 );
	}
}

// entity key, "" if missing
static const char *ddgi_key( const char *ent, const char *key, char *out, int outSize )
{
	char pattern[MAX_QPATH + 4];
	const char *p;

	out[0] = '\0';
	Com_sprintf( pattern, sizeof( pattern ), "\"%s\"", key );
	p = ent;
	while ( ( p = Q_stristr( p, pattern ) ) != NULL ) {
		// a key is followed by its value in quotes
		const char *q = p + strlen( pattern );
		while ( *q == ' ' || *q == '\t' ) q++;
		if ( *q == '"' ) {
			int n = 0;
			q++;
			while ( *q && *q != '"' && n < outSize - 1 )
				out[n++] = *q++;
			out[n] = '\0';
			return out;
		}
		p += strlen( pattern );
	}
	return out;
}

// where each brush model stands: a model with an "origin" key (the hangar doors, lifts) has its bsp vertices around
// the map's origin and is drawn moved by it; its lightmap texels must be lit there, not at the vertices
static void ddgi_load_brush_origins( const char *ents, int len, std::vector<float> &out, int numModels )
{
	int i, start = -1, depth = 0;

	out.assign( numModels * 3, 0.0f );
	for ( i = 0; i < len && ents[i]; i++ ) {
		if ( ents[i] == '{' ) {
			if ( depth++ == 0 )
				start = i;
		} else if ( ents[i] == '}' ) {
			if ( --depth == 0 && start >= 0 ) {
				const std::string block( ents + start, i - start + 1 );
				const char *ent = block.c_str();
				char val[256];
				vec3_t origin;

				start = -1;
				if ( ddgi_key( ent, "model", val, sizeof( val ) )[0] != '*' )
					continue;
				const int m = atoi( val + 1 );
				if ( m <= 0 || m >= numModels )
					continue;
				ddgi_key( ent, "origin", val, sizeof( val ) );
				if ( sscanf( val, "%f %f %f", &origin[0], &origin[1], &origin[2] ) == 3 )
					VectorCopy( origin, &out[m * 3] );
			}
		}
	}
}

static void ddgi_load_light_entities( ddgiBuild_t &b, const char *ents, int len )
{
	std::vector<std::string> blocks;
	int i = 0, start = -1, depth = 0;

	for ( i = 0; i < len && ents[i]; i++ ) {
		if ( ents[i] == '{' ) {
			if ( depth++ == 0 )
				start = i;
		} else if ( ents[i] == '}' ) {
			if ( --depth == 0 && start >= 0 ) {
				blocks.push_back( std::string( ents + start, i - start + 1 ) );
				start = -1;
			}
		}
	}

	for ( size_t e = 0; e < blocks.size(); e++ ) {
		const char *ent = blocks[e].c_str();
		char val[256];
		vec3_t origin, color = { 1, 1, 1 };
		float intensity, scale, l[16];
		int spawnflags;

		if ( Q_stricmp( ddgi_key( ent, "classname", val, sizeof( val ) ), "light" ) )
			continue;
		if ( b.lights.size() / 16 >= DDGI_MAX_LIGHTS )
			break;

		ddgi_key( ent, "origin", val, sizeof( val ) );
		if ( sscanf( val, "%f %f %f", &origin[0], &origin[1], &origin[2] ) != 3 )
			continue;
		intensity = atof( ddgi_key( ent, "light", val, sizeof( val ) ) );
		if ( intensity == 0.0f )
			intensity = atof( ddgi_key( ent, "_light", val, sizeof( val ) ) );
		if ( intensity == 0.0f )
			intensity = 300.0f;
		scale = atof( ddgi_key( ent, "scale", val, sizeof( val ) ) );
		if ( scale == 0.0f )
			scale = 1.0f;
		intensity *= scale;
		if ( ddgi_key( ent, "_color", val, sizeof( val ) )[0] ) {
			float m;
			sscanf( val, "%f %f %f", &color[0], &color[1], &color[2] );
			m = MAX( color[0], MAX( color[1], color[2] ) );
			if ( m > 0.0f )
				VectorScale( color, 1.0f / m, color );
			else
				VectorSet( color, 1, 1, 1 );
		}
		spawnflags = atoi( ddgi_key( ent, "spawnflags", val, sizeof( val ) ) );

		Com_Memset( l, 0, sizeof( l ) );
		VectorCopy( origin, l );
		if ( spawnflags & 1 ) {
			// linear falloff: reaches 0 at intensity * 7500 / 8000 units
			l[3] = 1.0f;
			VectorScale( color, 1.0f / 255.0f, &l[4] );
			l[7] = MIN( 8192.0f, intensity * 7500.0f / 8000.0f + 16.0f );
			l[11] = intensity;
		} else {
			const float photons = intensity * 7500.0f;
			l[3] = 0.0f;
			VectorScale( color, photons / 255.0f, &l[4] );
			l[7] = MIN( 4096.0f, sqrtf( photons ) + 16.0f );	// under one lightmap step beyond (r_ddgiScale 1)
		}

		// spot: aimed at its target entity
		if ( ddgi_key( ent, "target", val, sizeof( val ) )[0] ) {
			char target[256];
			Q_strncpyz( target, val, sizeof( target ) );
			for ( size_t t = 0; t < blocks.size(); t++ ) {
				vec3_t dest, dir;
				float radius, dist;
				if ( Q_stricmp( ddgi_key( blocks[t].c_str(), "targetname", val, sizeof( val ) ), target ) )
					continue;
				ddgi_key( blocks[t].c_str(), "origin", val, sizeof( val ) );
				if ( sscanf( val, "%f %f %f", &dest[0], &dest[1], &dest[2] ) != 3 )
					break;
				VectorSubtract( dest, origin, dir );
				dist = VectorNormalize( dir );
				if ( dist < 1.0f )
					break;
				radius = atof( ddgi_key( ent, "radius", val, sizeof( val ) ) );
				if ( radius == 0.0f )
					radius = 64.0f;
				if ( l[3] == 0.0f )
					l[3] = 2.0f;	// LIGHT_SPOT (a linear spot stays linear, without its cone)
				VectorCopy( dir, &l[8] );
				if ( l[3] == 2.0f )
					l[11] = ( radius + 16.0f ) / dist;
				break;
			}
		}

		b.lights.insert( b.lights.end(), l, l + 16 );
	}
}

static mnode_t *ddgi_point_in_leaf( const world_t &w, const vec3_t p )
{
	mnode_t *node = w.nodes;
	while ( node->contents == -1 ) {
		const cplane_t *plane = node->plane;
		node = ( DotProduct( p, plane->normal ) - plane->dist > 0 ) ? node->children[0] : node->children[1];
	}
	return node;
}

/*
=============================================================================
GPU objects
=============================================================================
*/

// a bottom level structure over numTris triangles of the index buffer from firstTri on
static void ddgi_build_blas( int numVerts, int firstTri, int numTris, ddgiBuffer_t *buffer, VkAccelerationStructureKHR *as )
{
	VkAccelerationStructureGeometryKHR geom;
	VkAccelerationStructureBuildGeometryInfoKHR build;
	VkAccelerationStructureBuildSizesInfoKHR sizes;
	VkAccelerationStructureBuildRangeInfoKHR range;
	const VkAccelerationStructureBuildRangeInfoKHR *ranges = &range;
	VkAccelerationStructureCreateInfoKHR create;
	ddgiBuffer_t scratch;
	VkCommandBuffer cmd;
	uint32_t count;

	Com_Memset( &geom, 0, sizeof( geom ) );
	geom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
	geom.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
	geom.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
	geom.geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
	geom.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
	geom.geometry.triangles.vertexData.deviceAddress = ddgi_address( &ddgi.positions );
	geom.geometry.triangles.vertexStride = 16;
	geom.geometry.triangles.maxVertex = numVerts - 1;
	geom.geometry.triangles.indexType = VK_INDEX_TYPE_UINT32;
	geom.geometry.triangles.indexData.deviceAddress = ddgi_address( &ddgi.indices );

	Com_Memset( &build, 0, sizeof( build ) );
	build.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
	build.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
	build.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
	build.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
	build.geometryCount = 1;
	build.pGeometries = &geom;

	Com_Memset( &sizes, 0, sizeof( sizes ) );
	sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
	count = numTris;
	pGetAccelerationStructureBuildSizes( vk.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build, &count, &sizes );

	ddgi_create_buffer( buffer, sizes.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT );
	Com_Memset( &create, 0, sizeof( create ) );
	create.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
	create.buffer = buffer->buffer;
	create.size = sizes.accelerationStructureSize;
	create.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
	VK_CHECK( pCreateAccelerationStructure( vk.device, &create, NULL, as ) );

	ddgi_create_buffer( &scratch, sizes.buildScratchSize + 256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT );
	build.dstAccelerationStructure = *as;
	build.scratchData.deviceAddress = ( ddgi_address( &scratch ) + 255 ) & ~(VkDeviceAddress)255;
	range.primitiveCount = numTris;
	range.primitiveOffset = firstTri * 12;	// bytes into the index buffer
	range.firstVertex = 0;
	range.transformOffset = 0;

	cmd = vk_begin_command_buffer();
	pCmdBuildAccelerationStructures( cmd, 1, &build, &ranges );
	vk_end_command_buffer( cmd, __func__ );
	ddgi_destroy_buffer( &scratch );
}

static VkDeviceAddress ddgi_as_address( VkAccelerationStructureKHR as )
{
	VkAccelerationStructureDeviceAddressInfoKHR addrInfo;
	Com_Memset( &addrInfo, 0, sizeof( addrInfo ) );
	addrInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
	addrInfo.accelerationStructure = as;
	return pGetAccelerationStructureDeviceAddress( vk.device, &addrInfo );
}

// instance mask 1: what casts the shadows of the lights, 2: patches (q3map lets them cast none),
// an instance's custom index: its first triangle in the tris buffer
static void ddgi_build_acceleration( int numVerts, int numTris )
{
	VkAccelerationStructureGeometryKHR geom;
	VkAccelerationStructureBuildGeometryInfoKHR build;
	VkAccelerationStructureBuildSizesInfoKHR sizes;
	VkAccelerationStructureBuildRangeInfoKHR range;
	const VkAccelerationStructureBuildRangeInfoKHR *ranges = &range;
	VkAccelerationStructureCreateInfoKHR create;
	VkAccelerationStructureInstanceKHR instances[2];
	ddgiBuffer_t scratch;
	VkCommandBuffer cmd;
	uint32_t count = 0;
	const int numPatchTris = numTris - ddgi.numSolidTris;

	Com_Memset( instances, 0, sizeof( instances ) );
	if ( ddgi.numSolidTris > 0 ) {
		ddgi_build_blas( numVerts, 0, ddgi.numSolidTris, &ddgi.blasBuffer, &ddgi.blas );
		instances[count].mask = 0x01;
		instances[count].instanceCustomIndex = 0;
		instances[count].accelerationStructureReference = ddgi_as_address( ddgi.blas );
		count++;
	}
	if ( numPatchTris > 0 ) {
		ddgi_build_blas( numVerts, ddgi.numSolidTris, numPatchTris, &ddgi.blasPatchBuffer, &ddgi.blasPatches );
		instances[count].mask = 0x02;
		instances[count].instanceCustomIndex = ddgi.numSolidTris;
		instances[count].accelerationStructureReference = ddgi_as_address( ddgi.blasPatches );
		count++;
	}
	for ( uint32_t k = 0; k < count; k++ ) {
		instances[k].transform.matrix[0][0] = instances[k].transform.matrix[1][1] = instances[k].transform.matrix[2][2] = 1.0f;
		instances[k].flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
	}
	ddgi_create_buffer_data( &ddgi.instances, instances, sizeof( instances[0] ) * count, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR );

	Com_Memset( &geom, 0, sizeof( geom ) );
	geom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
	geom.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
	geom.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
	geom.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
	geom.geometry.instances.data.deviceAddress = ddgi_address( &ddgi.instances );

	Com_Memset( &build, 0, sizeof( build ) );
	build.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
	build.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
	build.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
	build.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
	build.geometryCount = 1;
	build.pGeometries = &geom;

	Com_Memset( &sizes, 0, sizeof( sizes ) );
	sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
	pGetAccelerationStructureBuildSizes( vk.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build, &count, &sizes );

	ddgi_create_buffer( &ddgi.tlasBuffer, sizes.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT );
	Com_Memset( &create, 0, sizeof( create ) );
	create.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
	create.buffer = ddgi.tlasBuffer.buffer;
	create.size = sizes.accelerationStructureSize;
	create.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
	VK_CHECK( pCreateAccelerationStructure( vk.device, &create, NULL, &ddgi.tlas ) );

	ddgi_create_buffer( &scratch, sizes.buildScratchSize + 256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT );
	build.dstAccelerationStructure = ddgi.tlas;
	build.scratchData.deviceAddress = ( ddgi_address( &scratch ) + 255 ) & ~(VkDeviceAddress)255;
	Com_Memset( &range, 0, sizeof( range ) );
	range.primitiveCount = count;

	cmd = vk_begin_command_buffer();
	pCmdBuildAccelerationStructures( cmd, 1, &build, &ranges );
	vk_end_command_buffer( cmd, __func__ );
	ddgi_destroy_buffer( &scratch );
}

static VkPipeline ddgi_create_pipeline( const uint32_t *code, size_t size, const char *name )
{
	VkShaderModuleCreateInfo mdesc;
	VkComputePipelineCreateInfo pdesc;
	VkShaderModule module;
	VkPipeline pipeline;

	Com_Memset( &mdesc, 0, sizeof( mdesc ) );
	mdesc.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	mdesc.codeSize = size;
	mdesc.pCode = code;
	VK_CHECK( qvkCreateShaderModule( vk.device, &mdesc, NULL, &module ) );

	Com_Memset( &pdesc, 0, sizeof( pdesc ) );
	pdesc.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	pdesc.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	pdesc.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	pdesc.stage.module = module;
	pdesc.stage.pName = "main";
	pdesc.layout = ddgi.layout;
	VK_CHECK( pCreateComputePipelines( vk.device, VK_NULL_HANDLE, 1, &pdesc, NULL, &pipeline ) );

	qvkDestroyShaderModule( vk.device, module, NULL );
	(void)name;
	return pipeline;
}

static void ddgi_create_descriptors( void )
{
	static const VkDescriptorType types[DDGI_BINDINGS] = {
		VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,
		VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
		VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
		VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
	};
	const ddgiBuffer_t *buffers[DDGI_BINDINGS] = {
		NULL, &ddgi.positions, &ddgi.indices, &ddgi.tris, &ddgi.lmuv, &ddgi.lights, &ddgi.cells, &ddgi.lightList,
		&ddgi.rayData, &ddgi.probeState, &ddgi.activeProbes, NULL, NULL, NULL, NULL,
		&ddgi.texels, &ddgi.direct, &ddgi.lmOut, &ddgi.params, &ddgi.baked, &ddgi.probeSummary
	};
	VkDescriptorSetLayoutBinding bindings[DDGI_BINDINGS];
	VkDescriptorSetLayoutCreateInfo ldesc;
	VkDescriptorPoolSize poolSizes[5];
	VkDescriptorPoolCreateInfo pdesc;
	VkDescriptorSetAllocateInfo adesc;
	VkPipelineLayoutCreateInfo pldesc;
	VkPushConstantRange push;
	VkSamplerCreateInfo sdesc;
	VkWriteDescriptorSet writes[DDGI_BINDINGS];
	VkDescriptorBufferInfo bufInfo[DDGI_BINDINGS];
	VkDescriptorImageInfo imgInfo[4];
	VkWriteDescriptorSetAccelerationStructureKHR asWrite;
	int i;

	for ( i = 0; i < DDGI_BINDINGS; i++ ) {
		bindings[i].binding = i;
		bindings[i].descriptorType = types[i];
		bindings[i].descriptorCount = 1;
		bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		bindings[i].pImmutableSamplers = NULL;
	}
	Com_Memset( &ldesc, 0, sizeof( ldesc ) );
	ldesc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	ldesc.bindingCount = DDGI_BINDINGS;
	ldesc.pBindings = bindings;
	VK_CHECK( qvkCreateDescriptorSetLayout( vk.device, &ldesc, NULL, &ddgi.setLayout ) );

	poolSizes[0].type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR; poolSizes[0].descriptorCount = 1;
	poolSizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; poolSizes[1].descriptorCount = 15;
	poolSizes[2].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; poolSizes[2].descriptorCount = 2;
	poolSizes[3].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; poolSizes[3].descriptorCount = 2;
	poolSizes[4].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; poolSizes[4].descriptorCount = 1;
	Com_Memset( &pdesc, 0, sizeof( pdesc ) );
	pdesc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pdesc.maxSets = 1;
	pdesc.poolSizeCount = 5;
	pdesc.pPoolSizes = poolSizes;
	VK_CHECK( qvkCreateDescriptorPool( vk.device, &pdesc, NULL, &ddgi.pool ) );

	Com_Memset( &adesc, 0, sizeof( adesc ) );
	adesc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	adesc.descriptorPool = ddgi.pool;
	adesc.descriptorSetCount = 1;
	adesc.pSetLayouts = &ddgi.setLayout;
	VK_CHECK( qvkAllocateDescriptorSets( vk.device, &adesc, &ddgi.set ) );

	push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	push.offset = 0;
	push.size = sizeof( ddgiPush_t );
	Com_Memset( &pldesc, 0, sizeof( pldesc ) );
	pldesc.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	pldesc.setLayoutCount = 1;
	pldesc.pSetLayouts = &ddgi.setLayout;
	pldesc.pushConstantRangeCount = 1;
	pldesc.pPushConstantRanges = &push;
	VK_CHECK( qvkCreatePipelineLayout( vk.device, &pldesc, NULL, &ddgi.layout ) );

	Com_Memset( &sdesc, 0, sizeof( sdesc ) );
	sdesc.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	sdesc.magFilter = VK_FILTER_LINEAR;
	sdesc.minFilter = VK_FILTER_LINEAR;
	sdesc.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	sdesc.addressModeU = sdesc.addressModeV = sdesc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sdesc.maxLod = 0.0f;
	VK_CHECK( qvkCreateSampler( vk.device, &sdesc, NULL, &ddgi.sampler ) );

	Com_Memset( writes, 0, sizeof( writes ) );
	for ( i = 0; i < DDGI_BINDINGS; i++ ) {
		writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[i].dstSet = ddgi.set;
		writes[i].dstBinding = i;
		writes[i].descriptorCount = 1;
		writes[i].descriptorType = types[i];
		if ( buffers[i] ) {
			bufInfo[i].buffer = buffers[i]->buffer;
			bufInfo[i].offset = 0;
			bufInfo[i].range = VK_WHOLE_SIZE;
			writes[i].pBufferInfo = &bufInfo[i];
		}
	}

	Com_Memset( &asWrite, 0, sizeof( asWrite ) );
	asWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
	asWrite.accelerationStructureCount = 1;
	asWrite.pAccelerationStructures = &ddgi.tlas;
	writes[0].pNext = &asWrite;

	imgInfo[0].sampler = VK_NULL_HANDLE; imgInfo[0].imageView = ddgi.irrView; imgInfo[0].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	imgInfo[1].sampler = VK_NULL_HANDLE; imgInfo[1].imageView = ddgi.distView; imgInfo[1].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	imgInfo[2].sampler = ddgi.sampler; imgInfo[2].imageView = ddgi.irrView; imgInfo[2].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	imgInfo[3].sampler = ddgi.sampler; imgInfo[3].imageView = ddgi.distView; imgInfo[3].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	writes[11].pImageInfo = &imgInfo[0];
	writes[12].pImageInfo = &imgInfo[1];
	writes[13].pImageInfo = &imgInfo[2];
	writes[14].pImageInfo = &imgInfo[3];

	qvkUpdateDescriptorSets( vk.device, DDGI_BINDINGS, writes, 0, NULL );
}

/*
=============================================================================
load / release
=============================================================================
*/

void vk_ddgi_shutdown( void )
{
	if ( vk.device == VK_NULL_HANDLE )
		return;

	if ( ddgi.pDirect ) qvkDestroyPipeline( vk.device, ddgi.pDirect, NULL );
	if ( ddgi.pTrace ) qvkDestroyPipeline( vk.device, ddgi.pTrace, NULL );
	if ( ddgi.pBlendIrr ) qvkDestroyPipeline( vk.device, ddgi.pBlendIrr, NULL );
	if ( ddgi.pBlendDist ) qvkDestroyPipeline( vk.device, ddgi.pBlendDist, NULL );
	if ( ddgi.pLightmap ) qvkDestroyPipeline( vk.device, ddgi.pLightmap, NULL );
	if ( ddgi.layout ) qvkDestroyPipelineLayout( vk.device, ddgi.layout, NULL );
	if ( ddgi.pool ) qvkDestroyDescriptorPool( vk.device, ddgi.pool, NULL );
	if ( ddgi.setLayout ) qvkDestroyDescriptorSetLayout( vk.device, ddgi.setLayout, NULL );
	if ( ddgi.sampler ) qvkDestroySampler( vk.device, ddgi.sampler, NULL );
	if ( ddgi.irrView ) qvkDestroyImageView( vk.device, ddgi.irrView, NULL );
	if ( ddgi.distView ) qvkDestroyImageView( vk.device, ddgi.distView, NULL );
	if ( ddgi.irrImage ) qvkDestroyImage( vk.device, ddgi.irrImage, NULL );
	if ( ddgi.distImage ) qvkDestroyImage( vk.device, ddgi.distImage, NULL );
	if ( ddgi.irrMemory ) qvkFreeMemory( vk.device, ddgi.irrMemory, NULL );
	if ( ddgi.distMemory ) qvkFreeMemory( vk.device, ddgi.distMemory, NULL );
	if ( ddgi.queries ) pDestroyQueryPool( vk.device, ddgi.queries, NULL );
	if ( ddgi.tlas ) pDestroyAccelerationStructure( vk.device, ddgi.tlas, NULL );
	if ( ddgi.blas ) pDestroyAccelerationStructure( vk.device, ddgi.blas, NULL );
	if ( ddgi.blasPatches ) pDestroyAccelerationStructure( vk.device, ddgi.blasPatches, NULL );

	ddgi_destroy_buffer( &ddgi.positions );
	ddgi_destroy_buffer( &ddgi.indices );
	ddgi_destroy_buffer( &ddgi.tris );
	ddgi_destroy_buffer( &ddgi.lmuv );
	ddgi_destroy_buffer( &ddgi.lights );
	ddgi_destroy_buffer( &ddgi.cells );
	ddgi_destroy_buffer( &ddgi.lightList );
	ddgi_destroy_buffer( &ddgi.rayData );
	ddgi_destroy_buffer( &ddgi.probeState );
	ddgi_destroy_buffer( &ddgi.activeProbes );
	ddgi_destroy_buffer( &ddgi.texels );
	ddgi_destroy_buffer( &ddgi.direct );
	ddgi_destroy_buffer( &ddgi.lmOut );
	ddgi_destroy_buffer( &ddgi.baked );
	ddgi_destroy_buffer( &ddgi.probeSummary );
	ddgi_destroy_buffer( &ddgi.params );
	ddgi_destroy_buffer( &ddgi.blasBuffer );
	ddgi_destroy_buffer( &ddgi.blasPatchBuffer );
	ddgi_destroy_buffer( &ddgi.tlasBuffer );
	ddgi_destroy_buffer( &ddgi.instances );

	Com_Memset( &ddgi, 0, sizeof( ddgi ) );
	s_images.clear();	// no image_t is touched here: at a map change the old ones may be gone already
	s_bakedRaw.clear();
	s_texelPixels.clear();
	s_texelDebug.clear();
	s_surfDebug.clear();
	s_lightDebug.clear();
	s_triDebug.clear();
	s_probeInSolid.clear();
}

void vk_ddgi_load_world( const void *fileBase, const void *lumps, struct world_s *w )
{
	const lump_t *L = (const lump_t *)lumps;
	const byte *base = (const byte *)fileBase;
	const dsurface_t *surfs = (const dsurface_t *)( base + L[LUMP_SURFACES].fileofs );
	const mapVert_t *verts = (const mapVert_t *)( base + L[LUMP_DRAWVERTS].fileofs );
	const int *indexes = (const int *)( base + L[LUMP_DRAWINDEXES].fileofs );
	const dmodel_t *model = (const dmodel_t *)( base + L[LUMP_MODELS].fileofs );
	const dshader_t *dshaders = (const dshader_t *)( base + L[LUMP_SHADERS].fileofs );
	const int numDShaders = L[LUMP_SHADERS].filelen / sizeof( dshader_t );
	const int numSurfs = L[LUMP_SURFACES].filelen / sizeof( dsurface_t );
	const byte *lmData = base + L[LUMP_LIGHTMAPS].fileofs;
	ddgiBuild_t b;
	std::vector<ddgiVert_t> sv;
	std::vector<int> st;
	std::vector<float> modelOrigin;
	std::vector<int> surfModel;
	const int numModels = L[LUMP_MODELS].filelen / sizeof( dmodel_t );
	vec3_t mins, maxs;
	int i, s, numPixels, numVerts, numTris;
	int64_t start = ri.Milliseconds();

	vk_ddgi_shutdown();

	if ( !r_ddgi->integer || !vk.ddgiSupported || r_vertexLight->integer || !tr.lightmaps )
		return;
	if ( !vk.ddgiStorageImageExtended ) {
		ri.Printf( PRINT_WARNING, "DDGI: rg16f storage images are not supported, r_ddgi is off\n" );
		return;
	}
	if ( !ddgi_load_functions() ) {
		ri.Printf( PRINT_WARNING, "DDGI: ray query functions are missing, r_ddgi is off\n" );
		return;
	}

	ddgi.numPages = L[LUMP_LIGHTMAPS].filelen / ( DDGI_LM_SIZE * DDGI_LM_SIZE * 3 );
	if ( ddgi.numPages <= 0 || ddgi.numPages > tr.numLightmaps )
		return;
	ddgi.lmScale = Com_Clamp( 1, 2, r_ddgiLmScale->integer );
	ddgi.lmSize = DDGI_LM_SIZE * ddgi.lmScale;
	numPixels = ddgi.numPages * ddgi.lmSize * ddgi.lmSize;
	b.texPos.assign( numPixels * 3, 0.0f );
	b.texNormal.assign( numPixels * 3, 0.0f );
	b.texQuality.assign( numPixels, 1e9f );
	b.texSurf.assign( numPixels, -1 );
	b.texWeight.assign( numPixels, 1.0f );
	b.texClass.assign( numPixels, DDGI_TEXEL_EXACT );
	b.world = w;
	s_surfDebug.clear();

	VectorCopy( model->mins, mins );
	VectorCopy( model->maxs, maxs );

	// geometry of the world model, texels of its lightmaps, its surface lights; the brush models (doors, lifts)
	// only get their texels, lit where the bsp has them (as q3map lit them): they move, so they neither block
	// rays nor give light. Left out, their pixels kept the baked light only where the gutter (below) did not
	// reach, and took texels of the world surfaces next to them in the lightmap page elsewhere
	ddgi_load_brush_origins( (const char *)( base + L[LUMP_ENTITIES].fileofs ), L[LUMP_ENTITIES].filelen, modelOrigin, numModels );
	surfModel.assign( numSurfs, 0 );
	for ( i = 1; i < numModels; i++ )
		for ( s = model[i].firstSurface; s < model[i].firstSurface + model[i].numSurfaces && s < numSurfs; s++ )
			if ( s >= 0 )
				surfModel[s] = i;

	for ( s = 0; s < numSurfs && s < w->numsurfaces; s++ ) {
		const dsurface_t *ds = &surfs[s];
		const shader_t *sh = w->surfaces[s].shader;
		const dshader_t *dsh = ( ds->shaderNum >= 0 && ds->shaderNum < numDShaders ) ? &dshaders[ds->shaderNum] : NULL;
		const int page = ds->lightmapNum[0];
		const qboolean hasPage = ( page >= 0 && page < ddgi.numPages ) ? qtrue : qfalse;
		const qboolean inWorld = ( s >= model->firstSurface && s < model->firstSurface + model->numSurfaces ) ? qtrue : qfalse;
		const qboolean occluder = ( inWorld && ddgi_occluder( sh, dsh ) ) ? qtrue : qfalse;
		const qboolean emits = ( inWorld && sh && sh->surfaceLight > 0.0f && !sh->isSky ) ? qtrue : qfalse;
		vec3_t albedo, lightColor;

		sv.clear();
		st.clear();
		if ( ds->surfaceType == MST_PLANAR || ds->surfaceType == MST_TRIANGLE_SOUP ) {
			for ( i = 0; i < ds->numVerts; i++ ) {
				const mapVert_t *mv = &verts[ds->firstVert + i];
				ddgiVert_t v;
				VectorCopy( mv->xyz, v.xyz );
				VectorCopy( mv->normal, v.normal );
				v.lm[0] = mv->lightmap[0][0];
				v.lm[1] = mv->lightmap[0][1];
				sv.push_back( v );
			}
			for ( i = 0; i < ds->numIndexes; i++ )
				st.push_back( indexes[ds->firstIndex + i] );
		} else if ( ds->surfaceType == MST_PATCH ) {
			ddgi_tessellate_patch( &verts[ds->firstVert], ds->patchWidth, ds->patchHeight, sv, st );
		} else {
			continue;
		}
		if ( sv.empty() || st.size() < 3 )
			continue;
		if ( !inWorld && surfModel[s] > 0 ) {
			const float *o = &modelOrigin[surfModel[s] * 3];
			for ( i = 0; i < (int)sv.size(); i++ )
				VectorAdd( sv[i].xyz, o, sv[i].xyz );
		}
		b.curSurf = s;
		b.curPlanar = ( ds->surfaceType == MST_PLANAR ) ? qtrue : qfalse;
		s_surfDebug += va( "%i %i %i %i %s 0x%x 0x%x %i\n", s, ds->surfaceType, occluder, hasPage ? page : -1, sh ? sh->name : "?",
			dsh ? dsh->contentFlags : 0, dsh ? dsh->surfaceFlags : 0, sh ? (int)sh->sort : -1 );

		if ( sh )
			ddgi_shader_albedo( sh, albedo );
		else
			VectorSet( albedo, 0.5f, 0.5f, 0.5f );
		{
			const float m = MAX( albedo[0], MAX( albedo[1], albedo[2] ) );
			if ( m > 0.0f )
				VectorScale( albedo, 1.0f / m, lightColor );
			else
				VectorSet( lightColor, 1, 1, 1 );
		}

		const uint32_t firstVert = (uint32_t)( b.positions.size() / 4 );
		if ( occluder ) {
			for ( i = 0; i < (int)sv.size(); i++ ) {
				b.positions.push_back( sv[i].xyz[0] );
				b.positions.push_back( sv[i].xyz[1] );
				b.positions.push_back( sv[i].xyz[2] );
				b.positions.push_back( 1.0f );
				b.lmuv.push_back( sv[i].lm[0] );
				b.lmuv.push_back( sv[i].lm[1] );
			}
		}

		for ( i = 0; i + 2 < (int)st.size(); i += 3 ) {
			const int a = st[i], c1 = st[i + 1], c2 = st[i + 2];
			vec3_t e1, e2, n, vn;
			if ( a < 0 || c1 < 0 || c2 < 0 || a >= (int)sv.size() || c1 >= (int)sv.size() || c2 >= (int)sv.size() )
				continue;

			VectorSubtract( sv[c1].xyz, sv[a].xyz, e1 );
			VectorSubtract( sv[c2].xyz, sv[a].xyz, e2 );
			CrossProduct( e1, e2, n );
			if ( VectorNormalize( n ) == 0.0f )
				continue;
			VectorAdd( sv[a].normal, sv[c1].normal, vn );
			VectorAdd( vn, sv[c2].normal, vn );
			if ( DotProduct( n, vn ) < 0.0f )
				VectorNegate( n, n );

			if ( occluder ) {
				std::vector<uint32_t> &ti = ( ds->surfaceType == MST_PATCH ) ? b.patchIndices : b.indices;
				std::vector<float> &tt = ( ds->surfaceType == MST_PATCH ) ? b.patchTris : b.tris;
				( ds->surfaceType == MST_PATCH ? b.patchTriSurf : b.triSurf ).push_back( s );
				ti.push_back( firstVert + a );
				ti.push_back( firstVert + c1 );
				ti.push_back( firstVert + c2 );
				tt.push_back( albedo[0] );
				tt.push_back( albedo[1] );
				tt.push_back( albedo[2] );
				// what a light fixture gives back to a probe ray that sees it
				tt.push_back( emits ? Com_Clamp( 0.0f, 4.0f, sh->surfaceLight / 1000.0f ) / MAX( 0.05f, MAX( albedo[0], MAX( albedo[1], albedo[2] ) ) ) : 0.0f );
				tt.push_back( n[0] );
				tt.push_back( n[1] );
				tt.push_back( n[2] );
				tt.push_back( hasPage ? (float)page : -1.0f );
			}
			if ( hasPage )
				ddgi_raster_triangle( b, page, &sv[a], &sv[c1], &sv[c2] );
			if ( emits )
				ddgi_add_area_lights( b, sv[a].xyz, sv[c1].xyz, sv[c2].xyz, n, lightColor, sh->surfaceLight );
		}
	}

	numVerts = (int)( b.positions.size() / 4 );
	ddgi.numSolidTris = (int)( b.indices.size() / 3 );
	b.indices.insert( b.indices.end(), b.patchIndices.begin(), b.patchIndices.end() );
	b.tris.insert( b.tris.end(), b.patchTris.begin(), b.patchTris.end() );
	b.triSurf.insert( b.triSurf.end(), b.patchTriSurf.begin(), b.patchTriSurf.end() );
	s_triDebug.clear();
	for ( size_t t = 0; t < b.triSurf.size(); t++ ) {
		for ( int k = 0; k < 3; k++ ) {
			const float *v = &b.positions[b.indices[t * 3 + k] * 4];
			s_triDebug.insert( s_triDebug.end(), v, v + 3 );
		}
		s_triDebug.push_back( (float)b.triSurf[t] );
	}
	numTris = (int)( b.indices.size() / 3 );
	if ( numTris == 0 )
		return;

	// gutter: an uncovered pixel next to a covered one takes its texel (2 baked luxels: 2 * lmScale rings)
	const int LM = ddgi.lmSize;
	for ( int ring = 0; ring < 2 * ddgi.lmScale; ring++ ) {
		std::vector<float> q = b.texQuality;
		for ( int p = 0; p < ddgi.numPages; p++ ) {
			for ( int y = 0; y < LM; y++ ) {
				for ( int x = 0; x < LM; x++ ) {
					const size_t pix = (size_t)p * LM * LM + y * LM + x;
					if ( q[pix] < 1e8f )
						continue;
					for ( int k = 0; k < 8; k++ ) {
						static const int dx[8] = { 1, -1, 0, 0, 1, 1, -1, -1 }, dy[8] = { 0, 0, 1, -1, 1, -1, 1, -1 };
						const int nx = x + dx[k], ny = y + dy[k];
						size_t npix;
						if ( nx < 0 || ny < 0 || nx >= LM || ny >= LM )
							continue;
						npix = (size_t)p * LM * LM + ny * LM + nx;
						if ( q[npix] >= 1e8f )
							continue;
						b.texQuality[pix] = 2.0f + (float)ring / ddgi.lmScale;
						b.texSurf[pix] = b.texSurf[npix];
						b.texWeight[pix] = b.texWeight[npix];
						b.texClass[pix] = DDGI_TEXEL_GUTTER;
						VectorCopy( &b.texPos[npix * 3], &b.texPos[pix * 3] );
						VectorCopy( &b.texNormal[npix * 3], &b.texNormal[pix * 3] );
						break;
					}
				}
			}
		}
	}

	std::vector<float> texels;
	for ( int pix = 0; pix < numPixels; pix++ ) {
		float t[8];
		uint32_t bits = (uint32_t)pix;
		if ( b.texQuality[pix] >= 1e8f )
			continue;
		VectorCopy( &b.texPos[pix * 3], t );
		Com_Memcpy( &t[3], &bits, 4 );
		VectorCopy( &b.texNormal[pix * 3], &t[4] );
		t[7] = b.texWeight[pix] + 2.0f * b.texClass[pix];	// the direct light's share (0.1 .. 1) + 2 * class
		texels.insert( texels.end(), t, t + 8 );
	}
	ddgi.numTexels = (int)( texels.size() / 8 );
	s_texelPixels.clear();
	for ( size_t t = 0; t < texels.size() / 8; t++ ) {
		uint32_t bits;
		Com_Memcpy( &bits, &texels[t * 8 + 3], 4 );
		s_texelPixels.push_back( bits );
	}
	// the baked lightmaps at DDGI's size, each luxel repeated (the fit and the comparison view read them by DDGI pixel)
	s_bakedRaw.resize( (size_t)numPixels * 3 );
	for ( int p = 0; p < ddgi.numPages; p++ ) {
		for ( int y = 0; y < ddgi.lmSize; y++ ) {
			for ( int x = 0; x < ddgi.lmSize; x++ ) {
				const byte *src = lmData + ( (size_t)p * DDGI_LM_SIZE * DDGI_LM_SIZE + ( y / ddgi.lmScale ) * DDGI_LM_SIZE + x / ddgi.lmScale ) * 3;
				Com_Memcpy( &s_bakedRaw[( (size_t)p * ddgi.lmSize * ddgi.lmSize + y * ddgi.lmSize + x ) * 3], src, 3 );
			}
		}
	}
	s_texelDebug.assign( (size_t)numPixels * 8, 0.0f );
	for ( int pix = 0; pix < numPixels; pix++ ) {
		VectorCopy( &b.texPos[pix * 3], &s_texelDebug[pix * 8] );
		VectorCopy( &b.texNormal[pix * 3], &s_texelDebug[pix * 8 + 3] );
		s_texelDebug[pix * 8 + 6] = b.texQuality[pix] + ( b.texClass[pix] == DDGI_TEXEL_SOLID ? 100.0f : 0.0f );
		s_texelDebug[pix * 8 + 7] = (float)b.texSurf[pix];
	}

	// lights: the surface lights are in already
	const int numAreaLights = (int)( b.lights.size() / 16 );
	ddgi_load_light_entities( b, (const char *)( base + L[LUMP_ENTITIES].fileofs ), L[LUMP_ENTITIES].filelen );
	ddgi.numLights = (int)( b.lights.size() / 16 );
	s_lightDebug = b.lights;

	// light cells: the lights whose reach overlaps each cell
	ddgiParams_t params;
	Com_Memset( &params, 0, sizeof( params ) );
	for ( i = 0; i < 3; i++ ) {
		params.cellOrigin[i] = mins[i] - 64.0f;
		params.cellDims[i] = MAX( 1, (int)ceil( ( maxs[i] - mins[i] + 128.0f ) / DDGI_CELL_SIZE ) );
	}
	params.cellOrigin[3] = DDGI_CELL_SIZE;
	params.cellDims[3] = ddgi.numLights;
	const int numCells = params.cellDims[0] * params.cellDims[1] * params.cellDims[2];
	std::vector<std::vector<uint32_t>> cellLights( numCells );
	for ( int li = 0; li < ddgi.numLights; li++ ) {
		const float *l = &b.lights[li * 16];
		int c0[3], c1[3], x, y, z;
		for ( i = 0; i < 3; i++ ) {
			c0[i] = MAX( 0, (int)floor( ( l[i] - l[7] - params.cellOrigin[i] ) / DDGI_CELL_SIZE ) );
			c1[i] = MIN( params.cellDims[i] - 1, (int)floor( ( l[i] + l[7] - params.cellOrigin[i] ) / DDGI_CELL_SIZE ) );
		}
		for ( z = c0[2]; z <= c1[2]; z++ ) {
			for ( y = c0[1]; y <= c1[1]; y++ ) {
				for ( x = c0[0]; x <= c1[0]; x++ ) {
					// sphere against the cell's box
					float d2 = 0.0f;
					const float cmin[3] = { params.cellOrigin[0] + x * DDGI_CELL_SIZE, params.cellOrigin[1] + y * DDGI_CELL_SIZE, params.cellOrigin[2] + z * DDGI_CELL_SIZE };
					for ( i = 0; i < 3; i++ ) {
						const float v = l[i] < cmin[i] ? cmin[i] - l[i] : ( l[i] > cmin[i] + DDGI_CELL_SIZE ? l[i] - cmin[i] - DDGI_CELL_SIZE : 0.0f );
						d2 += v * v;
					}
					if ( d2 <= l[7] * l[7] )
						cellLights[x + params.cellDims[0] * ( y + params.cellDims[1] * z )].push_back( li );
				}
			}
		}
	}
	std::vector<uint32_t> cells( numCells * 2 ), lightList;
	for ( int c = 0; c < numCells; c++ ) {
		cells[c * 2 + 0] = (uint32_t)lightList.size();
		cells[c * 2 + 1] = (uint32_t)cellLights[c].size();
		lightList.insert( lightList.end(), cellLights[c].begin(), cellLights[c].end() );
	}

	// probes: a grid over the world, the ones in solid space left out
	{
		const float sizeX = maxs[0] - mins[0], sizeY = maxs[1] - mins[1], sizeZ = maxs[2] - mins[2];
		float sp = r_ddgiSpacing->value > 0.0f ? r_ddgiSpacing->value : 96.0f;
		int nx, ny, nz;
		for ( ;; ) {
			nx = (int)ceil( sizeX / sp ) + 1;
			ny = (int)ceil( sizeY / sp ) + 1;
			nz = (int)ceil( sizeZ / sp ) + 1;
			if ( (int64_t)nx * ny * nz <= DDGI_MAX_PROBES )
				break;
			sp *= 1.1f;
		}
		ddgi.spacing = sp;
		ddgi.numProbes = nx * ny * nz;
		params.gridOrigin[0] = mins[0];
		params.gridOrigin[1] = mins[1];
		params.gridOrigin[2] = mins[2];
		params.gridSpacing[0] = params.gridSpacing[1] = params.gridSpacing[2] = sp;
		params.gridSpacing[3] = sp * 1.5f * 1.732f;
		params.gridDims[0] = nx;
		params.gridDims[1] = ny;
		params.gridDims[2] = nz;
		params.gridDims[3] = MIN( 256, ddgi.numProbes );
	}
	std::vector<uint32_t> state( ddgi.numProbes, 0 ), active;
	s_probeInSolid.assign( ddgi.numProbes, 0 );
	for ( int p = 0; p < ddgi.numProbes; p++ ) {
		const int x = p % params.gridDims[0], y = ( p / params.gridDims[0] ) % params.gridDims[1], z = p / ( params.gridDims[0] * params.gridDims[1] );
		vec3_t pos;
		mnode_t *leaf;
		pos[0] = params.gridOrigin[0] + x * ddgi.spacing;
		pos[1] = params.gridOrigin[1] + y * ddgi.spacing;
		pos[2] = params.gridOrigin[2] + z * ddgi.spacing;
		leaf = ddgi_point_in_leaf( *w, pos );
		if ( leaf->cluster < 0 ) {
			s_probeInSolid[p] = 1;
			continue;
		}
		state[p] = 1;
		active.push_back( p );
	}
	ddgi.numActive = (int)active.size();
	if ( ddgi.numActive == 0 )
		return;

	params.counts[0] = ddgi.numProbes;
	params.counts[1] = ddgi.numActive;
	params.counts[2] = ddgi.numTexels;
	params.counts[3] = DDGI_RAYS;
	if ( VectorLength( tr.sunLight ) > 0.0f ) {
		VectorCopy( tr.sunDirection, params.sunDir );
		params.sunDir[3] = 1.0f;
		VectorScale( tr.sunLight, 1.0f / 255.0f, params.sunColor );
	}
	params.lm[0] = ddgi.numPages;
	params.lm[1] = ddgi.lmSize;
	params.lm[2] = MAX( 0, r_mapOverBrightBits->integer - tr.overbrightBits );
	params.lm[3] = r_ddgiPatchShadows->integer ? 0xFF : 0x01;	// q3map: curves cast no shadows

	// the baked lightmaps, as the images hold them, at DDGI's size (each luxel repeated): what the probe rays see
	// until the direct light is complete, and what r_ddgiDebug 3 compares with
	std::vector<uint32_t> baked( numPixels );
	for ( int pix = 0; pix < numPixels; pix++ ) {
		byte in[4] = { s_bakedRaw[pix * 3 + 0], s_bakedRaw[pix * 3 + 1], s_bakedRaw[pix * 3 + 2], 255 }, out[4];
		R_ColorShiftLightingBytes( in, out, qfalse );
		baked[pix] = out[0] | ( out[1] << 8 ) | ( out[2] << 16 ) | ( 255u << 24 );
	}

	// GPU
	const VkBufferUsageFlags ssbo = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	const VkBufferUsageFlags asInput = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
	ddgi_create_buffer_data( &ddgi.positions, b.positions.data(), b.positions.size() * 4, ssbo | asInput );
	ddgi_create_buffer_data( &ddgi.indices, b.indices.data(), b.indices.size() * 4, ssbo | asInput );
	ddgi_create_buffer_data( &ddgi.tris, b.tris.data(), b.tris.size() * 4, ssbo );
	ddgi_create_buffer_data( &ddgi.lmuv, b.lmuv.data(), b.lmuv.size() * 4, ssbo );
	ddgi_create_buffer_data( &ddgi.lights, b.lights.empty() ? NULL : b.lights.data(), b.lights.size() * 4, ssbo );
	ddgi_create_buffer_data( &ddgi.cells, cells.data(), cells.size() * 4, ssbo );
	ddgi_create_buffer_data( &ddgi.lightList, lightList.empty() ? NULL : lightList.data(), lightList.size() * 4, ssbo );
	ddgi_create_buffer( &ddgi.rayData, (VkDeviceSize)DDGI_MAX_PROBES * DDGI_RAYS * 16 / 8, ssbo, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT );
	ddgi_create_buffer_data( &ddgi.probeState, state.data(), state.size() * 4, ssbo );
	ddgi_create_buffer_data( &ddgi.activeProbes, active.data(), active.size() * 4, ssbo );
	ddgi_create_buffer_data( &ddgi.texels, texels.data(), texels.size() * 4, ssbo );
	ddgi_create_buffer( &ddgi.direct, (VkDeviceSize)numPixels * 16, ssbo, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT );
	ddgi_create_buffer_data( &ddgi.lmOut, baked.data(), baked.size() * 4, ssbo | VK_BUFFER_USAGE_TRANSFER_SRC_BIT );
	ddgi_create_buffer_data( &ddgi.baked, baked.data(), baked.size() * 4, ssbo | VK_BUFFER_USAGE_TRANSFER_SRC_BIT );
	ddgi_create_buffer_data( &ddgi.params, &params, sizeof( params ), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT );

	// DDGI's own image of each lightmap page (the baked lightmaps' images stay as they are): the draws bind it
	// instead of the baked one while DDGI lights the map (vk_bind -> vk_ddgi_lightmap_image). Same flags as the
	// baked ones; their lifetime is the same (the images of a map go together)
	s_images.assign( ddgi.numPages, NULL );
	for ( int p = 0; p < ddgi.numPages; p++ ) {
		image_t *bakedImage = tr.lightmaps[p];
		if ( !bakedImage || !bakedImage->handle )
			continue;
		s_images[p] = R_CreateImage( va( "$ddgi/lightmap%d_%d", p, ddgi.lmSize ), (byte *)&baked[(size_t)p * ddgi.lmSize * ddgi.lmSize],
			ddgi.lmSize, ddgi.lmSize, IMGFLAG_NOLIGHTSCALE | IMGFLAG_NO_COMPRESSION | IMGFLAG_LIGHTMAP | IMGFLAG_NOSCALE | IMGFLAG_CLAMPTOEDGE );
		bakedImage->ddgiImage = s_images[p];
	}
	ddgi_create_buffer( &ddgi.probeSummary, (VkDeviceSize)ddgi.numProbes * 16, ssbo, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT );
	VK_CHECK( qvkMapMemory( vk.device, ddgi.probeSummary.memory, 0, VK_WHOLE_SIZE, 0, (void **)&ddgi.probeSummaryPtr ) );
	Com_Memset( ddgi.probeSummaryPtr, 0, (size_t)ddgi.numProbes * 16 );
	ddgi.gridOrigin[0] = params.gridOrigin[0]; ddgi.gridOrigin[1] = params.gridOrigin[1]; ddgi.gridOrigin[2] = params.gridOrigin[2];
	ddgi.gridDims[0] = params.gridDims[0]; ddgi.gridDims[1] = params.gridDims[1]; ddgi.gridDims[2] = params.gridDims[2];

	{
		const int ppr = params.gridDims[3];
		const int rows = ( ddgi.numProbes + ppr - 1 ) / ppr;
		VkCommandBuffer cmd;
		VkClearColorValue zero;
		VkImageSubresourceRange range;

		ddgi_create_image( ppr * DDGI_IRR_TILE, rows * DDGI_IRR_TILE, VK_FORMAT_R16G16B16A16_SFLOAT, &ddgi.irrImage, &ddgi.irrMemory, &ddgi.irrView );
		ddgi_create_image( ppr * DDGI_DIST_TILE, rows * DDGI_DIST_TILE, VK_FORMAT_R16G16_SFLOAT, &ddgi.distImage, &ddgi.distMemory, &ddgi.distView );

		Com_Memset( &zero, 0, sizeof( zero ) );
		Com_Memset( &range, 0, sizeof( range ) );
		range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		range.levelCount = 1;
		range.layerCount = 1;
		cmd = vk_begin_command_buffer();
		ddgi_image_to_general( cmd, ddgi.irrImage );
		ddgi_image_to_general( cmd, ddgi.distImage );
		pCmdClearColorImage( cmd, ddgi.irrImage, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range );
		pCmdClearColorImage( cmd, ddgi.distImage, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range );
		vk_end_command_buffer( cmd, __func__ );
	}

	ddgi_build_acceleration( numVerts, numTris );
	ddgi_create_descriptors();

	ddgi.pDirect = ddgi_create_pipeline( ddgi_direct_spv, sizeof( ddgi_direct_spv ), "ddgi direct" );
	ddgi.pTrace = ddgi_create_pipeline( ddgi_trace_spv, sizeof( ddgi_trace_spv ), "ddgi trace" );
	ddgi.pBlendIrr = ddgi_create_pipeline( ddgi_blend_spv, sizeof( ddgi_blend_spv ), "ddgi blend irradiance" );
	ddgi.pBlendDist = ddgi_create_pipeline( ddgi_blend_dist_spv, sizeof( ddgi_blend_dist_spv ), "ddgi blend distance" );
	ddgi.pLightmap = ddgi_create_pipeline( ddgi_lightmap_spv, sizeof( ddgi_lightmap_spv ), "ddgi lightmap" );

	{
		VkQueryPoolCreateInfo qdesc;
		VkPhysicalDeviceProperties props;
		Com_Memset( &qdesc, 0, sizeof( qdesc ) );
		qdesc.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
		qdesc.queryType = VK_QUERY_TYPE_TIMESTAMP;
		qdesc.queryCount = NUM_COMMAND_BUFFERS * DDGI_TS;
		VK_CHECK( pCreateQueryPool( vk.device, &qdesc, NULL, &ddgi.queries ) );
		qvkGetPhysicalDeviceProperties( vk.physical_device, &props );
		ddgi.timestampPeriod = props.limits.timestampPeriod;
	}

	ddgi.ready = qtrue;
	ddgi.showingBaked = qtrue;	// the draws bind the baked lightmaps until the direct light is complete

	ri.Printf( PRINT_ALL, "DDGI: %i triangles, %i lightmap texels in %i pages of %i (baked %i), %i lights (%i of surfaces), %i light refs in %i cells, "
		"%i of %i probes active (spacing %.0f), %i ms\n",
		numTris, ddgi.numTexels, ddgi.numPages, ddgi.lmSize, DDGI_LM_SIZE,ddgi.numLights, numAreaLights, (int)lightList.size(), numCells,
		ddgi.numActive, ddgi.numProbes, ddgi.spacing, (int)( ri.Milliseconds() - start ) );
}

/*
=============================================================================
per frame
=============================================================================
*/

// DDGI's lightmap images, from the lightmap pass's output
static void ddgi_copy_to_lightmaps( VkCommandBuffer cmd, const ddgiBuffer_t *src )
{
	int p;

	ddgi_barrier( cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT );

	for ( p = 0; p < ddgi.numPages && p < (int)s_images.size(); p++ ) {
		image_t *img = s_images[p];
		VkBufferImageCopy region;
		if ( !img || !img->handle )
			continue;
		Com_Memset( &region, 0, sizeof( region ) );
		region.bufferOffset = (VkDeviceSize)p * ddgi.lmSize * ddgi.lmSize * 4;
		region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		region.imageSubresource.layerCount = 1;
		region.imageExtent.width = ddgi.lmSize;
		region.imageExtent.height = ddgi.lmSize;
		region.imageExtent.depth = 1;
		vk_record_image_layout_transition( cmd, img->handle, VK_IMAGE_ASPECT_COLOR_BIT,
			VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, 0 );
		qvkCmdCopyBufferToImage( cmd, src->buffer, img->handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region );
		vk_record_image_layout_transition( cmd, img->handle, VK_IMAGE_ASPECT_COLOR_BIT,
			VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, 0 );
	}
}

static void ddgi_random_rotation( float rot[3][4] )
{
	// a random unit quaternion (Shoemake)
	const float u1 = rand() / (float)RAND_MAX, u2 = rand() / (float)RAND_MAX * 2.0f * M_PI, u3 = rand() / (float)RAND_MAX * 2.0f * M_PI;
	const float a = sqrtf( 1.0f - u1 ), c = sqrtf( u1 );
	const float x = a * sinf( u2 ), y = a * cosf( u2 ), z = c * sinf( u3 ), w = c * cosf( u3 );

	// columns of the matrix (GLSL mat3 from three vec4 columns)
	rot[0][0] = 1 - 2 * ( y * y + z * z ); rot[0][1] = 2 * ( x * y + w * z );     rot[0][2] = 2 * ( x * z - w * y );     rot[0][3] = 0;
	rot[1][0] = 2 * ( x * y - w * z );     rot[1][1] = 1 - 2 * ( x * x + z * z ); rot[1][2] = 2 * ( y * z + w * x );     rot[1][3] = 0;
	rot[2][0] = 2 * ( x * z + w * y );     rot[2][1] = 2 * ( y * z - w * x );     rot[2][2] = 1 - 2 * ( x * x + y * y ); rot[2][3] = 0;
}

void vk_ddgi_frame( VkCommandBuffer cmd )
{
	ddgiPush_t pc;
	int mode, count;

	if ( !ddgi.ready || !tr.world )
		return;

	mode = r_ddgiMode->integer;
	const int debug = r_ddgiDebug->integer;
	if ( debug >= 1 && debug <= 4 ) {
		static const int debugModes[4] = { 2, 3, 5, 6 };	// direct, indirect, against baked, texels
		mode = debugModes[debug - 1];
	} else if ( debug >= 5 && mode <= 0 ) {
		mode = 1;	// the probes are updated only while DDGI lights the map
	}
	if ( mode <= 0 ) {
		ddgi.showingBaked = qtrue;	// the draws bind the baked lightmaps' own images again (vk_ddgi_lightmap_image)
		return;
	}

	// the slot's timestamps from its last use (its fence has been waited on)
	const int slot = vk.cmd_index;
	if ( ddgi.queryWritten[slot] ) {
		uint64_t ts[DDGI_TS];
		if ( pGetQueryPoolResults( vk.device, ddgi.queries, slot * DDGI_TS, DDGI_TS, sizeof( ts ), ts, sizeof( uint64_t ), VK_QUERY_RESULT_64_BIT ) == VK_SUCCESS ) {
			int t;
			for ( t = 1; t < DDGI_TS; t++ )
				ddgi.gpuMsSum[t] += ( ts[t] - ts[t - 1] ) * ddgi.timestampPeriod * 1e-6;
			ddgi.gpuMsSum[0] += ( ts[DDGI_TS - 1] - ts[0] ) * ddgi.timestampPeriod * 1e-6;
			if ( ++ddgi.gpuMsCount >= 200 ) {
				const double n = ddgi.gpuMsCount;
				if ( r_ddgiStats->integer )
					ri.Printf( PRINT_ALL, "DDGI: %.3f ms GPU per frame: trace %.3f, irradiance %.3f, distance %.3f, lightmap %.3f, copy %.3f (mean of %i)\n",
						ddgi.gpuMsSum[0] / n, ddgi.gpuMsSum[1] / n, ddgi.gpuMsSum[2] / n, ddgi.gpuMsSum[3] / n, ddgi.gpuMsSum[4] / n, ddgi.gpuMsSum[5] / n, ddgi.gpuMsCount );
				Com_Memset( ddgi.gpuMsSum, 0, sizeof( ddgi.gpuMsSum ) );
				ddgi.gpuMsCount = 0;
			}
		}
		ddgi.queryWritten[slot] = qfalse;
	}
	pCmdResetQueryPool( cmd, ddgi.queries, slot * DDGI_TS, DDGI_TS );
	pCmdWriteTimestamp( cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, ddgi.queries, slot * DDGI_TS );

	Com_Memset( &pc, 0, sizeof( pc ) );
	ddgi_random_rotation( pc.rot );
	pc.frame = ddgi.frame++;
	pc.mode = (uint32_t)mode;
	pc.hysteresis = Com_Clamp( 0.0f, 0.999f, r_ddgiHysteresis->value );
	pc.pointScale = r_ddgiScale->value;
	pc.areaScale = r_ddgiAreaScale->value;
	pc.sky = r_ddgiSky->value;
	pc.indirect = ( debug == 2 ) ? 1.0f : r_ddgiIndirect->value;	// the indirect light alone: unscaled
	pc.normalBias = ddgi.spacing * 0.1f;
	pc.viewBias = ddgi.spacing * 0.15f;

	// what the frames before wrote (lightmap copies, probes) before this one reads it
	ddgi_barrier( cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT,
		VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT );

	qvkCmdBindDescriptorSets( cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ddgi.layout, 0, 1, &ddgi.set, 0, NULL );

	// direct light of the texels: once, again when its scales change; a slice per frame
	// (one dispatch over a big map could run into the driver's timeout)
	if ( ddgi.directDone && ( pc.pointScale != ddgi.directPointScale || pc.areaScale != ddgi.directAreaScale ) ) {
		ddgi.directDone = qfalse;
		ddgi.directCursor = 0;
	}
	if ( !ddgi.directDone ) {
		const int slice = MIN( DDGI_DIRECT_SLICE, ddgi.numTexels - ddgi.directCursor );
		pc.texelOffset = (uint32_t)ddgi.directCursor;
		qvkCmdBindPipeline( cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ddgi.pDirect );
		qvkCmdPushConstants( cmd, ddgi.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof( pc ), &pc );
		pCmdDispatch( cmd, ( slice + 63 ) / 64, 1, 1 );
		ddgi_barrier( cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT );
		pc.texelOffset = 0;
		ddgi.directCursor += slice;
		if ( ddgi.directCursor >= ddgi.numTexels ) {
			ddgi.directDone = qtrue;
			ddgi.directPointScale = pc.pointScale;
			ddgi.directAreaScale = pc.areaScale;
		}
	}

	// probes: a slice of the active ones, round robin
	count = MIN( MAX( 1, r_ddgiProbes->integer ), ddgi.numActive );
	count = MIN( count, DDGI_MAX_PROBES / 8 );
	pc.probeOffset = (uint32_t)ddgi.probeCursor;
	pc.probeCount = (uint32_t)count;
	ddgi.probeCursor = ( ddgi.probeCursor + count ) % ddgi.numActive;

	qvkCmdBindPipeline( cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ddgi.pTrace );
	qvkCmdPushConstants( cmd, ddgi.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof( pc ), &pc );
	pCmdDispatch( cmd, ( count * DDGI_RAYS + 63 ) / 64, 1, 1 );
	pCmdWriteTimestamp( cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, ddgi.queries, slot * DDGI_TS + 1 );
	ddgi_barrier( cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT );

	qvkCmdBindPipeline( cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ddgi.pBlendIrr );
	qvkCmdPushConstants( cmd, ddgi.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof( pc ), &pc );
	pCmdDispatch( cmd, count, 1, 1 );
	pCmdWriteTimestamp( cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, ddgi.queries, slot * DDGI_TS + 2 );
	ddgi_barrier( cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT );

	qvkCmdBindPipeline( cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ddgi.pBlendDist );
	qvkCmdPushConstants( cmd, ddgi.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof( pc ), &pc );
	pCmdDispatch( cmd, count, 1, 1 );
	pCmdWriteTimestamp( cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, ddgi.queries, slot * DDGI_TS + 3 );
	ddgi_barrier( cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT );

	// r_ddgiDebug 5, 6: each probe's mean irradiance and state, read by the CPU when it draws them
	if ( debug == 5 || debug == 6 ) {
		ddgiPush_t spc = pc;
		spc.mode = 7;
		qvkCmdBindPipeline( cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ddgi.pLightmap );
		qvkCmdPushConstants( cmd, ddgi.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof( spc ), &spc );
		pCmdDispatch( cmd, ( ddgi.numProbes + 63 ) / 64, 1, 1 );
		ddgi_barrier( cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_HOST_READ_BIT );
	}

	// lightmap texels, then into DDGI's lightmap images (the baked lightmaps are drawn until the direct light is complete)
	if ( !ddgi.directDone ) {
		pCmdResetQueryPool( cmd, ddgi.queries, slot * DDGI_TS, DDGI_TS );	// no timing of these frames
		return;	// the images keep what they hold
	}
	ddgi.showingBaked = qfalse;
	qvkCmdBindPipeline( cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ddgi.pLightmap );
	qvkCmdPushConstants( cmd, ddgi.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof( pc ), &pc );
	pCmdDispatch( cmd, ( ddgi.numTexels + 63 ) / 64, 1, 1 );
	pCmdWriteTimestamp( cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, ddgi.queries, slot * DDGI_TS + 4 );

	ddgi_copy_to_lightmaps( cmd, &ddgi.lmOut );
	ddgi_barrier( cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT );

	pCmdWriteTimestamp( cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, ddgi.queries, slot * DDGI_TS + 5 );
	ddgi.queryWritten[slot] = qtrue;
}

/*
=============================================================================
ddgi_fit: how close DDGI gets to the baked lightmaps

Per lightmap texel and colour channel, the baked value (raw, 0..1) against
three parts computed here: the light entities (r_ddgiScale 1), the surface
lights (r_ddgiAreaScale 1) and the probes' irradiance (r_ddgiIndirect 1).
Least squares give the scales that match best; "ddgi_fit apply" sets them.
Texels the baking saturated (a channel at 250 or more) are left out.
=============================================================================
*/

/*
=============================================================================
r_ddgiDebug
=============================================================================
*/

// 1..4: the lightmaps alone (textures white), as r_lightmap, which is a cheat
qboolean vk_ddgi_lightmap_view( void )
{
	return ( ddgi.ready && r_ddgiDebug->integer >= 1 && r_ddgiDebug->integer <= 4 ) ? qtrue : qfalse;
}

// the world's triangles as DDGI built them, for the dynamic lights' shadows (vk_dlight_shadow.cpp); null before a map has them
VkAccelerationStructureKHR vk_ddgi_tlas( void )
{
	return ddgi.ready ? ddgi.tlas : VK_NULL_HANDLE;
}

// vk_bind of a baked lightmap: DDGI's finer image of that page while DDGI lights the map, else the baked one
image_t *vk_ddgi_lightmap_image( image_t *baked )
{
	if ( !ddgi.ready || ddgi.showingBaked || !baked->ddgiImage )
		return baked;
	return baked->ddgiImage;
}

static void ddgi_debug_flush( uint32_t pipeline )
{
	if ( tess.numIndexes > 0 ) {
		vk_bind_index();
		vk_bind_pipeline( pipeline );
		vk_bind_geometry( TESS_XYZ | TESS_RGBA0 | TESS_ST0 );
		vk_draw_geometry( DEPTH_RANGE_NORMAL, qtrue );
	}
	tess.numVertexes = 0;
	tess.numIndexes = 0;
}

// 5, 6: the probes around the view as small octahedra, by their light (the mean of their irradiance)
// or by state: green on, red in a solid leaf, yellow switched off (it saw too many backfaces)
void vk_ddgi_debug_draw( void )
{
	const int debug = r_ddgiDebug->integer;
	static const float dirs[6][3] = { { 0, 0, 1 }, { 1, 0, 0 }, { 0, 1, 0 }, { -1, 0, 0 }, { 0, -1, 0 }, { 0, 0, -1 } };
	static const float shade[6] = { 1.0f, 0.8f, 0.7f, 0.6f, 0.7f, 0.45f };
	static const int faces[8][3] = { { 0, 1, 2 }, { 0, 2, 3 }, { 0, 3, 4 }, { 0, 4, 1 }, { 5, 2, 1 }, { 5, 3, 2 }, { 5, 4, 3 }, { 5, 1, 4 } };
	Vk_Pipeline_Def def;
	uint32_t pipeline;
	int lo[3], hi[3], x, y, z, k;
	float radius, range;

	if ( !ddgi.ready || ( debug != 5 && debug != 6 ) || !ddgi.probeSummaryPtr )
		return;
	if ( backEnd.refdef.rdflags & RDF_NOWORLDMODEL || backEnd.viewParms.portalView != PV_NONE )
		return;

	Com_Memset( &def, 0, sizeof( def ) );
	def.state_bits = GLS_DEPTHMASK_TRUE;
	def.shader_type = TYPE_SINGLE_TEXTURE;
	def.face_culling = CT_TWO_SIDED;
	pipeline = vk_find_pipeline_ext( 0, &def, qfalse );

	tess.numVertexes = 0;
	tess.numIndexes = 0;
	tess.svars.texcoordPtr[0] = tess.svars.texcoords[0];
	vk_bind( tr.whiteImage );
	Com_Memcpy( vk_world.modelview_transform, backEnd.viewParms.world.modelViewMatrix, 64 );
	vk_update_mvp( NULL );

	radius = ddgi.spacing * 0.08f;
	range = MAX( 1500.0f, ddgi.spacing * 12.0f );
	for ( k = 0; k < 3; k++ ) {
		lo[k] = MAX( 0, (int)floor( ( backEnd.viewParms.ori.origin[k] - range - ddgi.gridOrigin[k] ) / ddgi.spacing ) );
		hi[k] = MIN( ddgi.gridDims[k] - 1, (int)ceil( ( backEnd.viewParms.ori.origin[k] + range - ddgi.gridOrigin[k] ) / ddgi.spacing ) );
	}

	for ( z = lo[2]; z <= hi[2]; z++ ) {
		for ( y = lo[1]; y <= hi[1]; y++ ) {
			for ( x = lo[0]; x <= hi[0]; x++ ) {
				const int index = x + ddgi.gridDims[0] * ( y + ddgi.gridDims[1] * z );
				const float *sum = &ddgi.probeSummaryPtr[index * 4];
				const qboolean on = ( (int)sum[3] & 1 ) ? qtrue : qfalse;
				vec3_t pos, d;
				float color[3];

				pos[0] = ddgi.gridOrigin[0] + x * ddgi.spacing;
				pos[1] = ddgi.gridOrigin[1] + y * ddgi.spacing;
				pos[2] = ddgi.gridOrigin[2] + z * ddgi.spacing;
				VectorSubtract( pos, backEnd.viewParms.ori.origin, d );
				if ( DotProduct( d, d ) > range * range )
					continue;

				if ( debug == 5 ) {
					if ( !on )
						continue;
					for ( k = 0; k < 3; k++ )
						color[k] = Com_Clamp( 0.0f, 1.0f, sum[k] * 2.0f );	// lightmap units, brighter
				} else if ( on ) {
					VectorSet( color, 0.1f, 0.9f, 0.1f );
				} else if ( index < (int)s_probeInSolid.size() && s_probeInSolid[index] ) {
					VectorSet( color, 0.9f, 0.1f, 0.1f );
				} else {
					VectorSet( color, 0.95f, 0.85f, 0.1f );
				}

				if ( tess.numVertexes + 6 > SHADER_MAX_VERTEXES || tess.numIndexes + 24 > SHADER_MAX_INDEXES )
					ddgi_debug_flush( pipeline );
				const int first = tess.numVertexes;
				for ( k = 0; k < 6; k++ ) {
					VectorMA( pos, radius, dirs[k], tess.xyz[first + k] );
					tess.svars.colors[0][first + k][0] = (byte)( 255.0f * color[0] * shade[k] );
					tess.svars.colors[0][first + k][1] = (byte)( 255.0f * color[1] * shade[k] );
					tess.svars.colors[0][first + k][2] = (byte)( 255.0f * color[2] * shade[k] );
					tess.svars.colors[0][first + k][3] = 255;
					tess.svars.texcoords[0][first + k][0] = 0.5f;
					tess.svars.texcoords[0][first + k][1] = 0.5f;
				}
				for ( k = 0; k < 8; k++ ) {
					tess.indexes[tess.numIndexes++] = first + faces[k][0];
					tess.indexes[tess.numIndexes++] = first + faces[k][1];
					tess.indexes[tess.numIndexes++] = first + faces[k][2];
				}
				tess.numVertexes += 6;
			}
		}
	}
	ddgi_debug_flush( pipeline );
}

static void ddgi_fit_pass( VkPipeline pipeline, ddgiPush_t *pc, int texels, ddgiBuffer_t *readback, std::vector<float> &out )
{
	int offset;
	void *ptr;

	for ( offset = 0; offset < texels; offset += DDGI_DIRECT_SLICE ) {
		VkCommandBuffer cmd = vk_begin_command_buffer();
		const int slice = MIN( DDGI_DIRECT_SLICE, texels - offset );
		pc->texelOffset = (uint32_t)offset;
		qvkCmdBindDescriptorSets( cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ddgi.layout, 0, 1, &ddgi.set, 0, NULL );
		qvkCmdBindPipeline( cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline );
		qvkCmdPushConstants( cmd, ddgi.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof( *pc ), pc );
		pCmdDispatch( cmd, pipeline == ddgi.pLightmap ? ( texels + 63 ) / 64 : ( slice + 63 ) / 64, 1, 1 );
		vk_end_command_buffer( cmd, __func__ );
		if ( pipeline == ddgi.pLightmap )
			break;	// one dispatch over all texels, no slices
	}
	pc->texelOffset = 0;

	{
		VkCommandBuffer cmd = vk_begin_command_buffer();
		VkBufferCopy region;
		ddgi_barrier( cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT );
		region.srcOffset = 0;
		region.dstOffset = 0;
		region.size = ddgi.direct.size;
		pCmdCopyBuffer( cmd, ddgi.direct.buffer, readback->buffer, 1, &region );
		vk_end_command_buffer( cmd, __func__ );
	}

	VK_CHECK( qvkMapMemory( vk.device, readback->memory, 0, VK_WHOLE_SIZE, 0, &ptr ) );
	out.assign( (const float *)ptr, (const float *)ptr + ddgi.direct.size / 4 );
	qvkUnmapMemory( vk.device, readback->memory );
}

// solves A x = b for 3x3 (Gaussian elimination); false if singular
static qboolean ddgi_solve3( double A[3][3], double b[3], double x[3] )
{
	int i, j, k;
	for ( i = 0; i < 3; i++ ) {
		int piv = i;
		for ( j = i + 1; j < 3; j++ )
			if ( fabs( A[j][i] ) > fabs( A[piv][i] ) ) piv = j;
		if ( fabs( A[piv][i] ) < 1e-12 )
			return qfalse;
		for ( k = 0; k < 3; k++ ) { double t = A[i][k]; A[i][k] = A[piv][k]; A[piv][k] = t; }
		{ double t = b[i]; b[i] = b[piv]; b[piv] = t; }
		for ( j = i + 1; j < 3; j++ ) {
			const double f = A[j][i] / A[i][i];
			for ( k = i; k < 3; k++ ) A[j][k] -= f * A[i][k];
			b[j] -= f * b[i];
		}
	}
	for ( i = 2; i >= 0; i-- ) {
		double s = b[i];
		for ( k = i + 1; k < 3; k++ ) s -= A[i][k] * x[k];
		x[i] = s / A[i][i];
	}
	return qtrue;
}

// a gutter pixel (no texel of its own, a copy of a neighbour's): never sampled, left out of the fit
static qboolean ddgi_texel_gutter( uint32_t pix )
{
	return ( (size_t)pix * 8 + 6 < s_texelDebug.size() && fmodf( s_texelDebug[pix * 8 + 6], 100.0f ) >= 2.0f ) ? qtrue : qfalse;
}

void vk_ddgi_fit_f( void )
{
	std::vector<float> P, A, I;
	ddgiBuffer_t readback;
	ddgiPush_t pc;
	double AtA[3][3], Atb[3], x[3], AtA2[3][3], Atb2[3], x2[3];
	double sumY = 0, sumY2 = 0, n = 0;
	size_t t;
	int i, j, c;

	if ( !ddgi.ready ) {
		ri.Printf( PRINT_ALL, "ddgi_fit: DDGI is not running (r_ddgi 1, a map with lightmaps)\n" );
		return;
	}

	Com_Memset( &readback, 0, sizeof( readback ) );
	ddgi_create_buffer( &readback, ddgi.direct.size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT );

	Com_Memset( &pc, 0, sizeof( pc ) );
	pc.rot[0][0] = pc.rot[1][1] = pc.rot[2][2] = 1.0f;
	pc.normalBias = ddgi.spacing * 0.1f;
	pc.viewBias = ddgi.spacing * 0.15f;
	pc.indirect = 1.0f;

	pc.pointScale = 1.0f; pc.areaScale = 0.0f;
	ddgi_fit_pass( ddgi.pDirect, &pc, ddgi.numTexels, &readback, P );
	pc.pointScale = 0.0f; pc.areaScale = 1.0f;
	ddgi_fit_pass( ddgi.pDirect, &pc, ddgi.numTexels, &readback, A );
	pc.mode = 4;
	ddgi_fit_pass( ddgi.pLightmap, &pc, ddgi.numTexels, &readback, I );

	ddgi_destroy_buffer( &readback );
	ddgi.directDone = qfalse;	// the direct light buffer was used for this
	ddgi.directCursor = 0;

	Com_Memset( AtA, 0, sizeof( AtA ) ); Com_Memset( Atb, 0, sizeof( Atb ) );
	for ( t = 0; t < s_texelPixels.size(); t++ ) {
		const uint32_t pix = s_texelPixels[t];
		const byte *raw = &s_bakedRaw[pix * 3];
		if ( raw[0] >= 250 || raw[1] >= 250 || raw[2] >= 250 || ddgi_texel_gutter( pix ) )
			continue;
		for ( c = 0; c < 3; c++ ) {
			const double v[3] = { P[pix * 4 + c], A[pix * 4 + c], I[pix * 4 + c] };
			const double y = raw[c] / 255.0;
			for ( i = 0; i < 3; i++ ) {
				for ( j = 0; j < 3; j++ )
					AtA[i][j] += v[i] * v[j];
				Atb[i] += v[i] * y;
			}
			sumY += y; sumY2 += y * y; n++;
		}
	}
	if ( n == 0 ) {
		ri.Printf( PRINT_ALL, "ddgi_fit: no texels\n" );
		return;
	}

	Com_Memcpy( AtA2, AtA, sizeof( AtA ) ); Com_Memcpy( Atb2, Atb, sizeof( Atb ) );
	if ( !ddgi_solve3( AtA2, Atb2, x ) ) {
		ri.Printf( PRINT_ALL, "ddgi_fit: no solution\n" );
		return;
	}
	// without the probes: 2x2 (the third row and column made trivial)
	Com_Memcpy( AtA2, AtA, sizeof( AtA ) ); Com_Memcpy( Atb2, Atb, sizeof( Atb ) );
	AtA2[2][0] = AtA2[2][1] = AtA2[0][2] = AtA2[1][2] = 0; AtA2[2][2] = 1; Atb2[2] = 0;
	if ( !ddgi_solve3( AtA2, Atb2, x2 ) )
		x2[0] = x2[1] = x2[2] = 0;

	// errors (raw lightmap steps, 0..255) of: the current cvars, both fits
	{
		const double cur[3] = { r_ddgiScale->value, r_ddgiAreaScale->value, r_ddgiIndirect->value };
		const double *sets[3] = { cur, x, x2 };
		const char *names[3] = { "current cvars", "fit", "fit without probes" };
		const double mean = sumY / n, var = sumY2 / n - mean * mean;
		int s;
		ri.Printf( PRINT_ALL, "ddgi_fit: %i texels, baked mean %.1f (raw 0..255)\n", (int)( n / 3 ), mean * 255.0 );
		for ( s = 0; s < 3; s++ ) {
			double se = 0, ae = 0, bias = 0;
			for ( t = 0; t < s_texelPixels.size(); t++ ) {
				const uint32_t pix = s_texelPixels[t];
				const byte *raw = &s_bakedRaw[pix * 3];
				if ( raw[0] >= 250 || raw[1] >= 250 || raw[2] >= 250 || ddgi_texel_gutter( pix ) )
					continue;
				for ( c = 0; c < 3; c++ ) {
					const double pred = sets[s][0] * P[pix * 4 + c] + sets[s][1] * A[pix * 4 + c] + sets[s][2] * I[pix * 4 + c];
					const double e = pred - raw[c] / 255.0;
					se += e * e; ae += fabs( e ); bias += e;
				}
			}
			ri.Printf( PRINT_ALL, "  %-20s r_ddgiScale %.3f r_ddgiAreaScale %.3f r_ddgiIndirect %.3f: rmse %.2f, mean abs %.2f, bias %+.2f, R2 %.3f\n",
				names[s], sets[s][0], sets[s][1], sets[s][2], sqrt( se / n ) * 255.0, ae / n * 255.0, bias / n * 255.0, var > 0 ? 1.0 - ( se / n ) / var : 0.0 );
		}
	}

	if ( ri.Cmd_Argc() > 1 && !Q_stricmp( ri.Cmd_Argv( 1 ), "dump" ) ) {
		// per lightmap pixel: entities rgb, surfaces rgb, probes rgb (floats), baked rgb (bytes as floats), has texel
		const int numPixels = ddgi.numPages * ddgi.lmSize * ddgi.lmSize;
		std::vector<float> out( (size_t)numPixels * 13, 0.0f );
		for ( int pix = 0; pix < numPixels; pix++ ) {
			for ( c = 0; c < 3; c++ ) {
				out[pix * 13 + c] = P[pix * 4 + c];
				out[pix * 13 + 3 + c] = A[pix * 4 + c];
				out[pix * 13 + 6 + c] = I[pix * 4 + c];
				out[pix * 13 + 9 + c] = s_bakedRaw[pix * 3 + c];
			}
		}
		for ( t = 0; t < s_texelPixels.size(); t++ )
			out[s_texelPixels[t] * 13 + 12] = 1.0f;
		ri.FS_WriteFile( "ddgi_fit.bin", out.data(), (int)( out.size() * 4 ) );
		ri.FS_WriteFile( "ddgi_tex.bin", s_texelDebug.data(), (int)( s_texelDebug.size() * 4 ) );
		ri.FS_WriteFile( "ddgi_surf.txt", s_surfDebug.c_str(), (int)s_surfDebug.size() );
		ri.FS_WriteFile( "ddgi_lights.bin", s_lightDebug.data(), (int)( s_lightDebug.size() * 4 ) );
		ri.FS_WriteFile( "ddgi_tris.bin", s_triDebug.data(), (int)( s_triDebug.size() * 4 ) );
		ri.Printf( PRINT_ALL, "ddgi_fit: wrote ddgi_fit.bin (%i pages of %ix%i, 13 floats per pixel)\n", ddgi.numPages, ddgi.lmSize, ddgi.lmSize );
	}

	if ( ri.Cmd_Argc() > 1 && !Q_stricmp( ri.Cmd_Argv( 1 ), "apply" ) ) {
		ri.Cvar_Set( "r_ddgiScale", va( "%.3f", MAX( 0.0, x[0] ) ) );
		ri.Cvar_Set( "r_ddgiAreaScale", va( "%.3f", MAX( 0.0, x[1] ) ) );
		ri.Cvar_Set( "r_ddgiIndirect", va( "%.3f", MAX( 0.0, x[2] ) ) );
		ri.Printf( PRINT_ALL, "ddgi_fit: applied\n" );
	}
}
