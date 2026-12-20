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

/* Getting the picture out of q2pt: copying the frame's output into a host image
   (q2pt_render), and an image whose memory the host's OpenGL can import
   (q2pt_create_shared_image), with semaphores for both sides. */

#include "shared/shared.h"
#include "../vkpt.h"
#include "../vk_util.h"
#include "q2pt_target.h"

extern bool vkpt_library_has_external_fd;

static const VkImageSubresourceRange color_range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

VkResult q2pt_target_copy(VkImage dst, VkImageLayout final_layout, VkSemaphore wait, VkSemaphore signal)
{
	VkImage src = qvk.swap_chain_images[qvk.current_swap_chain_image_index];
	VkCommandBuffer cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);

	/* after the frame's work earlier on this queue */
	IMAGE_BARRIER_STAGES(cmd_buf,
		VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
		VK_PIPELINE_STAGE_TRANSFER_BIT,
		.image = src,
		.subresourceRange = color_range,
		.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
		.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	IMAGE_BARRIER_STAGES(cmd_buf,
		VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
		VK_PIPELINE_STAGE_TRANSFER_BIT,
		.image = dst,
		.subresourceRange = color_range,
		.srcAccessMask = 0,
		.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
		.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

	/* R8G8B8A8_SRGB to an RGBA8 image of either encoding: the same bytes */
	VkImageCopy region = {
		.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
		.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
		.extent = { qvk.extent_unscaled.width, qvk.extent_unscaled.height, 1 },
	};
	vkCmdCopyImage(cmd_buf, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

	IMAGE_BARRIER_STAGES(cmd_buf,
		VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
		.image = src,
		.subresourceRange = color_range,
		.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
		.dstAccessMask = 0,
		.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	IMAGE_BARRIER_STAGES(cmd_buf,
		VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
		.image = dst,
		.subresourceRange = color_range,
		.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		.newLayout = final_layout);

	VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
	uint32_t device_index = 0;
	vkpt_submit_command_buffer(cmd_buf, qvk.queue_graphics, 1,
		wait ? 1 : 0, wait ? &wait : NULL, &wait_stage, &device_index,
		signal ? 1 : 0, signal ? &signal : NULL, &device_index, VK_NULL_HANDLE);
	return VK_SUCCESS;
}

void q2pt_target_device(q2pt_vulkan_t* out)
{
	memset(out, 0, sizeof(*out));
	out->instance = qvk.instance;
	out->physical_device = qvk.physical_device;
	out->device = qvk.device;
	out->queue = qvk.queue_graphics;
	out->queue_family = (uint32_t)qvk.queue_idx_graphics;

	VkPhysicalDeviceIDProperties id = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES };
	VkPhysicalDeviceProperties2 props = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &id };
	vkGetPhysicalDeviceProperties2(qvk.physical_device, &props);
	memcpy(out->device_uuid, id.deviceUUID, VK_UUID_SIZE);
	memcpy(out->driver_uuid, id.driverUUID, VK_UUID_SIZE);
}

typedef struct
{
	VkImage image;
	VkDeviceMemory memory;
	VkSemaphore ready, release;
} shared_parts_t;

static shared_parts_t shared;

static VkResult export_semaphore(VkSemaphore* sem, int* fd)
{
	VkExportSemaphoreCreateInfo export_info = {
		.sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO,
		.handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT,
	};
	VkSemaphoreCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &export_info };
	_VK(vkCreateSemaphore(qvk.device, &info, NULL, sem));

	PFN_vkGetSemaphoreFdKHR get_fd = (PFN_vkGetSemaphoreFdKHR)vkGetDeviceProcAddr(qvk.device, "vkGetSemaphoreFdKHR");
	if (!get_fd)
		return VK_ERROR_EXTENSION_NOT_PRESENT;
	VkSemaphoreGetFdInfoKHR fd_info = {
		.sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR,
		.semaphore = *sem,
		.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT,
	};
	return get_fd(qvk.device, &fd_info, fd);
}

void q2pt_target_destroy_shared(void)
{
	if (!qvk.device)
		return;
	vkDeviceWaitIdle(qvk.device);
	if (shared.ready)
		vkDestroySemaphore(qvk.device, shared.ready, NULL);
	if (shared.release)
		vkDestroySemaphore(qvk.device, shared.release, NULL);
	if (shared.image)
		vkDestroyImage(qvk.device, shared.image, NULL);
	if (shared.memory)
		vkFreeMemory(qvk.device, shared.memory, NULL);
	memset(&shared, 0, sizeof(shared));
}

VkResult q2pt_target_create_shared(uint32_t width, uint32_t height, q2pt_shared_image_t* out)
{
	memset(out, 0, sizeof(*out));
	out->memory_fd = out->ready_semaphore_fd = out->release_semaphore_fd = -1;
	if (!vkpt_library_has_external_fd)
		return VK_ERROR_EXTENSION_NOT_PRESENT;

	q2pt_target_destroy_shared();

	VkExternalMemoryImageCreateInfo external_info = {
		.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
		.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT,
	};
	VkImageCreateInfo image_info = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
		.pNext = &external_info,
		.imageType = VK_IMAGE_TYPE_2D,
		.format = VK_FORMAT_R8G8B8A8_UNORM,
		.extent = { width, height, 1 },
		.mipLevels = 1,
		.arrayLayers = 1,
		.samples = VK_SAMPLE_COUNT_1_BIT,
		.tiling = VK_IMAGE_TILING_OPTIMAL,
		.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
		.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
	};
	_VK(vkCreateImage(qvk.device, &image_info, NULL, &shared.image));

	VkMemoryRequirements req;
	vkGetImageMemoryRequirements(qvk.device, shared.image, &req);
	VkPhysicalDeviceMemoryProperties mem_props;
	vkGetPhysicalDeviceMemoryProperties(qvk.physical_device, &mem_props);
	uint32_t type = UINT32_MAX;
	for (uint32_t i = 0; i < mem_props.memoryTypeCount; i++)
		if ((req.memoryTypeBits & (1u << i))
			&& (mem_props.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
			type = i;
			break;
		}
	if (type == UINT32_MAX) {
		q2pt_target_destroy_shared();
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	}

	VkMemoryDedicatedAllocateInfo dedicated = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
		.image = shared.image,
	};
	VkExportMemoryAllocateInfo export_info = {
		.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO,
		.pNext = &dedicated,
		.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT,
	};
	VkMemoryAllocateInfo alloc = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
		.pNext = &export_info,
		.allocationSize = req.size,
		.memoryTypeIndex = type,
	};
	VkResult res = vkAllocateMemory(qvk.device, &alloc, NULL, &shared.memory);
	if (res == VK_SUCCESS)
		res = vkBindImageMemory(qvk.device, shared.image, shared.memory, 0);

	PFN_vkGetMemoryFdKHR get_memory_fd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(qvk.device, "vkGetMemoryFdKHR");
	if (res == VK_SUCCESS && !get_memory_fd)
		res = VK_ERROR_EXTENSION_NOT_PRESENT;
	if (res == VK_SUCCESS) {
		VkMemoryGetFdInfoKHR fd_info = {
			.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR,
			.memory = shared.memory,
			.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT,
		};
		res = get_memory_fd(qvk.device, &fd_info, &out->memory_fd);
	}
	if (res == VK_SUCCESS)
		res = export_semaphore(&shared.ready, &out->ready_semaphore_fd);
	if (res == VK_SUCCESS)
		res = export_semaphore(&shared.release, &out->release_semaphore_fd);
	if (res != VK_SUCCESS) {
		q2pt_target_destroy_shared();
		return res;
	}

	out->width = width;
	out->height = height;
	out->memory_size = req.size;
	out->dedicated = 1;
	return VK_SUCCESS;
}

VkResult q2pt_target_render_shared(bool wait_for_release)
{
	if (!shared.image)
		return VK_ERROR_INITIALIZATION_FAILED;
	/* GENERAL: the layout OpenGL's import of the image expects (GL_LAYOUT_GENERAL_EXT) */
	return q2pt_target_copy(shared.image, VK_IMAGE_LAYOUT_GENERAL,
		wait_for_release ? shared.release : VK_NULL_HANDLE, shared.ready);
}
