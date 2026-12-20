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

#ifndef Q2PT_TARGET_H
#define Q2PT_TARGET_H

#include <stdbool.h>
#include <vulkan/vulkan.h>
#include "q2pt/q2pt.h"

/* Copies the frame just rendered into dst (an RGBA8 image of q2pt's device, the render
   size), leaving it in final_layout; waits on `wait` and signals `signal` if given. */
VkResult q2pt_target_copy(VkImage dst, VkImageLayout final_layout, VkSemaphore wait, VkSemaphore signal);

void q2pt_target_device(q2pt_vulkan_t* out);

VkResult q2pt_target_create_shared(uint32_t width, uint32_t height, q2pt_shared_image_t* out);
VkResult q2pt_target_render_shared(bool wait_for_release);
void q2pt_target_destroy_shared(void);

#endif
