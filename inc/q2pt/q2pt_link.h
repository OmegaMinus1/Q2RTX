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
q2pt link: the wire format between an editor (TrenchBroom) and q2pt_viewer, a window that
path traces what the editor sends it over a localhost TCP connection. Header only, C99 and
C++: the editor encodes with it, the viewer decodes with it.

Every message is a 12-byte header, then the payload:

	uint32 magic   Q2PT_LINK_MAGIC
	uint32 type    q2pt_link_type_t
	uint32 size    payload bytes, a multiple of 4

All values are little-endian; every field is 4-byte aligned (strings are a uint32 length,
then the bytes, padded with zeros to 4). The payloads follow the q2pt API calls of the same
names (q2pt.h); the viewer answers each message with Q2PT_LINK_RESULT { uint32 type,
int32 q2pt_result_t }.

	MATERIALS           uint32 count, then per material: uint32 surface_flags,
	                    int32 light_value, string name
	WORLD, INSTANCES    uint32 mesh_count, then per mesh: uint32 vertex_count,
	                    uint32 triangle_count, float transform[12],
	                    q2pt_vertex_t vertices[vertex_count] (8 floats each),
	                    uint32 indices[3 * triangle_count],
	                    uint32 material_indices[triangle_count]
	CAMERA              float origin[3], forward[3], right[3], up[3], fov_x, fov_y, z_near
	LIGHTS              uint32 count, then per light: uint32 kind, float origin[3], radius,
	                    color[3], spot_direction[3], spot_cos_total_width,
	                    spot_cos_falloff_start, max_distance, umbra_angle, penumbra_angle
	FOG                 uint32 count, then per volume: float mins[3], maxs[3], color[3],
	                    half_extinction_distance, int32 softface
	LIGHT_DATA,         uint32 count, uint32 size, then size bytes (padded to 4): passed to
	FOG_DATA            q2pt_set_light_data / q2pt_set_fog_data unchanged
	MATERIAL_ATTRIBUTE  string name, string key, string value
	RESET_ACCUMULATION  no payload
	OPTION              string name, float value (q2pt_set_option)
*/

#ifndef Q2PT_LINK_H
#define Q2PT_LINK_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "q2pt.h"

#ifdef __cplusplus
extern "C" {
#endif

#define Q2PT_LINK_MAGIC 0x4c503251u   /* "Q2PL" */
#define Q2PT_LINK_DEFAULT_PORT 27999
#define Q2PT_LINK_HEADER_SIZE 12
#define Q2PT_LINK_MAX_PAYLOAD (512u * 1024u * 1024u)

typedef enum
{
	Q2PT_LINK_MATERIALS = 1,
	Q2PT_LINK_WORLD = 2,
	Q2PT_LINK_INSTANCES = 3,
	Q2PT_LINK_CAMERA = 4,
	Q2PT_LINK_LIGHTS = 5,
	Q2PT_LINK_FOG = 6,
	Q2PT_LINK_LIGHT_DATA = 7,
	Q2PT_LINK_FOG_DATA = 8,
	Q2PT_LINK_MATERIAL_ATTRIBUTE = 9,
	Q2PT_LINK_RESET_ACCUMULATION = 10,
	Q2PT_LINK_OPTION = 11,
	Q2PT_LINK_RESULT = 100,
} q2pt_link_type_t;

/* ---- Writing ---- */

typedef struct
{
	uint8_t* data;
	size_t size, capacity;
	bool failed;                      /* out of memory: the message is unusable */
} q2pt_link_writer_t;

static inline void q2pt_link_put(q2pt_link_writer_t* w, const void* bytes, size_t n)
{
	if (w->failed)
		return;
	if (w->size + n > w->capacity) {
		size_t cap = w->capacity ? w->capacity : 256;
		while (cap < w->size + n)
			cap *= 2;
		uint8_t* grown = (uint8_t*)realloc(w->data, cap);
		if (!grown) {
			w->failed = true;
			return;
		}
		w->data = grown;
		w->capacity = cap;
	}
	if (n)
		memcpy(w->data + w->size, bytes, n);
	w->size += n;
}

static inline void q2pt_link_put_u32(q2pt_link_writer_t* w, uint32_t v) { q2pt_link_put(w, &v, 4); }
static inline void q2pt_link_put_i32(q2pt_link_writer_t* w, int32_t v) { q2pt_link_put(w, &v, 4); }
static inline void q2pt_link_put_f32(q2pt_link_writer_t* w, float v) { q2pt_link_put(w, &v, 4); }
static inline void q2pt_link_put_floats(q2pt_link_writer_t* w, const float* v, size_t n) { q2pt_link_put(w, v, n * 4); }

static inline void q2pt_link_put_padded(q2pt_link_writer_t* w, const void* bytes, size_t n)
{
	static const uint8_t zeros[4] = { 0, 0, 0, 0 };
	q2pt_link_put(w, bytes, n);
	q2pt_link_put(w, zeros, (4 - n % 4) % 4);
}

static inline void q2pt_link_put_string(q2pt_link_writer_t* w, const char* s)
{
	size_t n = s ? strlen(s) : 0;
	q2pt_link_put_u32(w, (uint32_t)n);
	q2pt_link_put_padded(w, s, n);
}

/* Starts a message; q2pt_link_end fills in its size. */
static inline void q2pt_link_begin(q2pt_link_writer_t* w, q2pt_link_type_t type)
{
	w->size = 0;
	w->failed = false;
	q2pt_link_put_u32(w, Q2PT_LINK_MAGIC);
	q2pt_link_put_u32(w, (uint32_t)type);
	q2pt_link_put_u32(w, 0);
}

static inline bool q2pt_link_end(q2pt_link_writer_t* w)
{
	if (w->failed || w->size < Q2PT_LINK_HEADER_SIZE || w->size - Q2PT_LINK_HEADER_SIZE > Q2PT_LINK_MAX_PAYLOAD)
		return false;
	uint32_t payload = (uint32_t)(w->size - Q2PT_LINK_HEADER_SIZE);
	memcpy(w->data + 8, &payload, 4);
	return true;
}

static inline void q2pt_link_writer_free(q2pt_link_writer_t* w)
{
	free(w->data);
	memset(w, 0, sizeof(*w));
}

static inline bool q2pt_link_write_materials(q2pt_link_writer_t* w, const q2pt_material_t* m, uint32_t count)
{
	q2pt_link_begin(w, Q2PT_LINK_MATERIALS);
	q2pt_link_put_u32(w, count);
	for (uint32_t i = 0; i < count; i++) {
		q2pt_link_put_u32(w, m[i].surface_flags);
		q2pt_link_put_i32(w, m[i].light_value);
		q2pt_link_put_string(w, m[i].name);
	}
	return q2pt_link_end(w);
}

static inline bool q2pt_link_write_meshes(q2pt_link_writer_t* w, q2pt_link_type_t type, const q2pt_mesh_t* meshes, uint32_t count)
{
	q2pt_link_begin(w, type);
	q2pt_link_put_u32(w, count);
	for (uint32_t i = 0; i < count; i++) {
		const q2pt_mesh_t* m = &meshes[i];
		q2pt_link_put_u32(w, m->vertex_count);
		q2pt_link_put_u32(w, m->triangle_count);
		q2pt_link_put_floats(w, m->transform, 12);
		for (uint32_t v = 0; v < m->vertex_count; v++) {
			q2pt_link_put_floats(w, m->vertices[v].position, 3);
			q2pt_link_put_floats(w, m->vertices[v].normal, 3);
			q2pt_link_put_floats(w, m->vertices[v].uv, 2);
		}
		q2pt_link_put(w, m->indices, (size_t)m->triangle_count * 12);
		q2pt_link_put(w, m->material_indices, (size_t)m->triangle_count * 4);
	}
	return q2pt_link_end(w);
}

static inline bool q2pt_link_write_camera(q2pt_link_writer_t* w, const q2pt_camera_t* c)
{
	q2pt_link_begin(w, Q2PT_LINK_CAMERA);
	q2pt_link_put_floats(w, c->origin, 3);
	q2pt_link_put_floats(w, c->forward, 3);
	q2pt_link_put_floats(w, c->right, 3);
	q2pt_link_put_floats(w, c->up, 3);
	q2pt_link_put_f32(w, c->fov_x);
	q2pt_link_put_f32(w, c->fov_y);
	q2pt_link_put_f32(w, c->z_near);
	return q2pt_link_end(w);
}

static inline bool q2pt_link_write_lights(q2pt_link_writer_t* w, const q2pt_light_t* l, uint32_t count)
{
	q2pt_link_begin(w, Q2PT_LINK_LIGHTS);
	q2pt_link_put_u32(w, count);
	for (uint32_t i = 0; i < count; i++) {
		q2pt_link_put_u32(w, (uint32_t)l[i].kind);
		q2pt_link_put_floats(w, l[i].origin, 3);
		q2pt_link_put_f32(w, l[i].radius);
		q2pt_link_put_floats(w, l[i].color, 3);
		q2pt_link_put_floats(w, l[i].spot_direction, 3);
		q2pt_link_put_f32(w, l[i].spot_cos_total_width);
		q2pt_link_put_f32(w, l[i].spot_cos_falloff_start);
		q2pt_link_put_f32(w, l[i].max_distance);
		q2pt_link_put_f32(w, l[i].umbra_angle);
		q2pt_link_put_f32(w, l[i].penumbra_angle);
	}
	return q2pt_link_end(w);
}

static inline bool q2pt_link_write_fog(q2pt_link_writer_t* w, const q2pt_fog_volume_t* f, uint32_t count)
{
	q2pt_link_begin(w, Q2PT_LINK_FOG);
	q2pt_link_put_u32(w, count);
	for (uint32_t i = 0; i < count; i++) {
		q2pt_link_put_floats(w, f[i].mins, 3);
		q2pt_link_put_floats(w, f[i].maxs, 3);
		q2pt_link_put_floats(w, f[i].color, 3);
		q2pt_link_put_f32(w, f[i].half_extinction_distance);
		q2pt_link_put_i32(w, f[i].softface);
	}
	return q2pt_link_end(w);
}

static inline bool q2pt_link_write_data(q2pt_link_writer_t* w, q2pt_link_type_t type, const void* data, uint32_t size, uint32_t count)
{
	q2pt_link_begin(w, type);
	q2pt_link_put_u32(w, count);
	q2pt_link_put_u32(w, size);
	q2pt_link_put_padded(w, data, size);
	return q2pt_link_end(w);
}

static inline bool q2pt_link_write_material_attribute(q2pt_link_writer_t* w, const char* name, const char* key, const char* value)
{
	q2pt_link_begin(w, Q2PT_LINK_MATERIAL_ATTRIBUTE);
	q2pt_link_put_string(w, name);
	q2pt_link_put_string(w, key);
	q2pt_link_put_string(w, value);
	return q2pt_link_end(w);
}

static inline bool q2pt_link_write_reset(q2pt_link_writer_t* w)
{
	q2pt_link_begin(w, Q2PT_LINK_RESET_ACCUMULATION);
	return q2pt_link_end(w);
}

static inline bool q2pt_link_write_option(q2pt_link_writer_t* w, const char* name, float value)
{
	q2pt_link_begin(w, Q2PT_LINK_OPTION);
	q2pt_link_put_string(w, name);
	q2pt_link_put_f32(w, value);
	return q2pt_link_end(w);
}

static inline bool q2pt_link_write_result(q2pt_link_writer_t* w, uint32_t type, int32_t result)
{
	q2pt_link_begin(w, Q2PT_LINK_RESULT);
	q2pt_link_put_u32(w, type);
	q2pt_link_put_i32(w, result);
	return q2pt_link_end(w);
}

/* ---- Reading ---- */

/* Reads the header in the first 12 bytes; false if it is not a link message. */
static inline bool q2pt_link_read_header(const uint8_t* bytes, uint32_t* type, uint32_t* payload_size)
{
	uint32_t magic;
	memcpy(&magic, bytes, 4);
	memcpy(type, bytes + 4, 4);
	memcpy(payload_size, bytes + 8, 4);
	return magic == Q2PT_LINK_MAGIC && *payload_size % 4 == 0 && *payload_size <= Q2PT_LINK_MAX_PAYLOAD;
}

/* A payload being read: the payload must stay in memory, 4-byte aligned, while the decoded
   structures that point into it are used. */
typedef struct
{
	const uint8_t* data;
	size_t size, pos;
	bool failed;
} q2pt_link_reader_t;

static inline const void* q2pt_link_take(q2pt_link_reader_t* r, size_t n)
{
	if (r->failed || n > r->size - r->pos) {
		r->failed = true;
		return NULL;
	}
	const void* p = r->data + r->pos;
	r->pos += n;
	return p;
}

static inline uint32_t q2pt_link_take_u32(q2pt_link_reader_t* r)
{
	uint32_t v = 0;
	const void* p = q2pt_link_take(r, 4);
	if (p)
		memcpy(&v, p, 4);
	return v;
}

static inline float q2pt_link_take_f32(q2pt_link_reader_t* r)
{
	float v = 0.f;
	const void* p = q2pt_link_take(r, 4);
	if (p)
		memcpy(&v, p, 4);
	return v;
}

static inline void q2pt_link_take_floats(q2pt_link_reader_t* r, float* out, size_t n)
{
	for (size_t i = 0; i < n; i++)
		out[i] = q2pt_link_take_f32(r);
}

/* A string as a pointer into the payload; *len receives its length (not 0-terminated). */
static inline const char* q2pt_link_take_string(q2pt_link_reader_t* r, uint32_t* len)
{
	*len = q2pt_link_take_u32(r);
	if (*len > r->size)
		r->failed = true;
	const char* s = (const char*)q2pt_link_take(r, *len);
	q2pt_link_take(r, (4 - *len % 4) % 4);
	return s;
}

/* Meshes: fills meshes[count] (malloc'd, free with free()) whose arrays point into the payload. */
static inline bool q2pt_link_read_meshes(q2pt_link_reader_t* r, q2pt_mesh_t** meshes, uint32_t* count)
{
	*meshes = NULL;
	*count = q2pt_link_take_u32(r);
	if (r->failed || *count > r->size / 56)
		return false;
	*meshes = (q2pt_mesh_t*)calloc(*count ? *count : 1, sizeof(q2pt_mesh_t));
	if (!*meshes)
		return false;
	for (uint32_t i = 0; i < *count; i++) {
		q2pt_mesh_t* m = &(*meshes)[i];
		m->vertex_count = q2pt_link_take_u32(r);
		m->triangle_count = q2pt_link_take_u32(r);
		q2pt_link_take_floats(r, m->transform, 12);
		if (r->failed || m->vertex_count > r->size / 32 || m->triangle_count > r->size / 16)
			break;
		m->vertices = (const q2pt_vertex_t*)q2pt_link_take(r, (size_t)m->vertex_count * 32);
		m->indices = (const uint32_t*)q2pt_link_take(r, (size_t)m->triangle_count * 12);
		m->material_indices = (const uint32_t*)q2pt_link_take(r, (size_t)m->triangle_count * 4);
	}
	if (r->failed) {
		free(*meshes);
		*meshes = NULL;
		return false;
	}
	return true;
}

#ifdef __cplusplus
}
#endif

#endif
