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

// the dynamic lights' shadows (r_dlightShadows): light_frag.tmpl with USE_SHADOW traces shadow rays from a world
// surface to the light in the acceleration structure DDGI builds of the map (vk_ddgi.cpp, brush model 0: the
// world's solid triangles; doors, characters and curves are not in it, so they cast none). This file keeps the
// descriptor set that binds that structure, as the main pipeline layout's seventh set (VK_DESC_TLAS).

#include "tr_local.h"

VkAccelerationStructureKHR vk_ddgi_tlas( void );	// vk_ddgi.cpp

static struct {
	VkDescriptorPool			pool;
	VkDescriptorSet				set;
	VkAccelerationStructureKHR	tlas;			// what the set holds
} dls;

void vk_dlight_shadow_shutdown( void )
{
	if ( dls.pool )
		qvkDestroyDescriptorPool( vk.device, dls.pool, NULL );
	Com_Memset( &dls, 0, sizeof( dls ) );
}

// the set for the map's acceleration structure, written again when DDGI has built another; null without one
VkDescriptorSet vk_dlight_shadow_set( void )
{
	const VkAccelerationStructureKHR tlas = vk.tlasSetActive ? vk_ddgi_tlas() : VK_NULL_HANDLE;

	if ( tlas == dls.tlas )
		return dls.set;

	// another map's structure: nothing in flight reads the old set (the world load waited for the device)
	if ( dls.pool ) {
		qvkDeviceWaitIdle( vk.device );
		qvkDestroyDescriptorPool( vk.device, dls.pool, NULL );
	}
	Com_Memset( &dls, 0, sizeof( dls ) );
	dls.tlas = tlas;
	if ( !tlas )
		return VK_NULL_HANDLE;

	VkDescriptorPoolSize size;
	size.type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
	size.descriptorCount = 1;

	VkDescriptorPoolCreateInfo pdesc;
	Com_Memset( &pdesc, 0, sizeof( pdesc ) );
	pdesc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pdesc.maxSets = 1;
	pdesc.poolSizeCount = 1;
	pdesc.pPoolSizes = &size;
	VK_CHECK( qvkCreateDescriptorPool( vk.device, &pdesc, NULL, &dls.pool ) );

	VkDescriptorSetAllocateInfo adesc;
	Com_Memset( &adesc, 0, sizeof( adesc ) );
	adesc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	adesc.descriptorPool = dls.pool;
	adesc.descriptorSetCount = 1;
	adesc.pSetLayouts = &vk.set_layout_tlas;
	VK_CHECK( qvkAllocateDescriptorSets( vk.device, &adesc, &dls.set ) );

	VkWriteDescriptorSetAccelerationStructureKHR asWrite;
	Com_Memset( &asWrite, 0, sizeof( asWrite ) );
	asWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
	asWrite.accelerationStructureCount = 1;
	asWrite.pAccelerationStructures = &dls.tlas;

	VkWriteDescriptorSet write;
	Com_Memset( &write, 0, sizeof( write ) );
	write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	write.pNext = &asWrite;
	write.dstSet = dls.set;
	write.dstBinding = 0;
	write.descriptorCount = 1;
	write.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
	qvkUpdateDescriptorSets( vk.device, 1, &write, 0, NULL );

	return dls.set;
}
