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

#ifndef Q2PT_INSTANCES_H
#define Q2PT_INSTANCES_H

#include "shared/shared.h"
#include "q2pt/q2pt.h"

/* Builds one in-memory model per mesh; handles[count] receives the model handles. Returns 0
   or a Q_ERR code (meshes must be valid: q2pt.c checks them). */
int q2pt_instances_build(const q2pt_mesh_t* meshes, uint32_t count,
	const q2pt_material_t* materials, uint32_t num_materials, qhandle_t* handles);

/* Frees the models and zeroes the handles. */
void q2pt_instances_free(qhandle_t* handles, uint32_t count);

#endif
