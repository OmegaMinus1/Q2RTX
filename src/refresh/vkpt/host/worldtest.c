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
q2pt_worldtest <baseq2 directory> <output prefix>

Renders a test room through the q2pt API, with no window and no BSP file: metal walls, a floor,
a pillar, a block and a light panel in the ceiling (the textures of the TrenchBroom test map).
Writes <prefix>_realtime.ppm (the first frame, real-time path with the denoiser) and
<prefix>_accumulated.ppm (after accumulating with the camera still), then changes two
materials as a material editor would and writes <prefix>_materials.ppm, then adds a sphere
light, a spot light, ground fog and a crate instance and writes <prefix>_lights.ppm. Uses the GPU.
Environment: Q2PT_SIZE=WxH (default 1280x720), Q2PT_SET="cvar=value ..." for engine settings.
*/

#include "q2pt/q2pt.h"
#include "hostfiles.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 1280x720: at 640x360 the god rays pass shows bright blocks (an engine issue, not the
   library's; see doc/q2pt-dependencies.md) */
static int WIDTH = 1280, HEIGHT = 720;
#define MAX_TRIS 256

enum { MAT_WALL, MAT_FLOOR, MAT_TRIM, MAT_LIGHT, MAT_COUNT };

static q2pt_vertex_t vertices[MAX_TRIS * 3];
static uint32_t indices[MAX_TRIS * 3];
static uint32_t material_indices[MAX_TRIS];
static uint32_t num_vertices, num_tris;

static void sub(const float* a, const float* b, float* o) { for (int i = 0; i < 3; i++) o[i] = a[i] - b[i]; }
static void cross(const float* a, const float* b, float* o)
{
	o[0] = a[1] * b[2] - a[2] * b[1];
	o[1] = a[2] * b[0] - a[0] * b[2];
	o[2] = a[0] * b[1] - a[1] * b[0];
}
static float dot(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

/* a quad facing `normal`, textured with Quake's world-aligned projection (64 texels per repeat) */
static void add_quad(const float c[4][3], const float normal[3], uint32_t material)
{
	float e1[3], e2[3], n[3];
	sub(c[1], c[0], e1);
	sub(c[2], c[0], e2);
	cross(e1, e2, n);
	int order[4] = { 0, 1, 2, 3 };
	if (dot(n, normal) < 0) { order[1] = 3; order[3] = 1; }

	int axis = fabsf(normal[2]) >= fabsf(normal[0]) && fabsf(normal[2]) >= fabsf(normal[1]) ? 2
		: fabsf(normal[0]) >= fabsf(normal[1]) ? 0 : 1;
	uint32_t base = num_vertices;
	for (int k = 0; k < 4; k++) {
		q2pt_vertex_t* v = &vertices[num_vertices++];
		memcpy(v->position, c[order[k]], sizeof(v->position));
		memcpy(v->normal, normal, sizeof(v->normal));
		const float* p = v->position;
		v->uv[0] = (axis == 0 ? p[1] : p[0]) / 64.f;
		v->uv[1] = -(axis == 2 ? p[1] : p[2]) / 64.f;
	}
	static const int tri[6] = { 0, 1, 2, 0, 2, 3 };
	for (int k = 0; k < 6; k++)
		indices[num_tris * 3 + k] = base + tri[k];
	material_indices[num_tris++] = material;
	material_indices[num_tris++] = material;
}

/* an axis-aligned box; inward = faces point inside (a room) */
static void add_box(const float mn[3], const float mx[3], int inward, uint32_t material, uint32_t floor_material)
{
	for (int a = 0; a < 3; a++) {
		for (int side = 0; side < 2; side++) {
			int b = (a + 1) % 3, c = (a + 2) % 3;
			float corners[4][3];
			float uv[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
			for (int k = 0; k < 4; k++) {
				corners[k][a] = side ? mx[a] : mn[a];
				corners[k][b] = uv[k][0] ? mx[b] : mn[b];
				corners[k][c] = uv[k][1] ? mx[c] : mn[c];
			}
			float normal[3] = { 0, 0, 0 };
			normal[a] = (side ? 1.f : -1.f) * (inward ? -1.f : 1.f);
			int is_floor = a == 2 && normal[2] > 0;
			add_quad((const float (*)[3])corners, normal, is_floor ? floor_material : material);
		}
	}
}

static int write_ppm(const char* path, const uint8_t* rgba)
{
	FILE* f = fopen(path, "wb");
	if (!f)
		return 0;
	fprintf(f, "P6\n%d %d\n255\n", WIDTH, HEIGHT);
	for (int i = 0; i < WIDTH * HEIGHT; i++)
		fwrite(rgba + i * 4, 1, 3, f);
	fclose(f);
	return 1;
}

static double mean_level(const uint8_t* rgba)
{
	double sum = 0;
	for (int i = 0; i < WIDTH * HEIGHT; i++)
		sum += (rgba[i * 4] + rgba[i * 4 + 1] + rgba[i * 4 + 2]) / 3.0;
	return sum / (WIDTH * HEIGHT);
}

static int errors;

/* engine settings: Q2PT_SET="name=value name=value" */
struct cvar_s* Cvar_Set(const char* name, const char* value);
static void apply_settings(void)
{
	const char* env = getenv("Q2PT_SET");
	if (!env)
		return;
	char buf[1024];
	snprintf(buf, sizeof(buf), "%s", env);
	for (char* tok = strtok(buf, " "); tok; tok = strtok(NULL, " ")) {
		char* eq = strchr(tok, '=');
		if (!eq)
			continue;
		*eq = 0;
		Cvar_Set(tok, eq + 1);
		printf("set %s %s\n", tok, eq + 1);
	}
}

static void host_log(void* user, q2pt_log_level_t level, const char* message)
{
	(void)user;
	if (level == Q2PT_LOG_DEBUG || level == Q2PT_LOG_INFO)
		return;
	if (level == Q2PT_LOG_ERROR) errors++;
	fputs(message, stderr);
}

int main(int argc, char** argv)
{
	if (argc != 3) {
		fprintf(stderr, "usage: %s <baseq2 directory> <output prefix>\n", argv[0]);
		return 2;
	}
	hostfiles_open(argv[1]);
	if (getenv("Q2PT_SIZE")) /* WxH */
		sscanf(getenv("Q2PT_SIZE"), "%dx%d", &WIDTH, &HEIGHT);

	/* the room: 512 x 512 x 192, with a pillar, a block and a ceiling light */
	add_box((float[]){ -256, -256, 0 }, (float[]){ 256, 256, 192 }, 1, MAT_WALL, MAT_FLOOR);
	add_box((float[]){ 64, -64, 0 }, (float[]){ 128, 0, 192 }, 0, MAT_TRIM, MAT_TRIM);
	add_box((float[]){ -96, 96, 0 }, (float[]){ -32, 160, 48 }, 0, MAT_TRIM, MAT_TRIM);
	const float panel[4][3] = { { -48, -48, 190 }, { 48, -48, 190 }, { 48, 48, 190 }, { -48, 48, 190 } };
	add_quad(panel, (float[]){ 0, 0, -1 }, MAT_LIGHT);

	const q2pt_material_t materials[MAT_COUNT] = {
		[MAT_WALL] = { "e1u1/metal1_1", 0, 0 },
		[MAT_FLOOR] = { "e1u1/floor3_1", 0, 0 },
		[MAT_TRIM] = { "e1u1/metal3_1", 0, 0 },
		[MAT_LIGHT] = { "e1u1/baselt_2", Q2PT_SURF_LIGHT, 800 },
	};

	static const char* const material_files[] = { "materials/baseq2.mat" };
	q2pt_create_info_t info = {
		.host = { NULL, host_log, host_load_file, host_free_file },
		.width = WIDTH,
		.height = HEIGHT,
		.material_files = material_files,
		.material_file_count = 1,
	};
	q2pt_context_t* context;
	q2pt_result_t r = q2pt_create(&info, &context);
	if (r != Q2PT_OK) { printf("q2pt_create -> %d\n", r); return 1; }

	apply_settings();

	r = q2pt_set_materials(context, materials, MAT_COUNT);
	if (r != Q2PT_OK) { printf("q2pt_set_materials -> %d\n", r); return 1; }

	q2pt_mesh_t mesh = {
		.vertices = vertices, .vertex_count = num_vertices,
		.indices = indices, .material_indices = material_indices, .triangle_count = num_tris,
	};
	r = q2pt_set_world(context, &mesh, 1);
	printf("world: %u triangles, q2pt_set_world -> %d\n", num_tris, r);
	if (r != Q2PT_OK) return 1;

	/* from a corner, looking at the pillar, slightly down */
	q2pt_camera_t camera = {
		.origin = { -220, -220, 96 },
		.fov_x = 90.f,
		.fov_y = 2.f * atanf(tanf(45.f * (float)M_PI / 180.f) * HEIGHT / WIDTH) * 180.f / (float)M_PI,
	};
	float yaw = 45.f * (float)M_PI / 180.f, pitch = 10.f * (float)M_PI / 180.f;
	camera.forward[0] = cosf(pitch) * cosf(yaw);
	camera.forward[1] = cosf(pitch) * sinf(yaw);
	camera.forward[2] = -sinf(pitch);
	camera.right[0] = sinf(yaw);
	camera.right[1] = -cosf(yaw);
	camera.right[2] = 0;
	cross(camera.right, camera.forward, camera.up);
	q2pt_set_camera(context, &camera);

	uint8_t* image = malloc(WIDTH * HEIGHT * 4);
	char path[1024];
	const int frames = 120;
	for (int i = 0; i < frames; i++) {
		r = q2pt_render_to_memory(context, image, WIDTH * HEIGHT * 4);
		if (r != Q2PT_OK) { printf("q2pt_render_to_memory -> %d (frame %d)\n", r, i); return 1; }
		if (i == 0) {
			snprintf(path, sizeof(path), "%s_realtime.ppm", argv[2]);
			write_ppm(path, image);
			printf("frame 1 (real time): mean level %.1f\n", mean_level(image));
		}
	}
	snprintf(path, sizeof(path), "%s_accumulated.ppm", argv[2]);
	write_ppm(path, image);
	double level = mean_level(image);
	printf("frame %d (accumulated): mean level %.1f\n", frames, level);

	/* the material editor's live changes */
	int material_ok = 1;
	r = q2pt_set_material_attribute(context, "e1u1/floor3_1", "specular_factor", "3");
	printf("set floor specular_factor 3 -> %d\n", r);
	material_ok &= r == Q2PT_OK;
	r = q2pt_set_material_attribute(context, "e1u1/metal3_1", "kind", "CHROME");
	printf("set trim kind CHROME (rebuilds the world) -> %d\n", r);
	material_ok &= r == Q2PT_OK;
	r = q2pt_set_material_attribute(context, "no/such_texture", "kind", "CHROME");
	printf("unknown material -> %d (expected %d)\n", r, Q2PT_ERROR_FILE_NOT_FOUND);
	material_ok &= r == Q2PT_ERROR_FILE_NOT_FOUND;
	for (int i = 0; i < frames; i++) {
		r = q2pt_render_to_memory(context, image, WIDTH * HEIGHT * 4);
		if (r != Q2PT_OK) { printf("q2pt_render_to_memory -> %d after material changes\n", r); return 1; }
	}
	snprintf(path, sizeof(path), "%s_materials.ppm", argv[2]);
	write_ppm(path, image);
	printf("after material changes: mean level %.1f\n", mean_level(image));

	/* an instance: a crate turned 30 degrees, 1.5 times as big, standing on the floor */
	int lights_ok = 1;
	{
		uint32_t first_tri = num_tris;
		add_box((float[]){ -16, -16, -16 }, (float[]){ 16, 16, 16 }, 0, MAT_WALL, MAT_WALL);
		const float c = cosf(30.f * (float)M_PI / 180.f) * 1.5f, sn = sinf(30.f * (float)M_PI / 180.f) * 1.5f;
		q2pt_mesh_t crate = {
			.vertices = vertices, .vertex_count = num_vertices,
			.indices = indices + first_tri * 3, .material_indices = material_indices + first_tri,
			.triangle_count = num_tris - first_tri,
			.transform = { c, -sn, 0, -150,   sn, c, 0, -40,   0, 0, 1.5f, 24 },
		};
		r = q2pt_set_instances(context, &crate, 1);
		printf("set 1 instance -> %d\n", r);
		lights_ok &= r == Q2PT_OK;
		crate.material_indices = (const uint32_t[]){ 99 };
		crate.triangle_count = 1;
		r = q2pt_set_instances(context, &crate, 1);
		printf("instance with a bad material -> %d (expected %d)\n", r, Q2PT_ERROR_INVALID_ARGUMENT);
		lights_ok &= r == Q2PT_ERROR_INVALID_ARGUMENT;
	}

	/* moving lights and fog */
	q2pt_light_t lights[2] = {
		{ .kind = Q2PT_LIGHT_SPHERE, .origin = { -64, 128, 80 }, .radius = 8,
		  .color = { 40, 8, 4 } },   /* warm, above the block */
		{ .kind = Q2PT_LIGHT_SPOT, .origin = { 240, -240, 150 }, .radius = 4,
		  .color = { 300, 500, 1600 }, .spot_direction = { -144, 208, -100 },
		  .spot_cos_total_width = 0.94f, .spot_cos_falloff_start = 0.97f },  /* blue, at the pillar */
	};
	r = q2pt_set_lights(context, lights, 2);
	printf("set 2 lights -> %d\n", r);
	lights_ok &= r == Q2PT_OK;
	q2pt_fog_volume_t fog = { .mins = { -256, -256, 0 }, .maxs = { 256, 256, 64 },
		.color = { 0.6f, 0.6f, 0.65f }, .half_extinction_distance = 160, .softface = 6 };
	r = q2pt_set_fog(context, &fog, 1);
	printf("set ground fog -> %d\n", r);
	lights_ok &= r == Q2PT_OK;
	q2pt_light_t too_many[33] = { 0 };
	r = q2pt_set_lights(context, too_many, 33);
	printf("33 lights -> %d (expected %d)\n", r, Q2PT_ERROR_INVALID_ARGUMENT);
	lights_ok &= r == Q2PT_ERROR_INVALID_ARGUMENT;
	q2pt_fog_volume_t flat = fog;
	flat.maxs[2] = 0;
	r = q2pt_set_fog(context, &flat, 1);
	printf("flat fog box -> %d (expected %d)\n", r, Q2PT_ERROR_INVALID_ARGUMENT);
	lights_ok &= r == Q2PT_ERROR_INVALID_ARGUMENT;
	for (int i = 0; i < frames; i++) {
		r = q2pt_render_to_memory(context, image, WIDTH * HEIGHT * 4);
		if (r != Q2PT_OK) { printf("q2pt_render_to_memory -> %d with lights and fog\n", r); return 1; }
	}
	/* the host's own light and fog data: q2pt passes it through; with no shader of the host's
	   reading it, setting light data turns the built-in lights off, clearing turns them on */
	{
		const float host_lights[2][8] = { { 1, 2, 3, 4, 5, 6, 7, 8 }, { 9, 10, 11, 12, 13, 14, 15, 16 } };
		r = q2pt_set_light_data(context, host_lights, sizeof(host_lights), 2);
		printf("set host light data -> %d\n", r);
		lights_ok &= r == Q2PT_OK;
		r = q2pt_set_fog_data(context, host_lights, sizeof(host_lights[0]), 1);
		printf("set host fog data -> %d\n", r);
		lights_ok &= r == Q2PT_OK;
		for (int i = 0; i < 4; i++)
			lights_ok &= q2pt_render_to_memory(context, image, WIDTH * HEIGHT * 4) == Q2PT_OK;
		r = q2pt_set_light_data(context, NULL, 0, 0);
		lights_ok &= r == Q2PT_OK;
		r = q2pt_set_fog_data(context, NULL, 0, 0);
		lights_ok &= r == Q2PT_OK;
		r = q2pt_set_light_data(context, NULL, 16, 1);
		printf("light data with no bytes -> %d (expected %d)\n", r, Q2PT_ERROR_INVALID_ARGUMENT);
		lights_ok &= r == Q2PT_ERROR_INVALID_ARGUMENT;
		for (int i = 0; i < frames; i++)
			lights_ok &= q2pt_render_to_memory(context, image, WIDTH * HEIGHT * 4) == Q2PT_OK;
	}
	snprintf(path, sizeof(path), "%s_lights.ppm", argv[2]);
	write_ppm(path, image);
	printf("with lights and fog: mean level %.1f\n", mean_level(image));

	q2pt_destroy(context);
	free(image);

	int ok = errors == 0 && level > 2.0 && material_ok && lights_ok;
	printf("q2pt_worldtest: %s (%d errors logged)\n", ok ? "OK" : "FAIL", errors);
	return ok ? 0 : 1;
}
