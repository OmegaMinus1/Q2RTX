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

#ifndef Q2PT_WORLD_H
#define Q2PT_WORLD_H

#include <stdbool.h>
#include "q2pt/q2pt.h"

struct bsp_s;

/* Whether the meshes refer only to existing vertices and materials, with finite transforms
   and at least one triangle in all. */
bool q2pt_meshes_valid(const q2pt_material_t* materials, uint32_t num_materials,
	const q2pt_mesh_t* meshes, uint32_t num_meshes);

/* Builds an in-memory BSP from the meshes (see world.c); NULL if the input is invalid. */
struct bsp_s* q2pt_world_build(const q2pt_material_t* materials, uint32_t num_materials,
	const q2pt_mesh_t* meshes, uint32_t num_meshes);

/* After bsp_mesh_register_textures has found the materials. */
void q2pt_world_set_uvs(struct bsp_s* bsp, const q2pt_mesh_t* meshes, uint32_t num_meshes);

/* main.c, library mode */
void vkpt_library_load_world(struct bsp_s* bsp);
void vkpt_library_release_world(void);

#endif
