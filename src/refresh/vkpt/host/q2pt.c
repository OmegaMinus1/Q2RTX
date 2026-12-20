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
The q2pt API (inc/q2pt/q2pt.h), library mode only. Implemented so far: q2pt_create,
q2pt_destroy, q2pt_resize, q2pt_set_materials, q2pt_set_world, q2pt_set_camera,
q2pt_reset_accumulation and q2pt_render_to_memory.

The path tracer keeps its state in globals, so there is one context at a time. A context
starts the path tracer the way the client does after vid_restart: R_Init with no window.

The world goes in as a one-cluster BSP built in memory (world.c). Frames go through the
client's own calls (R_BeginFrame, R_RenderFrame, R_EndFrame). While the camera stands still,
q2pt runs the game's photo mode (client and server "paused"), which accumulates samples;
a camera move switches back to the real-time, denoised path for that frame.
*/

#include <math.h>

#include "shared/shared.h"
#include "common/common.h"
#include "client/video.h"
#include "common/cvar.h"
#include "common/files.h"
#include "shared/list.h"
#include "shared/debug.h"
#include "refresh/debug.h"
#include "../fog.h"
#include "hostdata.h"
#include "q2pt_instances.h"
#include "q2pt_target.h"
#include "refresh/refresh.h"
#include "refresh/images.h"
#include "../vkpt.h"
#include "q2pt_host.h"
#include "q2pt_world.h"

struct q2pt_context_s {
	uint32_t width, height;

	q2pt_material_t* materials;   /* names owned here */
	uint32_t num_materials;
	bool world_loaded;

	q2pt_mesh_t* world;           /* a copy of the last q2pt_set_world, for rebuilding */
	uint32_t num_world_meshes;

	q2pt_mesh_t* instances;       /* a copy of the last q2pt_set_instances */
	uint32_t num_instances;
	qhandle_t instance_models[Q2PT_MAX_INSTANCES];
	entity_t instance_entities[Q2PT_MAX_INSTANCES];
	bool instances_dirty;         /* models to build before the next frame */

	uint32_t shared_width, shared_height;   /* the shared image's size; 0 when there is none */
	bool world_dirty;             /* a material change needs the world built again */

	q2pt_camera_t camera;
	bool has_camera;
	bool camera_moved;
	float time;

	dlight_t lights[MAX_DLIGHTS];
	uint32_t num_lights;
	fog_volume_t fog[MAX_FOG_VOLUMES];
	uint32_t num_fog;
	bool fog_set;                 /* false: the world's own fog (none for a q2pt world) */
};

/* main.c: frames accumulated in photo mode */
extern int num_accumulated_frames;

/* fog.c: the fog volumes the frame uploads */
extern fog_volume_t fog_volumes[MAX_FOG_VOLUMES];

static refdef_t refdef;
static lightstyle_t lightstyles[MAX_LIGHTSTYLES];

static q2pt_context_t the_context;
static bool context_in_use;

void R_RegisterFunctionsRTX(void);

/* Runs an engine call; an engine error (Com_Error) comes back as false instead of
   ending the process. */
#define ENGINE_CALL(ok, call) \
	do { \
		jmp_buf jump; \
		q2pt_host_error_jump = &jump; \
		if (setjmp(jump) == 0) { call; (ok) = true; } \
		else (ok) = false; \
		q2pt_host_error_jump = NULL; \
	} while (0)

q2pt_result_t q2pt_create(const q2pt_create_info_t* info, q2pt_context_t** out_context)
{
	if (!info || !out_context || !info->width || !info->height)
		return Q2PT_ERROR_INVALID_ARGUMENT;
	*out_context = NULL;

	if (context_in_use) {
		/* the path tracer's state is global */
		return Q2PT_ERROR_INVALID_ARGUMENT;
	}

	if (info->instance || info->physical_device || info->device) {
		/* TODO: share the host's device; q2pt creates its own for now */
		return Q2PT_ERROR_INVALID_ARGUMENT;
	}

	if (info->material_file_count && !info->material_files)
		return Q2PT_ERROR_INVALID_ARGUMENT;

	q2pt_host_set(&info->host);
	q2pt_host_init();
	q2pt_host_set_material_files(info->material_files, info->material_file_count);
	R_RegisterFunctionsRTX();

	r_config.width = (int)info->width;
	r_config.height = (int)info->height;
	r_config.flags = 0;

	bool ok;
	ref_type_t type = REF_TYPE_NONE;
	/* as the client does after R_Init (src/client/refresh.c) */
	ENGINE_CALL(ok, type = R_Init(true); R_ClearDebugLines(); R_InitDebugText());
	if (!ok || type != REF_TYPE_VKPT)
		return Q2PT_ERROR_VULKAN;

	memset(&the_context, 0, sizeof(the_context));
	the_context.width = info->width;
	the_context.height = info->height;
	context_in_use = true;
	*out_context = &the_context;
	return Q2PT_OK;
}

static void free_materials(q2pt_context_t* context)
{
	for (uint32_t i = 0; i < context->num_materials; i++)
		Z_Free((void*)context->materials[i].name);
	Z_Free(context->materials);
	context->materials = NULL;
	context->num_materials = 0;
}

static void free_meshes(q2pt_mesh_t** meshes, uint32_t* count)
{
	for (uint32_t i = 0; i < *count; i++) {
		Z_Free((void*)(*meshes)[i].vertices);
		Z_Free((void*)(*meshes)[i].indices);
		Z_Free((void*)(*meshes)[i].material_indices);
	}
	Z_Free(*meshes);
	*meshes = NULL;
	*count = 0;
}

static void copy_meshes(q2pt_mesh_t** dst_meshes, uint32_t* dst_count, const q2pt_mesh_t* meshes, uint32_t count)
{
	q2pt_mesh_t* copy = count ? Z_Mallocz(count * sizeof(*copy)) : NULL;
	for (uint32_t i = 0; i < count; i++) {
		const q2pt_mesh_t* m = &meshes[i];
		copy[i] = *m;
		size_t vsize = m->vertex_count * sizeof(*m->vertices);
		size_t isize = m->triangle_count * 3 * sizeof(*m->indices);
		size_t msize = m->triangle_count * sizeof(*m->material_indices);
		copy[i].vertices = memcpy(Z_Malloc(vsize ? vsize : 1), m->vertices, vsize);
		copy[i].indices = memcpy(Z_Malloc(isize ? isize : 1), m->indices, isize);
		copy[i].material_indices = memcpy(Z_Malloc(msize ? msize : 1), m->material_indices, msize);
	}
	free_meshes(dst_meshes, dst_count);
	*dst_meshes = copy;
	*dst_count = count;
}

static void free_world_copy(q2pt_context_t* context)
{
	free_meshes(&context->world, &context->num_world_meshes);
}

static void copy_world(q2pt_context_t* context, const q2pt_mesh_t* meshes, uint32_t count)
{
	copy_meshes(&context->world, &context->num_world_meshes, meshes, count);
}

static bool valid_context(const q2pt_context_t* context)
{
	return context && context == &the_context && context_in_use;
}

void q2pt_destroy(q2pt_context_t* context)
{
	if (!context || context != &the_context || !context_in_use)
		return;

	bool ok;
	ENGINE_CALL(ok, q2pt_target_destroy_shared(); R_Shutdown(true); vkpt_library_release_world());
	(void)ok;
	free_materials(context);
	free_world_copy(context);
	context_in_use = false;
}

q2pt_result_t q2pt_resize(q2pt_context_t* context, uint32_t width, uint32_t height)
{
	if (!context || context != &the_context || !context_in_use || !width || !height)
		return Q2PT_ERROR_INVALID_ARGUMENT;

	/* the images are made again at the next frame */
	R_ModeChanged((int)width, (int)height, 0);
	context->width = width;
	context->height = height;
	return Q2PT_OK;
}

q2pt_result_t q2pt_set_materials(q2pt_context_t* context, const q2pt_material_t* materials, uint32_t count)
{
	if (!valid_context(context) || (count && !materials))
		return Q2PT_ERROR_INVALID_ARGUMENT;
	for (uint32_t i = 0; i < count; i++)
		if (!materials[i].name || strlen(materials[i].name) >= MAX_QPATH)
			return Q2PT_ERROR_INVALID_ARGUMENT;

	free_materials(context);
	if (count) {
		context->materials = Z_Mallocz(count * sizeof(*materials));
		for (uint32_t i = 0; i < count; i++) {
			context->materials[i] = materials[i];
			context->materials[i].name = Z_CopyString(materials[i].name);
		}
	}
	context->num_materials = count;
	/* takes effect at the next q2pt_set_world */
	return Q2PT_OK;
}

static q2pt_result_t load_world(q2pt_context_t* context, const q2pt_mesh_t* meshes, uint32_t count);

q2pt_result_t q2pt_set_world(q2pt_context_t* context, const q2pt_mesh_t* meshes, uint32_t count)
{
	if (!valid_context(context) || !meshes || !count)
		return Q2PT_ERROR_INVALID_ARGUMENT;

	q2pt_result_t result = load_world(context, meshes, count);
	if (result == Q2PT_OK && meshes != context->world)
		copy_world(context, meshes, count);
	return result;
}

static q2pt_result_t load_world(q2pt_context_t* context, const q2pt_mesh_t* meshes, uint32_t count)
{
	bsp_t* bsp = NULL;
	bool ok;
	ENGINE_CALL(ok, bsp = q2pt_world_build(context->materials, context->num_materials, meshes, count));
	if (!ok)
		return Q2PT_ERROR_OUT_OF_MEMORY;
	if (!bsp)
		return Q2PT_ERROR_INVALID_ARGUMENT;

	ENGINE_CALL(ok,
		bsp_mesh_register_textures(bsp);
		q2pt_world_set_uvs(bsp, meshes, count);
		vkpt_library_load_world(bsp));
	if (!ok)
		return Q2PT_ERROR_VULKAN;

	context->world_loaded = true;
	context->world_dirty = false;
	/* loading a world frees models of the previous registration, the instances among them */
	memset(context->instance_models, 0, sizeof(context->instance_models));
	context->instances_dirty = context->num_instances > 0;
	num_accumulated_frames = 0;
	return Q2PT_OK;
}

q2pt_result_t q2pt_set_instances(q2pt_context_t* context, const q2pt_mesh_t* meshes, uint32_t count)
{
	if (!valid_context(context) || (count && !meshes) || count > Q2PT_MAX_INSTANCES)
		return Q2PT_ERROR_INVALID_ARGUMENT;
	for (uint32_t i = 0; i < count; i++)
		if (!q2pt_meshes_valid(context->materials, context->num_materials, &meshes[i], 1))
			return Q2PT_ERROR_INVALID_ARGUMENT;

	copy_meshes(&context->instances, &context->num_instances, meshes, count);
	context->instances_dirty = true;
	num_accumulated_frames = 0;
	return Q2PT_OK;
}

static q2pt_result_t build_instances(q2pt_context_t* context)
{
	bool ok;
	int ret = 0;
	ENGINE_CALL(ok,
		/* the models of the last set may be in use by frames in flight */
		vkDeviceWaitIdle(qvk.device);
		q2pt_instances_free(context->instance_models, Q2PT_MAX_INSTANCES);
		ret = q2pt_instances_build(context->instances, context->num_instances,
			context->materials, context->num_materials, context->instance_models));
	if (!ok)
		return Q2PT_ERROR_VULKAN;
	if (ret == Q_ERR_OUT_OF_SLOTS || ret == Q_ERR(ENOMEM))
		return Q2PT_ERROR_OUT_OF_MEMORY;
	if (ret)
		return Q2PT_ERROR_INVALID_ARGUMENT;

	memset(context->instance_entities, 0, sizeof(context->instance_entities));
	for (uint32_t i = 0; i < context->num_instances; i++) {
		entity_t* e = &context->instance_entities[i];
		e->model = context->instance_models[i];
		e->scale = 1.f;
		e->alpha = 1.f;
		e->id = (int)i + 1;
	}
	context->instances_dirty = false;
	return Q2PT_OK;
}

int MAT_LibrarySetAttribute(const char* name, const char* key, const char* value, bool* world_changed);

q2pt_result_t q2pt_set_material_attribute(q2pt_context_t* context, const char* name,
	const char* key, const char* value)
{
	if (!valid_context(context) || !name || !key || !value)
		return Q2PT_ERROR_INVALID_ARGUMENT;

	char path[MAX_QPATH];
	if (Q_concat(path, sizeof(path), "textures/", name) >= sizeof(path))
		return Q2PT_ERROR_INVALID_ARGUMENT;

	bool ok, world_changed = false;
	int ret = 0;
	ENGINE_CALL(ok, ret = MAT_LibrarySetAttribute(path, key, value, &world_changed));
	if (!ok)
		return Q2PT_ERROR_VULKAN;
	if (ret == Q_ERR(ENOENT))
		return Q2PT_ERROR_FILE_NOT_FOUND;
	if (ret < 0)
		return Q2PT_ERROR_INVALID_ARGUMENT;

	if (world_changed)
		context->world_dirty = true;
	num_accumulated_frames = 0;
	return Q2PT_OK;
}

static bool same_camera(const q2pt_camera_t* a, const q2pt_camera_t* b)
{
	return !memcmp(a, b, sizeof(*a));
}

q2pt_result_t q2pt_set_camera(q2pt_context_t* context, const q2pt_camera_t* camera)
{
	if (!valid_context(context) || !camera || camera->fov_x <= 0 || camera->fov_x > 179
		|| camera->fov_y <= 0 || camera->fov_y > 179)
		return Q2PT_ERROR_INVALID_ARGUMENT;

	if (!context->has_camera || !same_camera(&context->camera, camera))
		context->camera_moved = true;
	context->camera = *camera;
	context->has_camera = true;
	return Q2PT_OK;
}

void q2pt_reset_accumulation(q2pt_context_t* context)
{
	if (valid_context(context))
		num_accumulated_frames = 0;
}

#define RAD2DEG_F(a) ((a) * (180.0f / (float)M_PI))

/* forward, right and up to Quake's pitch, yaw and roll (the inverse of AngleVectors) */
static void camera_angles(const q2pt_camera_t* c, vec3_t angles)
{
	angles[PITCH] = RAD2DEG_F(asinf(-Q_clipf(c->forward[2], -1.f, 1.f)));
	angles[YAW] = RAD2DEG_F(atan2f(c->forward[1], c->forward[0]));
	angles[ROLL] = RAD2DEG_F(atan2f(-c->right[2], c->up[2]));
}

static q2pt_result_t render_frame(q2pt_context_t* context)
{
	if (!context->has_camera)
		return Q2PT_ERROR_INVALID_ARGUMENT;

	if (context->world_dirty && context->world) {
		q2pt_result_t result = load_world(context, context->world, context->num_world_meshes);
		if (result != Q2PT_OK)
			return result;
	}

	if (context->instances_dirty) {
		q2pt_result_t result = build_instances(context);
		if (result != Q2PT_OK)
			return result;
	}

	bool still = !context->camera_moved;
	if (context->camera_moved) {
		num_accumulated_frames = 0;
		context->camera_moved = false;
	}
	/* the game's photo mode: accumulate while nothing moves */
	Cvar_Set("cl_paused", still ? "2" : "0");
	Cvar_Set("sv_paused", still ? "1" : "0");

	for (int i = 0; i < MAX_LIGHTSTYLES; i++)
		lightstyles[i].white = 1.f;

	memset(&refdef, 0, sizeof(refdef));
	refdef.width = (int)context->width;
	refdef.height = (int)context->height;
	refdef.fov_x = context->camera.fov_x;
	refdef.fov_y = context->camera.fov_y;
	VectorCopy(context->camera.origin, refdef.vieworg);
	camera_angles(&context->camera, refdef.viewangles);
	refdef.time = context->time;
	refdef.rdflags = context->world_loaded ? 0 : RDF_NOWORLDMODEL;
	refdef.lightstyles = lightstyles;
	/* the host's own light or fog data switches the built-in ones off */
	bool host_lights = q2pt_hostdata_is_set(Q2PT_HOST_DATA_LIGHTS);
	bool host_fog = q2pt_hostdata_is_set(Q2PT_HOST_DATA_FOG);
	refdef.entities = context->instance_entities;
	refdef.num_entities = (int)context->num_instances;
	refdef.dlights = context->lights;
	refdef.num_dlights = host_lights ? 0 : (int)context->num_lights;
	if (context->fog_set || host_fog) {
		memset(fog_volumes, 0, sizeof(fog_volumes));
		if (!host_fog)
			memcpy(fog_volumes, context->fog, context->num_fog * sizeof(*context->fog));
	}
	context->time += 1.f / 60.f;

	bool ok;
	VkResult upload = VK_SUCCESS;
	ENGINE_CALL(ok,
		R_BeginFrame();
		upload = q2pt_hostdata_upload();
		R_RenderFrame(&refdef);
		R_EndFrame());
	if (upload != VK_SUCCESS)
		return Q2PT_ERROR_VULKAN;
	return ok ? Q2PT_OK : Q2PT_ERROR_VULKAN;
}

static bool finite3(const float v[3])
{
	return isfinite(v[0]) && isfinite(v[1]) && isfinite(v[2]);
}

q2pt_result_t q2pt_set_lights(q2pt_context_t* context, const q2pt_light_t* lights, uint32_t count)
{
	if (!valid_context(context) || (count && !lights) || count > MAX_DLIGHTS)
		return Q2PT_ERROR_INVALID_ARGUMENT;

	dlight_t converted[MAX_DLIGHTS];
	memset(converted, 0, sizeof(converted));
	for (uint32_t i = 0; i < count; i++) {
		const q2pt_light_t* src = &lights[i];
		dlight_t* dst = &converted[i];
		if (!finite3(src->origin) || !finite3(src->color) || !(src->radius > 0.f))
			return Q2PT_ERROR_INVALID_ARGUMENT;

		VectorCopy(src->origin, dst->origin);
		VectorCopy(src->color, dst->color);
		dst->intensity = 25.f;   /* the renderer scales colour by intensity / 25 */
		dst->radius = src->radius;

		switch (src->kind) {
		case Q2PT_LIGHT_SPHERE:
			dst->light_type = DLIGHT_SPHERE;
			break;
		case Q2PT_LIGHT_SPOT: {
			vec3_t dir;
			VectorCopy(src->spot_direction, dir);
			if (!finite3(dir) || VectorNormalize(dir) == 0.f
				|| !(src->spot_cos_total_width >= -1.f && src->spot_cos_total_width <= 1.f)
				|| !(src->spot_cos_falloff_start >= src->spot_cos_total_width
					&& src->spot_cos_falloff_start <= 1.f))
				return Q2PT_ERROR_INVALID_ARGUMENT;
			dst->light_type = DLIGHT_SPOT;
			dst->spot.emission_profile = DLIGHT_SPOT_EMISSION_PROFILE_FALLOFF;
			VectorCopy(dir, dst->spot.direction);
			dst->spot.cos_total_width = src->spot_cos_total_width;
			dst->spot.cos_falloff_start = src->spot_cos_falloff_start;
			break;
		}
		case Q2PT_LIGHT_DIRECTIONAL: {
			vec3_t dir;
			VectorCopy(src->spot_direction, dir);
			if (!finite3(dir) || VectorNormalize(dir) == 0.f)
				return Q2PT_ERROR_INVALID_ARGUMENT;
			dst->light_type = DLIGHT_DIRECTIONAL;
			VectorCopy(dir, dst->spot.direction);
			break;
		}
		case Q2PT_LIGHT_WINDOWED_SPOT: {
			vec3_t dir;
			VectorCopy(src->spot_direction, dir);
			if (!finite3(dir) || VectorNormalize(dir) == 0.f
				|| !(src->max_distance > 0.f) || !isfinite(src->max_distance)
				|| !(src->umbra_angle > 0.f && src->umbra_angle <= 90.f)
				|| !(src->penumbra_angle >= 0.f && src->penumbra_angle <= src->umbra_angle))
				return Q2PT_ERROR_INVALID_ARGUMENT;
			dst->light_type = DLIGHT_SPOT;
			dst->spot.emission_profile = DLIGHT_SPOT_EMISSION_PROFILE_WINDOWED;
			VectorCopy(dir, dst->spot.direction);
			dst->spot.max_distance = src->max_distance;
			dst->spot.umbra_angle = DEG2RAD(src->umbra_angle);
			dst->spot.penumbra_angle = DEG2RAD(src->penumbra_angle);
			break;
		}
		default:
			return Q2PT_ERROR_INVALID_ARGUMENT;
		}
	}

	memcpy(context->lights, converted, sizeof(converted));
	context->num_lights = count;
	num_accumulated_frames = 0;
	return Q2PT_OK;
}

q2pt_result_t q2pt_set_fog(q2pt_context_t* context, const q2pt_fog_volume_t* volumes, uint32_t count)
{
	if (!valid_context(context) || (count && !volumes) || count > MAX_FOG_VOLUMES)
		return Q2PT_ERROR_INVALID_ARGUMENT;

	fog_volume_t converted[MAX_FOG_VOLUMES];
	memset(converted, 0, sizeof(converted));
	for (uint32_t i = 0; i < count; i++) {
		const q2pt_fog_volume_t* src = &volumes[i];
		fog_volume_t* dst = &converted[i];
		if (!finite3(src->mins) || !finite3(src->maxs) || !finite3(src->color)
			|| !(src->half_extinction_distance > 0.f) || src->softface < 0 || src->softface > 6)
			return Q2PT_ERROR_INVALID_ARGUMENT;
		for (int axis = 0; axis < 3; axis++)
			if (!(src->mins[axis] < src->maxs[axis]))
				return Q2PT_ERROR_INVALID_ARGUMENT;

		/* fog.c: softface 1, 3, 5 fade out towards point_a, 2, 4, 6 towards point_b */
		VectorCopy(src->mins, dst->point_a);
		VectorCopy(src->maxs, dst->point_b);
		VectorCopy(src->color, dst->color);
		dst->half_extinction_distance = src->half_extinction_distance;
		dst->softface = src->softface;
	}

	memcpy(context->fog, converted, sizeof(converted));
	context->num_fog = count;
	context->fog_set = true;
	num_accumulated_frames = 0;
	return Q2PT_OK;
}

static q2pt_result_t set_host_data(q2pt_context_t* context, int slot, const void* data,
	size_t size, uint32_t count)
{
	if (!valid_context(context) || (size && !data) || size > Q2PT_MAX_HOST_DATA_SIZE)
		return Q2PT_ERROR_INVALID_ARGUMENT;
	if (!q2pt_hostdata_set(slot, data, size, count))
		return Q2PT_ERROR_OUT_OF_MEMORY;
	num_accumulated_frames = 0;
	return Q2PT_OK;
}

q2pt_result_t q2pt_set_light_data(q2pt_context_t* context, const void* data, size_t size, uint32_t count)
{
	return set_host_data(context, Q2PT_HOST_DATA_LIGHTS, data, size, count);
}

q2pt_result_t q2pt_set_fog_data(q2pt_context_t* context, const void* data, size_t size, uint32_t count)
{
	return set_host_data(context, Q2PT_HOST_DATA_FOG, data, size, count);
}

/* q2pt_set_option names and the engine settings behind them */
static const struct { const char* name; const char* cvar; float min, max; } options[] = {
	{ "render_scale", "viewsize", 25, 200 },
	{ "fsr", "flt_fsr_enable", 0, 1 },
	{ "dynamic_resolution", "drs_enable", 0, 1 },
	{ "sky", "physical_sky", 0, 2 },
	{ "sky_brightness", "physical_sky_brightness", -10, 10 },
	{ "sun_elevation", "sun_elevation", -90, 90 },
	{ "sun_azimuth", "sun_azimuth", -360, 360 },
	{ "sun_angle", "sun_angle", 0, 20 },
	{ "sun_brightness", "sun_brightness", 0, 100 },
	{ "god_rays", "gr_enable", 0, 1 },
	{ "max_accumulated_frames", "pt_accumulation_rendering_framenum", 1, 1000000 },
};

q2pt_result_t q2pt_set_option(q2pt_context_t* context, const char* name, float value)
{
	if (!valid_context(context) || !name || !isfinite(value))
		return Q2PT_ERROR_INVALID_ARGUMENT;
	for (size_t i = 0; i < sizeof(options) / sizeof(options[0]); i++) {
		if (strcmp(options[i].name, name))
			continue;
		if (value < options[i].min || value > options[i].max)
			return Q2PT_ERROR_INVALID_ARGUMENT;
		char text[32];
		Q_snprintf(text, sizeof(text), "%g", value);
		bool ok;
		ENGINE_CALL(ok, Cvar_Set(options[i].cvar, text));
		num_accumulated_frames = 0;
		return ok ? Q2PT_OK : Q2PT_ERROR_VULKAN;
	}
	return Q2PT_ERROR_INVALID_ARGUMENT;
}

uint32_t q2pt_accumulated_frames(q2pt_context_t* context)
{
	return valid_context(context) && num_accumulated_frames > 0 ? (uint32_t)num_accumulated_frames : 0;
}

q2pt_result_t q2pt_get_vulkan(q2pt_context_t* context, q2pt_vulkan_t* out)
{
	if (!valid_context(context) || !out)
		return Q2PT_ERROR_INVALID_ARGUMENT;
	q2pt_target_device(out);
	return Q2PT_OK;
}

q2pt_result_t q2pt_render(q2pt_context_t* context, const q2pt_target_t* target)
{
	if (!valid_context(context) || !target || !target->image)
		return Q2PT_ERROR_INVALID_ARGUMENT;

	q2pt_result_t result = render_frame(context);
	if (result != Q2PT_OK)
		return result;

	bool ok;
	VkResult res = VK_SUCCESS;
	ENGINE_CALL(ok, res = q2pt_target_copy(target->image, target->final_layout,
		target->wait_semaphore, target->signal_semaphore));
	return ok && res == VK_SUCCESS ? Q2PT_OK : Q2PT_ERROR_VULKAN;
}

q2pt_result_t q2pt_create_shared_image(q2pt_context_t* context, q2pt_shared_image_t* out)
{
	if (!valid_context(context) || !out)
		return Q2PT_ERROR_INVALID_ARGUMENT;

	/* the render images follow a resize at the next frame: make the shared one at that size */
	bool ok;
	VkResult res = VK_SUCCESS;
	ENGINE_CALL(ok, res = q2pt_target_create_shared(context->width, context->height, out));
	if (!ok)
		return Q2PT_ERROR_VULKAN;
	if (res == VK_ERROR_EXTENSION_NOT_PRESENT)
		return Q2PT_ERROR_NOT_SUPPORTED;
	if (res != VK_SUCCESS)
		return res == VK_ERROR_OUT_OF_DEVICE_MEMORY || res == VK_ERROR_OUT_OF_HOST_MEMORY
			? Q2PT_ERROR_OUT_OF_MEMORY : Q2PT_ERROR_VULKAN;
	context->shared_width = out->width;
	context->shared_height = out->height;
	return Q2PT_OK;
}

q2pt_result_t q2pt_render_shared(q2pt_context_t* context, bool wait_for_release)
{
	if (!valid_context(context) || !context->shared_width)
		return Q2PT_ERROR_INVALID_ARGUMENT;
	if (context->shared_width != context->width || context->shared_height != context->height)
		return Q2PT_ERROR_SIZE_CHANGED;

	q2pt_result_t result = render_frame(context);
	if (result != Q2PT_OK)
		return result;

	bool ok;
	VkResult res = VK_SUCCESS;
	ENGINE_CALL(ok, res = q2pt_target_render_shared(wait_for_release));
	return ok && res == VK_SUCCESS ? Q2PT_OK : Q2PT_ERROR_VULKAN;
}

void q2pt_destroy_shared_image(q2pt_context_t* context)
{
	if (!valid_context(context))
		return;
	bool ok;
	ENGINE_CALL(ok, q2pt_target_destroy_shared());
	(void)ok;
	context->shared_width = context->shared_height = 0;
}

q2pt_result_t q2pt_render_to_memory(q2pt_context_t* context, uint8_t* rgba8, size_t size)
{
	if (!valid_context(context) || !rgba8 || size < (size_t)context->width * context->height * 4)
		return Q2PT_ERROR_INVALID_ARGUMENT;

	q2pt_result_t result = render_frame(context);
	if (result != Q2PT_OK)
		return result;

	screenshot_t shot;
	memset(&shot, 0, sizeof(shot));
	bool ok;
	ENGINE_CALL(ok, IMG_ReadPixels(&shot));
	if (!ok || !shot.pixels)
		return Q2PT_ERROR_VULKAN;

	/* RGB rows, bottom row first, to RGBA top row first */
	uint32_t w = min((uint32_t)shot.width, context->width);
	uint32_t h = min((uint32_t)shot.height, context->height);
	for (uint32_t y = 0; y < h; y++) {
		const byte* src = shot.pixels + (size_t)shot.rowbytes * (shot.height - 1 - y);
		uint8_t* dst = rgba8 + (size_t)y * context->width * 4;
		for (uint32_t x = 0; x < w; x++) {
			dst[x * 4 + 0] = src[x * 3 + 0];
			dst[x * 4 + 1] = src[x * 3 + 1];
			dst[x * 4 + 2] = src[x * 3 + 2];
			dst[x * 4 + 3] = 255;
		}
	}
	FS_FreeTempMem(shot.pixels);
	return Q2PT_OK;
}
