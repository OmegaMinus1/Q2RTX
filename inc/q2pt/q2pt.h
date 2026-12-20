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

STATUS: IMPLEMENTED, in the q2pt_lib target (library mode, no window; the game keeps using
the q2pt target). One context at a time.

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
#include <stdbool.h>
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
	Q2PT_ERROR_NOT_SUPPORTED,       // the device lacks what the call needs (e.g. memory export)
	Q2PT_ERROR_SIZE_CHANGED,        // the render size changed: make the shared image again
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

	/* The PBR material definition files to load, read through host.load_file, e.g.
	   "materials/baseq2.mat". When two files define the same material, the one whose path
	   sorts later wins (as in the game), so a mod's own file must sort after baseq2.mat. */
	const char* const* material_files;
	uint32_t material_file_count;
} q2pt_create_info_t;

q2pt_result_t q2pt_create(const q2pt_create_info_t* info, q2pt_context_t** out_context);
void q2pt_destroy(q2pt_context_t* context);
q2pt_result_t q2pt_resize(q2pt_context_t* context, uint32_t width, uint32_t height);

/* ---- Materials ---- */

/* Quake II surface flags (SURF_* in q_shared.h) that a material can carry. */
#define Q2PT_SURF_LIGHT     0x1
#define Q2PT_SURF_SLICK     0x2
#define Q2PT_SURF_SKY       0x4
#define Q2PT_SURF_WARP      0x8
#define Q2PT_SURF_TRANS33   0x10
#define Q2PT_SURF_TRANS66   0x20
#define Q2PT_SURF_FLOWING   0x40
#define Q2PT_SURF_NODRAW    0x80

/* A material is a Quake II texture name, as a map uses it ("e1u1/floor1_1"). Q2RTX finds
   everything else through the host's load_file, as the game does: the .wal, a .tga or .png
   replacement, the _n (normal) and _light (emissive) images, and the entries of materials/ .mat files
   that set its kind (glass, water, chrome...) and emission. Images handed over directly,
   without names, are a later addition. */
typedef struct
{
	const char* name;         // texture name, at most 31 characters, without "textures/" or extension
	uint32_t surface_flags;   // Q2PT_SURF_*
	int32_t light_value;      // with Q2PT_SURF_LIGHT: the brightness, as a map's surface value
} q2pt_material_t;

/* Changes one attribute of a material in use, for a live material editor: `name` as in
   q2pt_material_t, `key` and `value` as in a .mat file ("specular_factor", "0.4";
   "texture_normals", "textures/e1u1/floor3_1_n.tga"; "kind", "CHROME"). Takes effect at the
   next frame; when the change alters how the world is built (kind, is_light, mask...), q2pt
   rebuilds the world from its copy of the last q2pt_set_world. Nothing is saved: the host
   writes .mat files itself. Q2PT_ERROR_FILE_NOT_FOUND: no material by that name is in use. */
q2pt_result_t q2pt_set_material_attribute(q2pt_context_t* context, const char* name,
	const char* key, const char* value);

/* Replaces all materials. Mesh triangles refer to them by index. */
q2pt_result_t q2pt_set_materials(q2pt_context_t* context, const q2pt_material_t* materials, uint32_t count);

/* ---- Geometry ---- */

/* Triangles are counter-clockwise seen from the front. UVs are in texture repeats, with v
   going down the image as in Quake II. The world ignores normals: Q2RTX shades it with flat
   triangle normals, plus the material's normal map. Instances use them. */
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
	float transform[12];              // row-major 3x4, object to world; all zero means identity
} q2pt_mesh_t;

/* Replaces the static world. Emissive triangles of the world become the static lights.
   All world triangles share one light list (no PVS clusters), which suits editor-sized maps. */
q2pt_result_t q2pt_set_world(q2pt_context_t* context, const q2pt_mesh_t* meshes, uint32_t count);

/* Replaces the instances (entity models and other meshes placed in the world), built before
   the next frame: at most Q2PT_MAX_INSTANCES meshes, count 0 removes them all. The transform
   is baked in, so any 3x4 matrix works. Unlike the world, instances do not take part in the
   world's light list: their emissive triangles light as model lights do in the game.
   Materials: a name with a file extension is a full path (a model skin, e.g.
   "models/monsters/soldier/skin.pcx"); otherwise a wall texture as for the world. Normals are
   used; a vertex with a zero normal gets its triangle's flat normal. */
#define Q2PT_MAX_INSTANCES 256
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
	Q2PT_LIGHT_DIRECTIONAL,           // N&C RT Light: N.L along spot_direction, no falloff
	Q2PT_LIGHT_WINDOWED_SPOT,         // N&C RT Light: umbra/penumbra cone, fades to 0 at max_distance
} q2pt_light_kind_t;

typedef struct
{
	q2pt_light_kind_t kind;
	float origin[3];
	float radius;
	float color[3];                   // linear, premultiplied by intensity
	float spot_direction[3];          // spots and directional: the way the light travels
	float spot_cos_total_width;       // Q2PT_LIGHT_SPOT
	float spot_cos_falloff_start;     // Q2PT_LIGHT_SPOT
	float max_distance;               // Q2PT_LIGHT_WINDOWED_SPOT: > 0
	float umbra_angle;                // Q2PT_LIGHT_WINDOWED_SPOT: outer half-angle, degrees, (0, 90]
	float penumbra_angle;             // Q2PT_LIGHT_WINDOWED_SPOT: inner half-angle, degrees, [0, umbra]
} q2pt_light_t;

typedef struct
{
	float mins[3], maxs[3];
	float color[3];
	float half_extinction_distance;
	int softface;                     // 0 none; else the face the density fades to 0 at, see q2pt_set_fog
} q2pt_fog_volume_t;

/* Replaces the moving lights: at most 32, sampled every frame like the game's dynamic lights
   (muzzle flashes, rockets). `color` is the radiance the renderer uses as is (the game's
   colour * intensity / 25); `radius` is the size of the emitting sphere, > 0. Spots and
   directional lights: direction need not be normalised. Spots: cos_falloff_start >=
   cos_total_width. Windowed spots (N&C RT Light): constant solid angle inside max_distance,
   times the cone, an inverse-square falloff and a window to 0 at max_distance. Directional
   (N&C RT Light): colour times |N.L|, shadowed towards the emitter at `origin`. Count 0
   removes them all. */
q2pt_result_t q2pt_set_lights(q2pt_context_t* context, const q2pt_light_t* lights, uint32_t count);

/* Replaces the fog volumes: at most 8 boxes with mins < maxs on every axis. `softface`
   fades the density linearly to 0 at that face (1 at mins.x, 2 at maxs.x, 3 mins.y, 4 maxs.y,
   5 mins.z, 6 maxs.z). Count 0 removes them all. */
q2pt_result_t q2pt_set_fog(q2pt_context_t* context, const q2pt_fog_volume_t* volumes, uint32_t count);

/* ---- Lights and fog: the host's own data ----
   The bytes are copied unchanged into a storage buffer that the host's light and fog shaders
   read. q2pt only owns the buffer; it does not interpret the contents. Setting data here
   switches the built-in light or fog sampling off for as long as the data is set; passing
   size 0 switches it back on.

   Shaders see descriptor set 4 of the path tracer's pipelines: binding 0 the light data,
   binding 1 the fog data, each after a 16-byte header { uint count, size, reserved[2] }.
   src/refresh/vkpt/shader/q2pt_host_data.h declares them for GLSL. Up to
   Q2PT_MAX_HOST_DATA_SIZE bytes each; uploaded with the next frame. */

#define Q2PT_MAX_HOST_DATA_SIZE (64u * 1024u * 1024u)

q2pt_result_t q2pt_set_light_data(q2pt_context_t* context, const void* data, size_t size, uint32_t count);
q2pt_result_t q2pt_set_fog_data(q2pt_context_t* context, const void* data, size_t size, uint32_t count);

/* ---- Rendering ---- */

/* Accumulation restarts by itself when the camera, world or materials change. Call this when
   something else changes the picture, e.g. a host light moved. */
void q2pt_reset_accumulation(q2pt_context_t* context);

/* Renderer settings, by name:
     render_scale            percent of the render size traced, 25-200 (default 100)
     fsr                     1: AMD FSR upscaling of a reduced render scale
     dynamic_resolution      1: lower the render scale while the frame rate is low
     sky                     0 none, 1 Earth, 2 Stroggos (physical sky; default 2)
     sky_brightness          sky brightness in EV, -10 to 10
     sun_elevation, sun_azimuth   degrees
     sun_angle               the sun's angular size in degrees, 0-20
     sun_brightness          0-100
     god_rays                1: light shafts from the sun (at small sizes, such as 640x360,
                             the engine draws bright blocks with it in closed rooms)
     max_accumulated_frames  frames accumulated while the camera is still (default 500)
   Restarts accumulation. Q2PT_ERROR_INVALID_ARGUMENT: unknown name or value out of range. */
q2pt_result_t q2pt_set_option(q2pt_context_t* context, const char* name, float value);

/* Frames accumulated in the current picture so far (0 after a change), e.g. for a "render
   still" that waits for a sample count. */
uint32_t q2pt_accumulated_frames(q2pt_context_t* context);

/* q2pt's own Vulkan objects, for a host that renders with Vulkan too: q2pt_render's target
   image must be made on this device. The UUIDs identify the GPU and driver to OpenGL
   (GL_EXT_memory_object: GL_DEVICE_UUID_EXT, GL_DRIVER_UUID_EXT). */
typedef struct
{
	VkInstance instance;
	VkPhysicalDevice physical_device;
	VkDevice device;
	VkQueue queue;                    // q2pt submits its work here
	uint32_t queue_family;
	uint8_t device_uuid[16];
	uint8_t driver_uuid[16];
} q2pt_vulkan_t;

q2pt_result_t q2pt_get_vulkan(q2pt_context_t* context, q2pt_vulkan_t* out);

typedef struct
{
	VkImage image;                    // RGBA8 (UNORM or SRGB), the render size, on q2pt's device
	VkImageLayout final_layout;       // layout the image is left in
	VkSemaphore wait_semaphore;       // optional: waited on before writing (e.g. GL done with it)
	VkSemaphore signal_semaphore;     // optional: signalled when the image is ready
} q2pt_target_t;

/* Renders a frame and copies it into the host's image (sRGB-encoded bytes). */
q2pt_result_t q2pt_render(q2pt_context_t* context, const q2pt_target_t* target);

/* For an OpenGL host (GL_EXT_memory_object_fd, GL_EXT_semaphore_fd): an image q2pt owns, the
   render size, R8G8B8A8 holding sRGB-encoded bytes (import it as GL_RGBA8 and draw it to a
   framebuffer without sRGB conversion), left in VK_IMAGE_LAYOUT_GENERAL (GL_LAYOUT_GENERAL_EXT).
   The host imports memory_fd (glImportMemoryFdEXT, a dedicated memory object of memory_size
   bytes) and the two semaphores; the import takes ownership of the file descriptors.
   Each q2pt_render_shared signals `ready`: the host waits on it before drawing the image, and
   signals `release` when done, and passes wait_for_release = true at the next frame (false at
   the first one). One shared image at a time; making one again replaces it. After
   q2pt_resize, q2pt_render_shared returns Q2PT_ERROR_SIZE_CHANGED until it is made again.
   Q2PT_ERROR_NOT_SUPPORTED: the device cannot export memory and semaphores. */
typedef struct
{
	int memory_fd;
	uint64_t memory_size;
	int dedicated;                    // 1: import as a dedicated memory object
	int ready_semaphore_fd;
	int release_semaphore_fd;
	uint32_t width, height;
} q2pt_shared_image_t;

q2pt_result_t q2pt_create_shared_image(q2pt_context_t* context, q2pt_shared_image_t* out);
q2pt_result_t q2pt_render_shared(q2pt_context_t* context, bool wait_for_release);
void q2pt_destroy_shared_image(q2pt_context_t* context);

/* Fallback for hosts without Vulkan interop: renders, then copies the result to memory
   (width * height * 4 bytes, sRGB RGBA8). Slower. */
q2pt_result_t q2pt_render_to_memory(q2pt_context_t* context, uint8_t* rgba8, size_t size);

#ifdef __cplusplus
}
#endif

#endif // Q2PT_H
