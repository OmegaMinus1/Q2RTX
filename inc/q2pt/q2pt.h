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

/*
q2pt: Q2RTX's path tracer as a library.

STATUS: PROPOSED API. The q2pt CMake target already builds the path tracer as its own
library, but it is still driven through the Quake II client (R_BeginRegistration,
R_RenderFrame, ...) and still calls into the engine (see doc/q2pt-dependencies.md).
Nothing below is implemented yet; this header fixes the shape of the API that the
remaining Phase 3 work implements, so that TrenchBroom (Phase 4) can be written against it.

Design rules:
- Plain C, no Quake types or globals in the interface. A host supplies geometry, materials,
  a camera, lights and fog, and gets a Vulkan image back.
- No BSP. The world is triangle meshes; light lists are built without PVS clusters.
- Lights and fog have two forms:
    1. the built-in forms (q2pt_light_t, q2pt_fog_volume_t), which reproduce what Q2RTX does
       today: sphere and spot lights, axis-aligned fog boxes;
    2. a raw slot (q2pt_set_light_data, q2pt_set_fog_data) that uploads the host's own
       structures unchanged to a storage buffer, for light and fog shaders the host provides.
       q2pt does not read or interpret that data.
- Every call is made from one thread. Nothing is drawn until q2pt_render.
*/

#ifndef Q2PT_H
#define Q2PT_H

#include <stddef.h>
#include <stdint.h>

#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

#define Q2PT_API_VERSION 1

typedef struct q2pt_context_s q2pt_context_t;

typedef enum
{
	Q2PT_OK = 0,
	Q2PT_ERROR_INVALID_ARGUMENT,
	Q2PT_ERROR_NO_RAY_TRACING,      // the device lacks VK_KHR_ray_query / acceleration structures
	Q2PT_ERROR_OUT_OF_MEMORY,
	Q2PT_ERROR_FILE_NOT_FOUND,
	Q2PT_ERROR_VULKAN,
} q2pt_result_t;

typedef enum
{
	Q2PT_LOG_DEBUG,
	Q2PT_LOG_INFO,
	Q2PT_LOG_WARNING,
	Q2PT_LOG_ERROR,
} q2pt_log_level_t;

/* What q2pt needs from its host, in place of the Quake engine's console and file system. */
typedef struct
{
	void* user;

	void (*log)(void* user, q2pt_log_level_t level, const char* message);

	/* Reads a whole file, e.g. "shader_vkpt/primary_rays.rgen.spv" or "blue_noise/0.png".
	   Returns NULL if the file does not exist; the returned buffer is freed with free_file. */
	void* (*load_file)(void* user, const char* path, size_t* size);
	void (*free_file)(void* user, void* data);
} q2pt_host_t;

typedef struct
{
	q2pt_host_t host;

	/* Either let q2pt create its own Vulkan instance and device (all three NULL), or share
	   the host's. A shared device must have ray queries, acceleration structures, buffer
	   device addresses and descriptor indexing enabled. */
	VkInstance instance;
	VkPhysicalDevice physical_device;
	VkDevice device;
	uint32_t queue_family_index;

	uint32_t width, height;   // render size before any upscaling
} q2pt_create_info_t;

q2pt_result_t q2pt_create(const q2pt_create_info_t* info, q2pt_context_t** out_context);
void q2pt_destroy(q2pt_context_t* context);
q2pt_result_t q2pt_resize(q2pt_context_t* context, uint32_t width, uint32_t height);

/* ---- Materials ---- */

typedef enum
{
	Q2PT_MATERIAL_REGULAR = 0,
	Q2PT_MATERIAL_CHROME,
	Q2PT_MATERIAL_GLASS,
	Q2PT_MATERIAL_WATER,
	Q2PT_MATERIAL_SLIME,
	Q2PT_MATERIAL_LAVA,
	Q2PT_MATERIAL_SKY,
	Q2PT_MATERIAL_INVISIBLE,
} q2pt_material_kind_t;

typedef struct
{
	uint32_t width, height;
	const uint8_t* rgba8;     // width * height * 4 bytes, sRGB for base colour and emissive
} q2pt_image_t;

typedef struct
{
	q2pt_material_kind_t kind;
	q2pt_image_t base_color;  // required
	q2pt_image_t normal;      // optional (rgba8 NULL): tangent-space normal, roughness in alpha
	q2pt_image_t emissive;    // optional
	float emissive_factor;    // 0 = not a light
	float specular_factor;
	float metalness_factor;
	uint32_t flags;           // reserved, 0
} q2pt_material_t;

/* Replaces all materials. Mesh triangles refer to them by index. */
q2pt_result_t q2pt_set_materials(q2pt_context_t* context, const q2pt_material_t* materials, uint32_t count);

/* ---- Geometry ---- */

typedef struct
{
	float position[3];
	float normal[3];
	float uv[2];
} q2pt_vertex_t;

typedef struct
{
	const q2pt_vertex_t* vertices;
	uint32_t vertex_count;
	const uint32_t* indices;          // 3 per triangle
	const uint32_t* material_indices; // 1 per triangle
	uint32_t triangle_count;
	float transform[12];              // row-major 3x4, object to world
} q2pt_mesh_t;

/* Replaces the static world. Emissive triangles of the world become the static lights. */
q2pt_result_t q2pt_set_world(q2pt_context_t* context, const q2pt_mesh_t* meshes, uint32_t count);

/* Replaces the moving meshes for the next frame. Cheaper than q2pt_set_world: only the top
   level acceleration structure is rebuilt. */
q2pt_result_t q2pt_set_instances(q2pt_context_t* context, const q2pt_mesh_t* meshes, uint32_t count);

/* ---- Camera ---- */

typedef struct
{
	float origin[3];
	float forward[3], right[3], up[3];
	float fov_x, fov_y;               // degrees
	float z_near;
} q2pt_camera_t;

q2pt_result_t q2pt_set_camera(q2pt_context_t* context, const q2pt_camera_t* camera);

/* ---- Lights and fog: built-in forms ---- */

typedef enum
{
	Q2PT_LIGHT_SPHERE = 0,
	Q2PT_LIGHT_SPOT,
} q2pt_light_kind_t;

typedef struct
{
	q2pt_light_kind_t kind;
	float origin[3];
	float radius;
	float color[3];                   // linear, premultiplied by intensity
	float spot_direction[3];
	float spot_cos_total_width;
	float spot_cos_falloff_start;
} q2pt_light_t;

typedef struct
{
	float mins[3], maxs[3];
	float color[3];
	float half_extinction_distance;
	int softface;                     // 0 none, 1 -X, 2 +X, 3 -Y, 4 +Y, 5 -Z, 6 +Z
} q2pt_fog_volume_t;

q2pt_result_t q2pt_set_lights(q2pt_context_t* context, const q2pt_light_t* lights, uint32_t count);
q2pt_result_t q2pt_set_fog(q2pt_context_t* context, const q2pt_fog_volume_t* volumes, uint32_t count);

/* ---- Lights and fog: the host's own data ----
   The bytes are copied unchanged into a storage buffer that the host's light and fog shaders
   read. q2pt only owns the buffer; it does not interpret the contents. Setting data here
   switches the built-in light or fog sampling off for as long as the data is set; passing
   size 0 switches it back on. */

q2pt_result_t q2pt_set_light_data(q2pt_context_t* context, const void* data, size_t size, uint32_t count);
q2pt_result_t q2pt_set_fog_data(q2pt_context_t* context, const void* data, size_t size, uint32_t count);

/* ---- Rendering ---- */

typedef struct
{
	VkImage image;                    // RGBA16F or RGBA8, width x height, owned by the host
	VkImageLayout final_layout;       // layout the image is left in
	VkSemaphore wait_semaphore;       // optional: waited on before writing (e.g. GL done with it)
	VkSemaphore signal_semaphore;     // optional: signalled when the image is ready
} q2pt_target_t;

/* Accumulation restarts by itself when the camera, world or materials change. Call this when
   something else changes the picture, e.g. a host light moved. */
void q2pt_reset_accumulation(q2pt_context_t* context);

q2pt_result_t q2pt_render(q2pt_context_t* context, const q2pt_target_t* target);

/* Fallback for hosts without Vulkan interop: renders, then copies the result to memory
   (width * height * 4 bytes, sRGB RGBA8). Slower. */
q2pt_result_t q2pt_render_to_memory(q2pt_context_t* context, uint8_t* rgba8, size_t size);

#ifdef __cplusplus
}
#endif

#endif // Q2PT_H
