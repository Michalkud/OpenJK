/*
===========================================================================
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

// The cube map that screen-space reflections fall back to (r_ssrCube) where the screen has nothing to show.
//
// The front end (tr_scene.cpp, R_RenderSsrCubeFaces) adds views of the world from one point near the camera,
// 90 degrees each, one or more faces a frame. The back end draws each into a face of the cube being written,
// with the main pass's pipelines (the render pass here is compatible with it). When the sixth face is done,
// that cube is the one ssr.frag reads, and the other one is written next. The depth is kept too: ssr.frag
// marches the reflected ray through it, so that what the cube shows lands where it is in the room.
//
// Face layers follow Vulkan's cube map convention; ssr.frag looks a world direction (x, y, z) up as (x, z, y),
// which turns the cube's left-handed space into a right-handed one: every face is then an ordinary view.

#include "tr_local.h"

static void vk_ssr_cube_create_image( VkFormat format, VkImageUsageFlags usage, uint32_t mipLevels, VkImage *image )
{
	VkImageCreateInfo desc;

	Com_Memset( &desc, 0, sizeof( desc ) );
	desc.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	desc.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
	desc.imageType = VK_IMAGE_TYPE_2D;
	desc.format = format;
	desc.extent.width = vk.ssrCube.size;
	desc.extent.height = vk.ssrCube.size;
	desc.extent.depth = 1;
	desc.mipLevels = mipLevels;
	desc.arrayLayers = 6;
	desc.samples = VK_SAMPLE_COUNT_1_BIT;
	desc.tiling = VK_IMAGE_TILING_OPTIMAL;
	desc.usage = usage;
	desc.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	desc.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

	VK_CHECK( qvkCreateImage( vk.device, &desc, NULL, image ) );
}

static VkImageView vk_ssr_cube_create_view( VkImage image, VkFormat format, VkImageAspectFlags aspect,
	VkImageViewType type, uint32_t layer, uint32_t layers, uint32_t levels )
{
	VkImageViewCreateInfo desc;
	VkImageView view;

	Com_Memset( &desc, 0, sizeof( desc ) );
	desc.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	desc.image = image;
	desc.viewType = type;
	desc.format = format;
	desc.components.r = VK_COMPONENT_SWIZZLE_IDENTITY;
	desc.components.g = VK_COMPONENT_SWIZZLE_IDENTITY;
	desc.components.b = VK_COMPONENT_SWIZZLE_IDENTITY;
	desc.components.a = VK_COMPONENT_SWIZZLE_IDENTITY;
	desc.subresourceRange.aspectMask = aspect;
	desc.subresourceRange.baseMipLevel = 0;
	desc.subresourceRange.levelCount = levels;
	desc.subresourceRange.baseArrayLayer = layer;
	desc.subresourceRange.layerCount = layers;

	VK_CHECK( qvkCreateImageView( vk.device, &desc, NULL, &view ) );

	return view;
}

static VkImageAspectFlags vk_ssr_cube_depth_aspect( void )
{
	if ( glConfig.stencilBits > 0 )
		return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;

	return VK_IMAGE_ASPECT_DEPTH_BIT;
}

// a depth face between being drawn into and being read: the render pass keeps the depth attachment in the
// attachment layout, the shader reads it in the read-only one
static void vk_ssr_cube_depth_barrier( VkCommandBuffer cmd, VkImage image, uint32_t layer, uint32_t layers, qboolean toAttachment )
{
	VkImageMemoryBarrier barrier;

	Com_Memset( &barrier, 0, sizeof( barrier ) );
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = image;
	barrier.subresourceRange.aspectMask = vk_ssr_cube_depth_aspect();
	barrier.subresourceRange.levelCount = 1;
	barrier.subresourceRange.baseArrayLayer = layer;
	barrier.subresourceRange.layerCount = layers;

	if ( toAttachment ) {
		barrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
		barrier.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		barrier.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		barrier.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
		qvkCmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
			VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
			0, 0, NULL, 0, NULL, 1, &barrier );
	} else {
		barrier.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		barrier.oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
		barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		qvkCmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
			VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &barrier );
	}
}

static void vk_ssr_cube_create_render_pass( void )
{
	VkAttachmentDescription attachments[2];
	VkAttachmentReference color_ref, depth_ref;
	VkSubpassDescription subpass;
	VkSubpassDependency deps[2];
	VkRenderPassCreateInfo desc;

	// as the main render pass without MSAA (vk_create_main_renderpass), so that its pipelines draw here;
	// only layouts and load/store operations may differ
	Com_Memset( attachments, 0, sizeof( attachments ) );
	attachments[0].format = vk.color_format;
	attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
	attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachments[0].initialLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	attachments[0].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	attachments[1].format = vk.depth_format;
	attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
	attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachments[1].stencilLoadOp = glConfig.stencilBits ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachments[1].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;	// vk_ssr_cube_depth_barrier
	attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

	color_ref.attachment = 0;
	color_ref.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	depth_ref.attachment = 1;
	depth_ref.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

	Com_Memset( &subpass, 0, sizeof( subpass ) );
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1;
	subpass.pColorAttachments = &color_ref;
	subpass.pDepthStencilAttachment = &depth_ref;

	deps[0] = vk.render_pass.subpass_deps.shader_to_color;
	deps[1] = vk.render_pass.subpass_deps.color_to_shader;

	Com_Memset( &desc, 0, sizeof( desc ) );
	desc.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	desc.attachmentCount = 2;
	desc.pAttachments = attachments;
	desc.subpassCount = 1;
	desc.pSubpasses = &subpass;
	desc.dependencyCount = 2;
	desc.pDependencies = deps;

	VK_CHECK( qvkCreateRenderPass( vk.device, &desc, NULL, &vk.ssrCube.render_pass ) );
	VK_SET_OBJECT_NAME( vk.ssrCube.render_pass, "render pass - ssr cube", VK_DEBUG_REPORT_OBJECT_TYPE_RENDER_PASS_EXT );
}

/*
==================
vk_ssr_cube_create

the cubes, their memory, views, render pass and framebuffers (from vk_create_framebuffers)
==================
*/
void vk_ssr_cube_create( void )
{
	VkMemoryRequirements reqs[4];
	VkImage *images[4];
	VkDeviceSize offsets[4], offset;
	VkMemoryAllocateInfo alloc_info;
	VkCommandBuffer cmd;
	uint32_t memoryTypeBits;
	int c, f, i;

	if ( !vk.ssrCubeActive )
		return;

	// the color cubes get mip levels, made by blits when a cube is complete (vk_ssr_cube_mipmaps): glossy walls
	// (r_gloss, gloss.frag) read a blurred one
	{
		VkFormatProperties props;
		const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT
			| VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;

		qvkGetPhysicalDeviceFormatProperties( vk.physical_device, vk.color_format, &props );
		vk.ssrCube.mipLevels = 1;
		if ( ( props.optimalTilingFeatures & need ) == need ) {
			while ( ( vk.ssrCube.size >> vk.ssrCube.mipLevels ) > 0 )
				vk.ssrCube.mipLevels++;
		}
	}

	for ( c = 0; c < 2; c++ ) {
		vk_ssr_cube_create_image( vk.color_format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
			| ( vk.ssrCube.mipLevels > 1 ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT : 0 ),
			vk.ssrCube.mipLevels, &vk.ssrCube.color_image[c] );
		vk_ssr_cube_create_image( vk.depth_format, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
			1, &vk.ssrCube.depth_image[c] );
	}

	images[0] = &vk.ssrCube.color_image[0];
	images[1] = &vk.ssrCube.color_image[1];
	images[2] = &vk.ssrCube.depth_image[0];
	images[3] = &vk.ssrCube.depth_image[1];

	// one allocation for all four
	memoryTypeBits = ~0U;
	offset = 0;
	for ( i = 0; i < 4; i++ ) {
		qvkGetImageMemoryRequirements( vk.device, *images[i], &reqs[i] );
		memoryTypeBits &= reqs[i].memoryTypeBits;
		offset = PAD( offset, reqs[i].alignment );
		offsets[i] = offset;
		offset += reqs[i].size;
	}

	Com_Memset( &alloc_info, 0, sizeof( alloc_info ) );
	alloc_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	alloc_info.allocationSize = offset;
	alloc_info.memoryTypeIndex = vk_find_memory_type( memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT );

	VK_ALLOCATE_MEMORY_CHECK( vk.device, &alloc_info, &vk.ssrCube.memory, "ssr cube memory" );

	for ( i = 0; i < 4; i++ )
		VK_CHECK( qvkBindImageMemory( vk.device, *images[i], vk.ssrCube.memory, offsets[i] ) );

	// views: the whole cube for reading (depth: its depth aspect alone), each face for drawing
	for ( c = 0; c < 2; c++ ) {
		vk.ssrCube.color_view[c] = vk_ssr_cube_create_view( vk.ssrCube.color_image[c], vk.color_format,
			VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_CUBE, 0, 6, vk.ssrCube.mipLevels );
		vk.ssrCube.depth_view[c] = vk_ssr_cube_create_view( vk.ssrCube.depth_image[c], vk.depth_format,
			VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_VIEW_TYPE_CUBE, 0, 6, 1 );

		for ( f = 0; f < 6; f++ ) {
			vk.ssrCube.color_face_view[c][f] = vk_ssr_cube_create_view( vk.ssrCube.color_image[c], vk.color_format,
				VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D, f, 1, 1 );
			vk.ssrCube.depth_face_view[c][f] = vk_ssr_cube_create_view( vk.ssrCube.depth_image[c], vk.depth_format,
				vk_ssr_cube_depth_aspect(), VK_IMAGE_VIEW_TYPE_2D, f, 1, 1 );
		}
	}

	// both kinds wait in the layout they are read in
	cmd = vk_begin_command_buffer();
	for ( c = 0; c < 2; c++ ) {
		VkImageMemoryBarrier barrier[2];

		Com_Memset( barrier, 0, sizeof( barrier ) );
		barrier[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		barrier[0].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		barrier[0].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		barrier[0].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		barrier[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier[0].image = vk.ssrCube.color_image[c];
		barrier[0].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		barrier[0].subresourceRange.levelCount = vk.ssrCube.mipLevels;
		barrier[0].subresourceRange.layerCount = 6;

		barrier[1] = barrier[0];
		barrier[1].subresourceRange.levelCount = 1;
		barrier[1].image = vk.ssrCube.depth_image[c];
		barrier[1].subresourceRange.aspectMask = vk_ssr_cube_depth_aspect();

		qvkCmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
			0, 0, NULL, 0, NULL, 2, barrier );
	}
	vk_end_command_buffer( cmd, __func__ );

	vk_ssr_cube_create_render_pass();

	for ( c = 0; c < 2; c++ ) {
		for ( f = 0; f < 6; f++ ) {
			VkFramebufferCreateInfo desc;
			VkImageView attachments[2];

			attachments[0] = vk.ssrCube.color_face_view[c][f];
			attachments[1] = vk.ssrCube.depth_face_view[c][f];

			Com_Memset( &desc, 0, sizeof( desc ) );
			desc.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
			desc.renderPass = vk.ssrCube.render_pass;
			desc.attachmentCount = 2;
			desc.pAttachments = attachments;
			desc.width = vk.ssrCube.size;
			desc.height = vk.ssrCube.size;
			desc.layers = 1;

			VK_CHECK( qvkCreateFramebuffer( vk.device, &desc, NULL, &vk.ssrCube.framebuffer[c][f] ) );
		}

		VK_SET_OBJECT_NAME( vk.ssrCube.color_image[c], va( "ssr cube color %i", c ), VK_DEBUG_REPORT_OBJECT_TYPE_IMAGE_EXT );
		VK_SET_OBJECT_NAME( vk.ssrCube.depth_image[c], va( "ssr cube depth %i", c ), VK_DEBUG_REPORT_OBJECT_TYPE_IMAGE_EXT );
	}

	// nothing drawn yet
	vk.ssrCube.write = 0;
	vk.ssrCube.facesDone = 0;
	vk.ssrCube.read = -1;
	vk.ssrCube.readFrame = 0;
}

void vk_ssr_cube_destroy( void )
{
	int c, f;

	if ( vk.ssrCube.memory == VK_NULL_HANDLE )
		return;

	for ( c = 0; c < 2; c++ ) {
		for ( f = 0; f < 6; f++ ) {
			qvkDestroyFramebuffer( vk.device, vk.ssrCube.framebuffer[c][f], NULL );
			qvkDestroyImageView( vk.device, vk.ssrCube.color_face_view[c][f], NULL );
			qvkDestroyImageView( vk.device, vk.ssrCube.depth_face_view[c][f], NULL );
		}
		qvkDestroyImageView( vk.device, vk.ssrCube.color_view[c], NULL );
		qvkDestroyImageView( vk.device, vk.ssrCube.depth_view[c], NULL );
		qvkDestroyImage( vk.device, vk.ssrCube.color_image[c], NULL );
		qvkDestroyImage( vk.device, vk.ssrCube.depth_image[c], NULL );
	}

	qvkDestroyRenderPass( vk.device, vk.ssrCube.render_pass, NULL );
	qvkFreeMemory( vk.device, vk.ssrCube.memory, NULL );

	// the descriptor sets stay (allocated once with the others, vk_shade_geometry.cpp), and so does the size
	{
		const VkDescriptorSet color_descriptor[2] = { vk.ssrCube.color_descriptor[0], vk.ssrCube.color_descriptor[1] };
		const VkDescriptorSet depth_descriptor[2] = { vk.ssrCube.depth_descriptor[0], vk.ssrCube.depth_descriptor[1] };
		const uint32_t size = vk.ssrCube.size;

		Com_Memset( &vk.ssrCube, 0, sizeof( vk.ssrCube ) );

		vk.ssrCube.color_descriptor[0] = color_descriptor[0];
		vk.ssrCube.color_descriptor[1] = color_descriptor[1];
		vk.ssrCube.depth_descriptor[0] = depth_descriptor[0];
		vk.ssrCube.depth_descriptor[1] = depth_descriptor[1];
		vk.ssrCube.size = size;
	}
}

/*
==================
vk_ssr_cube_mipmaps

outside a render pass: a complete color cube's mip levels, each from the one above, all six faces at once;
every level waits in the layout it is read in, as level 0 does after its render passes
==================
*/
static void vk_ssr_cube_mipmaps( VkCommandBuffer cmd, VkImage image )
{
	VkImageMemoryBarrier barrier[2];
	uint32_t level;
	int32_t size = (int32_t)vk.ssrCube.size;

	Com_Memset( barrier, 0, sizeof( barrier ) );
	barrier[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier[0].image = image;
	barrier[0].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier[0].subresourceRange.levelCount = 1;
	barrier[0].subresourceRange.layerCount = 6;
	barrier[1] = barrier[0];

	for ( level = 1; level < vk.ssrCube.mipLevels; level++ ) {
		VkImageBlit region;
		const int32_t next = MAX( size >> 1, 1 );

		// the level above: drawn (level 0) or blitted to, now the source
		barrier[0].subresourceRange.baseMipLevel = level - 1;
		barrier[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		barrier[0].oldLayout = level == 1 ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		barrier[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		// this level: what it had is not kept
		barrier[1].subresourceRange.baseMipLevel = level;
		barrier[1].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
		barrier[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		barrier[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		qvkCmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT
			| VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 2, barrier );

		Com_Memset( &region, 0, sizeof( region ) );
		region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		region.srcSubresource.mipLevel = level - 1;
		region.srcSubresource.layerCount = 6;
		region.srcOffsets[1].x = size;
		region.srcOffsets[1].y = size;
		region.srcOffsets[1].z = 1;
		region.dstSubresource = region.srcSubresource;
		region.dstSubresource.mipLevel = level;
		region.dstOffsets[1].x = next;
		region.dstOffsets[1].y = next;
		region.dstOffsets[1].z = 1;
		qvkCmdBlitImage( cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			1, &region, VK_FILTER_LINEAR );

		// the level above is done: back to be read
		barrier[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		barrier[0].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		barrier[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		barrier[0].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		qvkCmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
			0, 0, NULL, 0, NULL, 1, barrier );

		size = next;
	}

	// the last level
	barrier[1].subresourceRange.baseMipLevel = vk.ssrCube.mipLevels - 1;
	barrier[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	barrier[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	barrier[1].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	qvkCmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
		0, 0, NULL, 0, NULL, 1, &barrier[1] );
}

/*
==================
vk_ssr_cube_begin_face / vk_ssr_cube_end_face

outside a render pass: draw a face of the cube being written with the main pass's pipelines, then note it
==================
*/
void vk_ssr_cube_begin_face( int face )
{
	const int c = vk.ssrCube.write;

	vk_ssr_cube_depth_barrier( vk.cmd->command_buffer, vk.ssrCube.depth_image[c], face, 1, qtrue );

	vk.renderPassIndex = RENDER_PASS_MAIN;
	vk.renderWidth = vk.ssrCube.size;
	vk.renderHeight = vk.ssrCube.size;
	vk.renderScaleX = vk.renderScaleY = 1.0f;

	vk_begin_render_pass( vk.ssrCube.render_pass, vk.ssrCube.framebuffer[c][face], qtrue, vk.renderWidth, vk.renderHeight );
}

void vk_ssr_cube_end_face( int face, const vec3_t origin, float proj10, float proj14 )
{
	const int c = vk.ssrCube.write;

	vk_ssr_cube_depth_barrier( vk.cmd->command_buffer, vk.ssrCube.depth_image[c], face, 1, qfalse );

	// the six faces of one cube come in order and from one point (R_RenderSsrCubeFaces); a face out of turn starts over
	if ( face == 0 ) {
		VectorCopy( origin, vk.ssrCube.origin[c] );
		vk.ssrCube.proj10[c] = proj10;
		vk.ssrCube.proj14[c] = proj14;
		vk.ssrCube.facesDone = 1;
	}
	else if ( face == vk.ssrCube.facesDone && VectorCompare( origin, vk.ssrCube.origin[c] )
		&& proj10 == vk.ssrCube.proj10[c] && proj14 == vk.ssrCube.proj14[c] ) {
		vk.ssrCube.facesDone++;
	}
	else {
		vk.ssrCube.facesDone = 0;
	}

	if ( vk.ssrCube.facesDone == 6 ) {
		if ( vk.ssrCube.mipLevels > 1 )
			vk_ssr_cube_mipmaps( vk.cmd->command_buffer, vk.ssrCube.color_image[c] );
		vk.ssrCube.read = c;
		vk.ssrCube.readFrame = tr.frameCount;
		vk.ssrCube.write = c ^ 1;
		vk.ssrCube.facesDone = 0;
	}
}
