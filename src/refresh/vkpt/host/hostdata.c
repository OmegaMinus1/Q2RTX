/*
Copyright (C) 2026, the Q2RTX fork contributors.

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program; if not, write to the Free Software Foundation, Inc.,
51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
*/

#include "hostdata.h"

#include "shared/shared.h"
#include "../vkpt.h"
#include "../vk_util.h"
#include "../shader/q2pt_host_data.h"

#include <string.h>

typedef struct
{
	uint8_t* bytes;     /* the host's data, as given */
	size_t size;
	uint32_t count;
	BufferResource_t buffers[MAX_FRAMES_IN_FLIGHT];
	bool dirty[MAX_FRAMES_IN_FLIGHT];
} slot_t;

static slot_t slots[2];
static VkDescriptorSetLayout set_layout;
static VkDescriptorPool pool;
static VkDescriptorSet sets[MAX_FRAMES_IN_FLIGHT];

static VkResult create_buffer(BufferResource_t* buf, size_t payload)
{
	size_t size = Q2PT_HOST_DATA_HEADER_SIZE + payload;
	size = (size + 255) & ~(size_t)255;
	return buffer_create(buf, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
}

static void write_descriptor(int frame, int slot)
{
	VkDescriptorBufferInfo info = { slots[slot].buffers[frame].buffer, 0, VK_WHOLE_SIZE };
	VkWriteDescriptorSet write = {
		.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		.dstSet = sets[frame],
		.dstBinding = slot == Q2PT_HOST_DATA_LIGHTS ? Q2PT_HOST_LIGHT_DATA_BINDING_IDX
		                                            : Q2PT_HOST_FOG_DATA_BINDING_IDX,
		.descriptorCount = 1,
		.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		.pBufferInfo = &info,
	};
	vkUpdateDescriptorSets(qvk.device, 1, &write, 0, NULL);
}

VkResult q2pt_hostdata_init(void)
{
	VkDescriptorSetLayoutBinding bindings[2] = {
		{ Q2PT_HOST_LIGHT_DATA_BINDING_IDX, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_ALL, NULL },
		{ Q2PT_HOST_FOG_DATA_BINDING_IDX, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_ALL, NULL },
	};
	VkDescriptorSetLayoutCreateInfo layout_info = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
		.bindingCount = LENGTH(bindings),
		.pBindings = bindings,
	};
	_VK(vkCreateDescriptorSetLayout(qvk.device, &layout_info, NULL, &set_layout));

	VkDescriptorPoolSize pool_size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 * MAX_FRAMES_IN_FLIGHT };
	VkDescriptorPoolCreateInfo pool_info = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
		.maxSets = MAX_FRAMES_IN_FLIGHT,
		.poolSizeCount = 1,
		.pPoolSizes = &pool_size,
	};
	_VK(vkCreateDescriptorPool(qvk.device, &pool_info, NULL, &pool));

	for (int frame = 0; frame < MAX_FRAMES_IN_FLIGHT; frame++) {
		VkDescriptorSetAllocateInfo alloc = {
			.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
			.descriptorPool = pool,
			.descriptorSetCount = 1,
			.pSetLayouts = &set_layout,
		};
		_VK(vkAllocateDescriptorSets(qvk.device, &alloc, &sets[frame]));
		for (int slot = 0; slot < 2; slot++) {
			_VK(create_buffer(&slots[slot].buffers[frame], slots[slot].size));
			slots[slot].dirty[frame] = true;
			write_descriptor(frame, slot);
		}
	}
	return VK_SUCCESS;
}

void q2pt_hostdata_destroy(void)
{
	for (int slot = 0; slot < 2; slot++)
		for (int frame = 0; frame < MAX_FRAMES_IN_FLIGHT; frame++)
			buffer_destroy(&slots[slot].buffers[frame]);
	if (pool)
		vkDestroyDescriptorPool(qvk.device, pool, NULL);
	if (set_layout)
		vkDestroyDescriptorSetLayout(qvk.device, set_layout, NULL);
	pool = VK_NULL_HANDLE;
	set_layout = VK_NULL_HANDLE;
	memset(sets, 0, sizeof(sets));
	/* the host's bytes stay: the renderer may be created again (q2pt_resize) */
}

VkDescriptorSetLayout q2pt_hostdata_layout(void)
{
	return set_layout;
}

void q2pt_hostdata_bind(VkCommandBuffer cmd_buf, VkPipelineBindPoint bind_point, VkPipelineLayout layout)
{
	vkCmdBindDescriptorSets(cmd_buf, bind_point, layout, Q2PT_HOST_DATA_DESC_SET_IDX, 1,
		&sets[qvk.current_frame_index], 0, NULL);
}

bool q2pt_hostdata_set(int slot, const void* data, size_t size, uint32_t count)
{
	slot_t* s = &slots[slot];
	uint8_t* copy = NULL;
	if (size) {
		copy = malloc(size);
		if (!copy)
			return false;
		memcpy(copy, data, size);
	}
	free(s->bytes);
	s->bytes = copy;
	s->size = size;
	s->count = size ? count : 0;
	for (int frame = 0; frame < MAX_FRAMES_IN_FLIGHT; frame++)
		s->dirty[frame] = true;
	return true;
}

bool q2pt_hostdata_is_set(int slot)
{
	return slots[slot].size > 0;
}

VkResult q2pt_hostdata_upload(void)
{
	const int frame = qvk.current_frame_index;
	for (int slot = 0; slot < 2; slot++) {
		slot_t* s = &slots[slot];
		if (!s->dirty[frame])
			continue;

		BufferResource_t* buf = &s->buffers[frame];
		if (buf->size < Q2PT_HOST_DATA_HEADER_SIZE + s->size) {
			/* this frame's buffer is not in use: R_BeginFrame waited for its fence */
			buffer_destroy(buf);
			_VK(create_buffer(buf, s->size));
			write_descriptor(frame, slot);
		}

		uint32_t* dst = buffer_map(buf);
		dst[0] = s->count;
		dst[1] = (uint32_t)s->size;
		dst[2] = 0;
		dst[3] = 0;
		if (s->size)
			memcpy((uint8_t*)dst + Q2PT_HOST_DATA_HEADER_SIZE, s->bytes, s->size);
		buffer_unmap(buf);
		s->dirty[frame] = false;
	}
	return VK_SUCCESS;
}
