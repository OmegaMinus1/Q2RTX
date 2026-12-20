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
q2pt_destroy and q2pt_resize.

The path tracer keeps its state in globals, so there is one context at a time. A context
starts the path tracer the way the client does after vid_restart: R_Init with no window.
*/

#include "shared/shared.h"
#include "common/common.h"
#include "client/video.h"
#include "refresh/refresh.h"
#include "q2pt_host.h"

struct q2pt_context_s {
	uint32_t width, height;
};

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

	q2pt_host_set(&info->host);
	q2pt_host_init();
	R_RegisterFunctionsRTX();

	r_config.width = (int)info->width;
	r_config.height = (int)info->height;
	r_config.flags = 0;

	bool ok;
	ref_type_t type = REF_TYPE_NONE;
	ENGINE_CALL(ok, type = R_Init(true));
	if (!ok || type != REF_TYPE_VKPT)
		return Q2PT_ERROR_VULKAN;

	the_context.width = info->width;
	the_context.height = info->height;
	context_in_use = true;
	*out_context = &the_context;
	return Q2PT_OK;
}

void q2pt_destroy(q2pt_context_t* context)
{
	if (!context || context != &the_context || !context_in_use)
		return;

	bool ok;
	ENGINE_CALL(ok, R_Shutdown(true));
	(void)ok;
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
