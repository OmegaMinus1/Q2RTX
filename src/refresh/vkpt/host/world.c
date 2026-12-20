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
Library mode: turns the host's triangle meshes into the smallest bsp_t that Q2RTX's world
code accepts, so the game's own mesh, material, light and acceleration structure code builds
the world unchanged.

- One leaf, which is also the whole tree (its plane is NULL), in cluster 0.
- One cluster that sees itself: every emissive triangle goes into the one light list.
- One face per triangle, each with its own texinfo, because Q2RTX maps textures with a
  planar projection per texinfo; any per-vertex UVs on a triangle can be written that way.
- Model 0 (the world) only; it owns no faces, as in a real BSP.
- No lightmaps, no tangent bases (Q2RTX computes them), no entities.
*/

#include "../vkpt.h"
#include "../material.h"
#include "common/bsp.h"
#include "common/math.h"
#include "system/hunk.h"
#include "q2pt_world.h"

#include <float.h>

#define WORLD_NAME "q2pt_world"

static void transform_point(const float m[12], const float p[3], vec3_t out)
{
	for (int i = 0; i < 3; i++)
		out[i] = m[i * 4 + 0] * p[0] + m[i * 4 + 1] * p[1] + m[i * 4 + 2] * p[2] + m[i * 4 + 3];
}

static bool is_zero_transform(const float m[12])
{
	for (int i = 0; i < 12; i++)
		if (m[i] != 0.f)
			return false;
	return true;
}

static const float identity[12] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0 };

bool q2pt_meshes_valid(const q2pt_material_t* materials, uint32_t num_materials,
	const q2pt_mesh_t* meshes, uint32_t num_meshes)
{
	uint32_t num_triangles = 0;
	for (uint32_t m = 0; m < num_meshes; m++) {
		const q2pt_mesh_t* mesh = &meshes[m];
		if (!mesh->vertices || !mesh->indices || !mesh->material_indices)
			return false;
		for (uint32_t t = 0; t < mesh->triangle_count; t++) {
			if (mesh->material_indices[t] >= num_materials)
				return false;
			for (int k = 0; k < 3; k++)
				if (mesh->indices[t * 3 + k] >= mesh->vertex_count)
					return false;
		}
		for (int k = 0; k < 12; k++)
			if (!isfinite(mesh->transform[k]))
				return false;
		num_triangles += mesh->triangle_count;
	}
	for (uint32_t i = 0; i < num_materials; i++)
		if (!materials[i].name || strlen(materials[i].name) >= MAX_TEXNAME)
			return false;
	return num_triangles > 0;
}

bsp_t* q2pt_world_build(const q2pt_material_t* materials, uint32_t num_materials,
	const q2pt_mesh_t* meshes, uint32_t num_meshes)
{
	if (!q2pt_meshes_valid(materials, num_materials, meshes, num_meshes))
		return NULL;
	uint32_t num_triangles = 0;
	for (uint32_t m = 0; m < num_meshes; m++)
		num_triangles += meshes[m].triangle_count;

	bsp_t* bsp = Z_Mallocz(sizeof(*bsp) + sizeof(WORLD_NAME));
	memcpy(bsp->name, WORLD_NAME, sizeof(WORLD_NAME));
	bsp->refcount = 1;
	List_Init(&bsp->entry);

	const size_t n = num_triangles;
	const size_t hunk_size =
		n * (sizeof(mtexinfo_t) + 3 * sizeof(mvertex_t) + 3 * sizeof(medge_t) + 3 * sizeof(msurfedge_t)
		   + sizeof(mface_t) + sizeof(cplane_t) + sizeof(mface_t*))
		+ sizeof(mleaf_t) + sizeof(mmodel_t) + sizeof(dvis_t) + 2 * sizeof(uint32_t) + 64
		+ 16 * 64; /* each allocation is rounded up */
	Hunk_Begin(&bsp->hunk, hunk_size);

	bsp->numtexinfo = (int)n;
	bsp->texinfo = Hunk_Alloc(&bsp->hunk, n * sizeof(mtexinfo_t));
	bsp->numvertices = (int)(3 * n);
	bsp->vertices = Hunk_Alloc(&bsp->hunk, 3 * n * sizeof(mvertex_t));
	bsp->numedges = (int)(3 * n);
	bsp->edges = Hunk_Alloc(&bsp->hunk, 3 * n * sizeof(medge_t));
	bsp->numsurfedges = (int)(3 * n);
	bsp->surfedges = Hunk_Alloc(&bsp->hunk, 3 * n * sizeof(msurfedge_t));
	bsp->numfaces = (int)n;
	bsp->faces = Hunk_Alloc(&bsp->hunk, n * sizeof(mface_t));
	bsp->numplanes = (int)n;
	bsp->planes = Hunk_Alloc(&bsp->hunk, n * sizeof(cplane_t));
	bsp->numleaffaces = (int)n;
	bsp->leaffaces = Hunk_Alloc(&bsp->hunk, n * sizeof(mface_t*));
	bsp->numleafs = 1;
	bsp->leafs = Hunk_Alloc(&bsp->hunk, sizeof(mleaf_t));
	bsp->nummodels = 1;
	bsp->models = Hunk_Alloc(&bsp->hunk, sizeof(mmodel_t));
	bsp->numvisibility = (int)(sizeof(dvis_t) + 2 * sizeof(uint32_t));
	bsp->vis = Hunk_Alloc(&bsp->hunk, (size_t)bsp->numvisibility);
	bsp->pvs_matrix = Hunk_Alloc(&bsp->hunk, 1);
	bsp->entitystring = Hunk_Alloc(&bsp->hunk, 1);
	Hunk_End(&bsp->hunk);

	vec3_t mins = { FLT_MAX, FLT_MAX, FLT_MAX }, maxs = { -FLT_MAX, -FLT_MAX, -FLT_MAX };

	size_t f = 0;
	for (uint32_t m = 0; m < num_meshes; m++) {
		const q2pt_mesh_t* mesh = &meshes[m];
		const float* xf = is_zero_transform(mesh->transform) ? identity : mesh->transform;

		for (uint32_t t = 0; t < mesh->triangle_count; t++, f++) {
			const q2pt_material_t* mat = &materials[mesh->material_indices[t]];
			mtexinfo_t* ti = &bsp->texinfo[f];
			Q_strlcpy(ti->name, mat->name, sizeof(ti->name));
			Q_strlcpy(ti->c.name, mat->name, sizeof(ti->c.name));
			ti->c.flags = (int)mat->surface_flags;
			ti->c.value = mat->light_value;
			ti->radiance = mat->light_value;
			ti->numframes = 1;
			ti->next = ti;

			/* Q2RTX expects faces wound clockwise seen from the front; the API takes
			   counter-clockwise triangles, so the order is reversed here. */
			static const int order[3] = { 0, 2, 1 };
			vec3_t p[3];
			for (int k = 0; k < 3; k++) {
				const q2pt_vertex_t* v = &mesh->vertices[mesh->indices[t * 3 + k]];
				transform_point(xf, v->position, p[k]);
				AddPointToBounds(p[k], mins, maxs);
			}
			for (int k = 0; k < 3; k++) {
				mvertex_t* vert = &bsp->vertices[f * 3 + k];
				VectorCopy(p[order[k]], vert->point);
				medge_t* edge = &bsp->edges[f * 3 + k];
				edge->v[0] = vert;
				edge->v[1] = &bsp->vertices[f * 3 + (k + 1) % 3];
				bsp->surfedges[f * 3 + k].edge = edge;
				bsp->surfedges[f * 3 + k].vert = 0;
			}

			cplane_t* plane = &bsp->planes[f];
			vec3_t e1, e2;
			VectorSubtract(p[1], p[0], e1);
			VectorSubtract(p[2], p[0], e2);
			CrossProduct(e1, e2, plane->normal);
			VectorNormalize(plane->normal);
			plane->dist = DotProduct(plane->normal, p[0]);
			SetPlaneType(plane);
			SetPlaneSignbits(plane);

			mface_t* face = &bsp->faces[f];
			face->firstsurfedge = &bsp->surfedges[f * 3];
			face->numsurfedges = 3;
			face->plane = plane;
			face->texinfo = ti;
			face->styles[0] = 0;
			for (int k = 1; k < MAX_LIGHTMAPS; k++)
				face->styles[k] = 255;
			face->numstyles = 1;
			bsp->leaffaces[f] = face;
		}
	}

	mleaf_t* leaf = &bsp->leafs[0];
	leaf->plane = NULL;
	VectorCopy(mins, leaf->mins);
	VectorCopy(maxs, leaf->maxs);
	leaf->contents = 0;
	leaf->cluster = 0;
	leaf->firstleafface = bsp->leaffaces;
	leaf->numleaffaces = (int)n;
	bsp->nodes = (mnode_t*)leaf; /* the tree is just this leaf */
	bsp->numnodes = 0;

	mmodel_t* world = &bsp->models[0];
	VectorCopy(mins, world->mins);
	VectorCopy(maxs, world->maxs);
	world->headnode = (mnode_t*)leaf;
	world->radius = RadiusFromBounds(mins, maxs);

	bsp->vis->numclusters = 1;
	bsp->visrowsize = 1;
	bsp->pvs_matrix[0] = 1;
	bsp->pvs2_matrix = Z_Malloc(1);
	bsp->pvs2_matrix[0] = 1;
	bsp->pvs_patched = true; /* nothing to patch, and nothing is saved */

	return bsp;
}

/* Writes each triangle's UVs into its texinfo as Q2RTX's planar mapping:
   uv = (dot(p, axis) + offset) / texture size. Needs the materials found, for the size. */
void q2pt_world_set_uvs(bsp_t* bsp, const q2pt_mesh_t* meshes, uint32_t num_meshes)
{
	size_t f = 0;
	for (uint32_t m = 0; m < num_meshes; m++) {
		const q2pt_mesh_t* mesh = &meshes[m];
		for (uint32_t t = 0; t < mesh->triangle_count; t++, f++) {
			mtexinfo_t* ti = &bsp->texinfo[f];
			float size[2] = { 1.f, 1.f };
			if (ti->material && ti->material->original_width && ti->material->original_height) {
				size[0] = ti->material->original_width;
				size[1] = ti->material->original_height;
			}

			/* the face's own (reversed) vertices, already in world space */
			const mface_t* face = &bsp->faces[f];
			const float* p0 = face->firstsurfedge[0].edge->v[0]->point;
			const float* p1 = face->firstsurfedge[1].edge->v[0]->point;
			const float* p2 = face->firstsurfedge[2].edge->v[0]->point;
			const q2pt_vertex_t* v0 = &mesh->vertices[mesh->indices[t * 3 + 0]];
			const q2pt_vertex_t* v1 = &mesh->vertices[mesh->indices[t * 3 + 2]];
			const q2pt_vertex_t* v2 = &mesh->vertices[mesh->indices[t * 3 + 1]];

			vec3_t e1, e2;
			VectorSubtract(p1, p0, e1);
			VectorSubtract(p2, p0, e2);
			float g11 = DotProduct(e1, e1), g12 = DotProduct(e1, e2), g22 = DotProduct(e2, e2);
			float det = g11 * g22 - g12 * g12;

			for (int c = 0; c < 2; c++) {
				float d1 = v1->uv[c] - v0->uv[c];
				float d2 = v2->uv[c] - v0->uv[c];
				vec3_t axis = { 0, 0, 0 };
				if (fabsf(det) > 1e-12f) {
					float a = (d1 * g22 - d2 * g12) / det;
					float b = (d2 * g11 - d1 * g12) / det;
					for (int k = 0; k < 3; k++)
						axis[k] = a * e1[k] + b * e2[k];
				}
				for (int k = 0; k < 3; k++)
					ti->axis[c][k] = axis[k] * size[c];
				ti->offset[c] = (v0->uv[c] - DotProduct(axis, p0)) * size[c];
			}
		}
	}
}
