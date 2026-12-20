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

/* The host's own light and fog data (q2pt_set_light_data, q2pt_set_fog_data): two storage
   buffers in descriptor set Q2PT_HOST_DATA_DESC_SET_IDX of the path tracer's pipelines, library
   mode only. The layout the shaders see is in shader/q2pt_host_data.h. */

#ifndef Q2PT_HOSTDATA_H
#define Q2PT_HOSTDATA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

enum { Q2PT_HOST_DATA_LIGHTS = 0, Q2PT_HOST_DATA_FOG = 1 };

/* path_tracer.c */
VkResult q2pt_hostdata_init(void);
void q2pt_hostdata_destroy(void);
VkDescriptorSetLayout q2pt_hostdata_layout(void);
void q2pt_hostdata_bind(VkCommandBuffer cmd_buf, VkPipelineBindPoint bind_point, VkPipelineLayout layout);

/* q2pt.c: keeps a copy; size 0 clears the slot. Returns false when out of memory. */
bool q2pt_hostdata_set(int slot, const void* data, size_t size, uint32_t count);
bool q2pt_hostdata_is_set(int slot);
/* after R_BeginFrame has waited for the frame's fence */
VkResult q2pt_hostdata_upload(void);

#endif
