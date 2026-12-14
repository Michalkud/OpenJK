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

// ambient occlusion (r_gtao): ground-truth AO (shaders/glsl/ao.frag) from a copy of the depth buffer, at half size
// into an R8 target, then blurred away from edges and multiplied onto the main pass's color (ao_apply.frag).
// It runs once a frame, in the main view, after the opaque surfaces and before blended ones (RB_AmbientOcclusion,
// called from RB_RenderDrawSurfListInternal at the first surface past the opaque sorts), so only what is solid is
// darkened: a saber, a glow, smoke and glass are drawn after it.

#include "tr_local.h"

// what ao.frag and ao_apply.frag read through push constants (their Params block)
typedef struct {
	float	proj[4];	// P[0], P[5], P[10], P[14] of the view's projection
	float	gtao[4];	// radius, intensity, power, fade out distance
	float	size[4];	// the depth copy's size, the target's size
	float	extra[4];	// r_gtao mode, fade in start
} vkAoParams_t;

qboolean vk_ao_allowed( void )
{
	return (qboolean)( vk.aoActive && r_gtao->integer > 0 && vk.renderPassIndex != RENDER_PASS_SCREENMAP
		&& !backEnd.viewParms.portalView && !backEnd.viewParms.ssrCubeFace
		&& !( backEnd.refdef.rdflags & ( RDF_NOWORLDMODEL | RDF_SKYBOXPORTAL ) ) );
}

static void vk_ao_create_pipeline( VkPipeline *pipeline, VkShaderModule fs, VkRenderPass render_pass,
	uint32_t width, uint32_t height, qboolean multiply, const char *name )
{
	VkPipelineShaderStageCreateInfo shader_stages[2];
	VkPipelineVertexInputStateCreateInfo vertex_input_state;
	VkPipelineInputAssemblyStateCreateInfo input_assembly_state;
	VkPipelineRasterizationStateCreateInfo rasterization_state;
	VkPipelineDepthStencilStateCreateInfo depth_stencil_state;
	VkPipelineViewportStateCreateInfo viewport_state;
	VkPipelineMultisampleStateCreateInfo multisample_state;
	VkPipelineColorBlendStateCreateInfo blend_state;
	VkPipelineColorBlendAttachmentState attachment_blend_state;
	VkGraphicsPipelineCreateInfo create_info;
	VkViewport viewport;
	VkRect2D scissor;

	if ( *pipeline != VK_NULL_HANDLE ) {
		vk_wait_idle();
		qvkDestroyPipeline( vk.device, *pipeline, NULL );
		*pipeline = VK_NULL_HANDLE;
	}

	Com_Memset( &vertex_input_state, 0, sizeof( vertex_input_state ) );
	vertex_input_state.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

	// the full screen strip of the gamma pass
	Com_Memset( shader_stages, 0, sizeof( shader_stages ) );
	shader_stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	shader_stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	shader_stages[0].module = vk.shaders.gamma_vs;
	shader_stages[0].pName = "main";
	shader_stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	shader_stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	shader_stages[1].module = fs;
	shader_stages[1].pName = "main";

	Com_Memset( &input_assembly_state, 0, sizeof( input_assembly_state ) );
	input_assembly_state.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	input_assembly_state.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;

	viewport.x = 0.0f;
	viewport.y = 0.0f;
	viewport.width = (float)width;
	viewport.height = (float)height;
	viewport.minDepth = 0.0f;
	viewport.maxDepth = 1.0f;
	scissor.offset.x = 0;
	scissor.offset.y = 0;
	scissor.extent.width = width;
	scissor.extent.height = height;

	Com_Memset( &viewport_state, 0, sizeof( viewport_state ) );
	viewport_state.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewport_state.viewportCount = 1;
	viewport_state.pViewports = &viewport;
	viewport_state.scissorCount = 1;
	viewport_state.pScissors = &scissor;

	Com_Memset( &rasterization_state, 0, sizeof( rasterization_state ) );
	rasterization_state.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	rasterization_state.polygonMode = VK_POLYGON_MODE_FILL;
	rasterization_state.cullMode = VK_CULL_MODE_NONE;
	rasterization_state.frontFace = VK_FRONT_FACE_CLOCKWISE;
	rasterization_state.lineWidth = 1.0f;

	Com_Memset( &multisample_state, 0, sizeof( multisample_state ) );
	multisample_state.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	multisample_state.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	multisample_state.minSampleShading = 1.0f;

	Com_Memset( &depth_stencil_state, 0, sizeof( depth_stencil_state ) );
	depth_stencil_state.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
	depth_stencil_state.depthCompareOp = VK_COMPARE_OP_NEVER;
	depth_stencil_state.maxDepthBounds = 1.0f;

	// multiply: what is there times the occlusion (white = unchanged); else it replaces
	Com_Memset( &attachment_blend_state, 0, sizeof( attachment_blend_state ) );
	attachment_blend_state.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
	if ( multiply ) {
		attachment_blend_state.blendEnable = VK_TRUE;
		attachment_blend_state.srcColorBlendFactor = VK_BLEND_FACTOR_ZERO;
		attachment_blend_state.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_COLOR;
		attachment_blend_state.colorBlendOp = VK_BLEND_OP_ADD;
		attachment_blend_state.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
		attachment_blend_state.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
		attachment_blend_state.alphaBlendOp = VK_BLEND_OP_ADD;
	}

	Com_Memset( &blend_state, 0, sizeof( blend_state ) );
	blend_state.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	blend_state.logicOp = VK_LOGIC_OP_COPY;
	blend_state.attachmentCount = 1;
	blend_state.pAttachments = &attachment_blend_state;

	Com_Memset( &create_info, 0, sizeof( create_info ) );
	create_info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	create_info.stageCount = 2;
	create_info.pStages = shader_stages;
	create_info.pVertexInputState = &vertex_input_state;
	create_info.pInputAssemblyState = &input_assembly_state;
	create_info.pViewportState = &viewport_state;
	create_info.pRasterizationState = &rasterization_state;
	create_info.pMultisampleState = &multisample_state;
	create_info.pDepthStencilState = &depth_stencil_state;
	create_info.pColorBlendState = &blend_state;
	create_info.layout = vk.pipeline_layout_ao;
	create_info.renderPass = render_pass;
	create_info.subpass = 0;
	create_info.basePipelineHandle = VK_NULL_HANDLE;
	create_info.basePipelineIndex = -1;

	VK_CHECK( qvkCreateGraphicsPipelines( vk.device, VK_NULL_HANDLE, 1, &create_info, NULL, pipeline ) );
	VK_SET_OBJECT_NAME( *pipeline, name, VK_DEBUG_REPORT_OBJECT_TYPE_PIPELINE_EXT );
}

void vk_ao_create_pipelines( void )
{
	if ( !vk.aoActive )
		return;

	if ( vk.pipeline_layout_ao == VK_NULL_HANDLE ) {
		VkDescriptorSetLayout set_layouts[3];
		VkPushConstantRange push_range;
		VkPipelineLayoutCreateInfo desc;

		set_layouts[0] = vk.set_layout_sampler;	// the depth buffer copy
		set_layouts[1] = vk.set_layout_sampler;	// the occlusion
		set_layouts[2] = vk.set_layout_sampler;	// the scene's color (ao_apply.frag leaves emissive pixels alone)

		push_range.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
		push_range.offset = 0;
		push_range.size = sizeof( vkAoParams_t );

		Com_Memset( &desc, 0, sizeof( desc ) );
		desc.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
		desc.setLayoutCount = 3;
		desc.pSetLayouts = set_layouts;
		desc.pushConstantRangeCount = 1;
		desc.pPushConstantRanges = &push_range;
		VK_CHECK( qvkCreatePipelineLayout( vk.device, &desc, NULL, &vk.pipeline_layout_ao ) );
		VK_SET_OBJECT_NAME( vk.pipeline_layout_ao, "pipeline layout - ambient occlusion", VK_DEBUG_REPORT_OBJECT_TYPE_PIPELINE_LAYOUT_EXT );
	}

	vk_ao_create_pipeline( &vk.ao_pipeline, vk.shaders.ao_fs, vk.render_pass.ao.handle,
		vk_ao_width(), vk_ao_height(), qfalse, "ambient occlusion pipeline" );
	vk_ao_create_pipeline( &vk.ao_apply_pipeline, vk.shaders.ao_apply_fs, vk.render_pass.refraction.extract.handle,
		glConfig.vidWidth, glConfig.vidHeight, qtrue, "ambient occlusion apply pipeline" );
	vk_ao_create_pipeline( &vk.ao_debug_pipeline, vk.shaders.ao_apply_fs, vk.render_pass.refraction.extract.handle,
		glConfig.vidWidth, glConfig.vidHeight, qfalse, "ambient occlusion debug pipeline" );
}

uint32_t vk_ao_width( void )
{
	return ( (uint32_t)glConfig.vidWidth + 1 ) / 2;
}

uint32_t vk_ao_height( void )
{
	return ( (uint32_t)glConfig.vidHeight + 1 ) / 2;
}

void vk_begin_ao_render_pass( void )
{
	vk.renderWidth = vk_ao_width();
	vk.renderHeight = vk_ao_height();
	vk.renderScaleX = vk.renderScaleY = 1.0;

	vk_begin_render_pass( vk.render_pass.ao.handle, vk.framebuffers.ao, qfalse, vk.renderWidth, vk.renderHeight );
}

// the pass the main surfaces were drawn in is over, what was bound in it is not valid in the next one: put back
// what the surfaces after this call expect (as vk_bloom does)
static void vk_ao_restore_state( void )
{
	uint32_t i;

	if ( vk.cmd->last_pipeline == VK_NULL_HANDLE )
		return;

	qvkCmdBindPipeline( vk.cmd->command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.cmd->last_pipeline );

	vk_update_mvp( NULL );

	// force depth range and viewport/scissor updates
	vk.cmd->depth_range = DEPTH_RANGE_COUNT;

	// the sets of the main pipeline layout, bound again (this pass bound others, of another layout, over them)
	for ( i = 0; i < VK_DESC_COUNT; i++ ) {
		if ( vk.cmd->descriptor_set.current[i] == VK_NULL_HANDLE )
			continue;

		if ( i == VK_DESC_UNIFORM ) {
			uint32_t offsets[VK_DESC_UNIFORM_COUNT], offset_count = 0;

			offsets[offset_count++] = vk.cmd->descriptor_set.offset[VK_DESC_UNIFORM_MAIN_BINDING];
			offsets[offset_count++] = vk.cmd->descriptor_set.offset[VK_DESC_UNIFORM_CAMERA_BINDING];
			offsets[offset_count++] = vk.cmd->descriptor_set.offset[VK_DESC_UNIFORM_ENTITY_BINDING];
			offsets[offset_count++] = vk.cmd->descriptor_set.offset[VK_DESC_UNIFORM_BONES_BINDING];
			offsets[offset_count++] = vk.cmd->descriptor_set.offset[VK_DESC_UNIFORM_FOGS_BINDING];
			offsets[offset_count++] = vk.cmd->descriptor_set.offset[VK_DESC_UNIFORM_GLOBAL_BINDING];

			qvkCmdBindDescriptorSets( vk.cmd->command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.pipeline_layout, i, 1,
				&vk.cmd->descriptor_set.current[i], offset_count, offsets );
		}
		else {
			qvkCmdBindDescriptorSets( vk.cmd->command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.pipeline_layout, i, 1,
				&vk.cmd->descriptor_set.current[i], 0, NULL );
		}
	}
}

/*
=============
vk_ambient_occlusion

called outside a render pass (the main one is ended); goes on in the render pass that keeps what is drawn
(the one the reflection pass leaves too), as the main one
=============
*/
void vk_ambient_occlusion( void )
{
	vkAoParams_t params;
	VkDescriptorSet sets[3];
	const int mode = r_gtao->integer;

	vk_ssr_depth_copy();

	params.proj[0] = backEnd.viewParms.projectionMatrix[0];
	params.proj[1] = backEnd.viewParms.projectionMatrix[5];
	params.proj[2] = backEnd.viewParms.projectionMatrix[10];
	params.proj[3] = backEnd.viewParms.projectionMatrix[14];
	params.gtao[0] = Com_Clamp( 4.0f, 512.0f, r_gtaoRadius->value );
	params.gtao[1] = Com_Clamp( 0.0f, 1.0f, r_gtaoIntensity->value );
	params.gtao[2] = Com_Clamp( 0.1f, 8.0f, r_gtaoPower->value );
	params.gtao[3] = Com_Clamp( 64.0f, 65536.0f, r_gtaoDistance->value );
	params.size[0] = (float)glConfig.vidWidth;
	params.size[1] = (float)glConfig.vidHeight;
	params.size[2] = (float)vk_ao_width();
	params.size[3] = (float)vk_ao_height();
	params.extra[0] = (float)mode;
	params.extra[1] = params.gtao[3] * 0.5f;

	// the occlusion, at half size
	vk_begin_ao_render_pass();
	qvkCmdBindPipeline( vk.cmd->command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.ao_pipeline );
	qvkCmdBindDescriptorSets( vk.cmd->command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.pipeline_layout_ao, 0, 1, &vk.ssr_depth_descriptor, 0, NULL );
	qvkCmdPushConstants( vk.cmd->command_buffer, vk.pipeline_layout_ao, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof( params ), &params );
	qvkCmdDraw( vk.cmd->command_buffer, 4, 1, 0, 0 );
	vk_end_render_pass();

	// a copy of what is drawn, for ao_apply.frag (the reflection pass copies it again after this)
	vk_refraction_extract();

	// onto the scene: in the main pass's attachments, loading what is there
	vk_begin_post_refraction_extract_render_pass();
	// compatible with the main one (only load/store ops differ): the surfaces after this use the main pipelines
	vk.renderPassIndex = RENDER_PASS_MAIN;

	sets[0] = vk.ssr_depth_descriptor;
	sets[1] = vk.ao_descriptor;
	sets[2] = vk.ssr_color_descriptor;	// the refraction color copy, filtered
	qvkCmdBindPipeline( vk.cmd->command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, mode == 2 ? vk.ao_debug_pipeline : vk.ao_apply_pipeline );
	qvkCmdBindDescriptorSets( vk.cmd->command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.pipeline_layout_ao, 0, 3, sets, 0, NULL );
	qvkCmdPushConstants( vk.cmd->command_buffer, vk.pipeline_layout_ao, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof( params ), &params );
	qvkCmdDraw( vk.cmd->command_buffer, 4, 1, 0, 0 );

	vk_ao_restore_state();
}
