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

/* The host's own light and fog data, for the host's shader code (q2pt library mode only).

q2pt_set_light_data and q2pt_set_fog_data copy the host's bytes unchanged into two storage
buffers, bound to the path tracer's pipelines (ray generation and its compute passes) as
descriptor set Q2PT_HOST_DATA_DESC_SET_IDX. Each buffer starts with a 16-byte header:

	uint count;      the count passed to q2pt_set_*_data
	uint size;       the number of bytes after the header
	uint reserved[2];

followed by the host's bytes. q2pt does not read them. While light data is set, q2pt passes
no built-in moving lights (q2pt_set_lights); while fog data is set, it passes no built-in fog
volumes (q2pt_set_fog). The game never binds this set.

In a shader, declare the host's own element type, then:

	#define Q2PT_HOST_LIGHT_TYPE MyLight
	#define Q2PT_HOST_FOG_TYPE MyFogVolume
	#include "q2pt_host_data.h"

which gives q2pt_host_lights.count / .lights[i] and q2pt_host_fog.count / .volumes[i]. Element
types use std430 layout rules, so the host's C structs must match them. */

#ifndef Q2PT_HOST_DATA_H
#define Q2PT_HOST_DATA_H

#define Q2PT_HOST_DATA_DESC_SET_IDX 4
#define Q2PT_HOST_LIGHT_DATA_BINDING_IDX 0
#define Q2PT_HOST_FOG_DATA_BINDING_IDX 1
#define Q2PT_HOST_DATA_HEADER_SIZE 16

#ifdef VKPT_SHADER

#ifdef Q2PT_HOST_LIGHT_TYPE
layout(set = Q2PT_HOST_DATA_DESC_SET_IDX, binding = Q2PT_HOST_LIGHT_DATA_BINDING_IDX, std430)
readonly buffer Q2ptHostLights {
	uint count;
	uint size;
	uint reserved[2];
	Q2PT_HOST_LIGHT_TYPE lights[];
} q2pt_host_lights;
#endif

#ifdef Q2PT_HOST_FOG_TYPE
layout(set = Q2PT_HOST_DATA_DESC_SET_IDX, binding = Q2PT_HOST_FOG_DATA_BINDING_IDX, std430)
readonly buffer Q2ptHostFog {
	uint count;
	uint size;
	uint reserved[2];
	Q2PT_HOST_FOG_TYPE volumes[];
} q2pt_host_fog;
#endif

#endif /* VKPT_SHADER */

#endif
