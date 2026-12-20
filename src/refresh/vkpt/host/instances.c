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

/* q2pt_set_instances: each host mesh becomes an in-memory model, one model mesh per
   material, with the host's transform baked into the positions so any 3x4 matrix works.
   Q2RTX uploads new models at the start of the next frame and builds their acceleration
   structures as it does for the game's static models. */

#include "shared/shared.h"
#include "common/common.h"
#include "system/hunk.h"
#include "refresh/models.h"
#include "../vkpt.h"
#include "../material.h"
#include "q2pt/q2pt.h"
#include "q2pt_instances.h"

void MOD_LibraryFinishModel(model_t* model);

static qhandle_t alloc_model(void)
{
	for (int i = 0; i < MAX_MODELS; i++) {
		if (i == r_numModels)
			r_numModels++;
		if (!r_models[i].type)
			return i + 1;
	}
	return 0;
}

void q2pt_instances_free(qhandle_t* handles, uint32_t count)
{
	for (uint32_t i = 0; i < count; i++) {
		model_t* model = handles[i] ? &r_models[handles[i] - 1] : NULL;
		if (model && model->type) {
			Hunk_Free(&model->hunk);
			memset(model, 0, sizeof(*model));
		}
		handles[i] = 0;
	}
}

static void transform_point(const float m[12], const float p[3], float out[3])
{
	for (int r = 0; r < 3; r++)
		out[r] = m[r * 4 + 0] * p[0] + m[r * 4 + 1] * p[1] + m[r * 4 + 2] * p[2] + m[r * 4 + 3];
}

static void transform_normal(const float m[12], const float n[3], float out[3])
{
	/* the inverse transpose of the 3x3 part, up to scale: rows of the cofactor matrix */
	const float a[3] = { m[0], m[1], m[2] }, b[3] = { m[4], m[5], m[6] }, c[3] = { m[8], m[9], m[10] };
	vec3_t c0, c1, c2;
	CrossProduct(b, c, c0);
	CrossProduct(c, a, c1);
	CrossProduct(a, b, c2);
	for (int i = 0; i < 3; i++)
		out[i] = c0[i] * n[0] + c1[i] * n[1] + c2[i] * n[2];
	if (DotProduct(a, c0) < 0.f)   /* mirrored: keep normals outward */
		VectorNegate(out, out);
	VectorNormalize(out);
}

static pbr_material_t* find_material(const q2pt_material_t* m)
{
	/* a name with an extension is a full path (a model skin); otherwise a wall texture */
	const char* dot = strrchr(m->name, '.');
	const char* slash = strrchr(m->name, '/');
	if (dot && (!slash || dot > slash))
		return MAT_Find(m->name, IT_SKIN, IF_NONE);
	char path[MAX_QPATH];
	if (Q_concat(path, sizeof(path), "textures/", m->name, ".wal") >= sizeof(path))
		return NULL;
	return MAT_Find(path, IT_WALL, IF_NONE);
}

int q2pt_instances_build(const q2pt_mesh_t* meshes, uint32_t count,
	const q2pt_material_t* materials, uint32_t num_materials, qhandle_t* handles)
{
	static const float identity[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };

	for (uint32_t i = 0; i < count; i++)
		handles[i] = 0;

	for (uint32_t n = 0; n < count; n++) {
		const q2pt_mesh_t* src = &meshes[n];
		const float* xf = src->transform;
		bool all_zero = true;
		for (int k = 0; k < 12; k++)
			all_zero &= xf[k] == 0.f;
		if (all_zero)
			xf = identity;

		/* materials used, in order of first use */
		uint32_t* used = Z_Malloc(sizeof(uint32_t) * (src->triangle_count + 1));
		int num_used = 0;
		for (uint32_t t = 0; t < src->triangle_count; t++) {
			uint32_t m = src->material_indices[t];
			int k = 0;
			while (k < num_used && used[k] != m)
				k++;
			if (k == num_used)
				used[num_used++] = m;
		}

		qhandle_t handle = alloc_model();
		if (!handle) {
			Z_Free(used);
			q2pt_instances_free(handles, n);
			return Q_ERR_OUT_OF_SLOTS;
		}
		model_t* model = &r_models[handle - 1];
		memset(model, 0, sizeof(*model));
		Q_snprintf(model->name, sizeof(model->name), "*q2pt_instance_%u", n);
		model->registration_sequence = registration_sequence;
		model->model_class = MCLASS_REGULAR;

		int ret = 0;
		int32_t* remap = Z_Malloc(sizeof(int32_t) * (src->vertex_count + 1));
		vec3_t mins, maxs;
		ClearBounds(mins, maxs);

		Hunk_Begin(&model->hunk, 64u << 20);
		model->type = MOD_ALIAS;
		model->nummeshes = num_used;
		model->numframes = 1;
		CHECK(model->meshes = MOD_Malloc(sizeof(model->meshes[0]) * num_used));
		CHECK(model->frames = MOD_Malloc(sizeof(model->frames[0])));

		for (int g = 0; g < num_used; g++) {
			maliasmesh_t* dst = &model->meshes[g];
			memset(dst, 0, sizeof(*dst));

			int numtris = 0, numverts = 0;
			for (uint32_t v = 0; v < src->vertex_count; v++)
				remap[v] = -1;
			for (uint32_t t = 0; t < src->triangle_count; t++) {
				if (src->material_indices[t] != used[g])
					continue;
				numtris++;
				for (int c = 0; c < 3; c++) {
					uint32_t v = src->indices[t * 3 + c];
					if (remap[v] < 0)
						remap[v] = numverts++;
				}
			}

			dst->numtris = numtris;
			dst->numindices = numtris * 3;
			dst->numverts = numverts;
			dst->numskins = 1;
			CHECK(dst->positions = MOD_Malloc(numverts * sizeof(dst->positions[0])));
			CHECK(dst->normals = MOD_Malloc(numverts * sizeof(dst->normals[0])));
			CHECK(dst->tex_coords = MOD_Malloc(numverts * sizeof(dst->tex_coords[0])));
			CHECK(dst->indices = MOD_Malloc(dst->numindices * sizeof(dst->indices[0])));
			CHECK(dst->materials = MOD_Malloc(sizeof(dst->materials[0])));

			for (uint32_t v = 0; v < src->vertex_count; v++) {
				if (remap[v] < 0)
					continue;
				const q2pt_vertex_t* sv = &src->vertices[v];
				transform_point(xf, sv->position, dst->positions[remap[v]]);
				AddPointToBounds(dst->positions[remap[v]], mins, maxs);
				dst->tex_coords[remap[v]][0] = sv->uv[0];
				dst->tex_coords[remap[v]][1] = sv->uv[1];
				if (VectorLength(sv->normal) > 0.f)
					transform_normal(xf, sv->normal, dst->normals[remap[v]]);
				else
					VectorClear(dst->normals[remap[v]]);
			}

			int i = 0;
			for (uint32_t t = 0; t < src->triangle_count; t++) {
				if (src->material_indices[t] != used[g])
					continue;
				for (int c = 0; c < 3; c++)
					dst->indices[i++] = remap[src->indices[t * 3 + c]];

				/* vertices with no normal get the flat normal of their triangle */
				int* tri = &dst->indices[i - 3];
				vec3_t e1, e2, flat;
				VectorSubtract(dst->positions[tri[1]], dst->positions[tri[0]], e1);
				VectorSubtract(dst->positions[tri[2]], dst->positions[tri[0]], e2);
				CrossProduct(e1, e2, flat);
				VectorNormalize(flat);
				for (int c = 0; c < 3; c++)
					if (VectorLength(dst->normals[tri[c]]) == 0.f)
						VectorCopy(flat, dst->normals[tri[c]]);
			}

			dst->materials[0] = used[g] < num_materials ? find_material(&materials[used[g]]) : NULL;
			if (!dst->materials[0]) {
				ret = Q_ERR(EINVAL);
				goto fail;
			}
		}

		maliasframe_t* frame = &model->frames[0];
		VectorSet(frame->scale, 1, 1, 1);
		VectorClear(frame->translate);
		VectorCopy(mins, frame->bounds[0]);
		VectorCopy(maxs, frame->bounds[1]);
		frame->radius = RadiusFromBounds(mins, maxs);

		MOD_LibraryFinishModel(model);
		Hunk_End(&model->hunk);
		Z_Free(remap);
		Z_Free(used);
		handles[n] = handle;
		continue;

	fail:
		Hunk_Free(&model->hunk);
		memset(model, 0, sizeof(*model));
		Z_Free(remap);
		Z_Free(used);
		q2pt_instances_free(handles, n);
		return ret;
	}
	return 0;
}
