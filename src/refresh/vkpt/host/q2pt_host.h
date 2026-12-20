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

#ifndef Q2PT_HOST_INTERNAL_H
#define Q2PT_HOST_INTERNAL_H

#include "q2pt/q2pt.h"

#include <setjmp.h>

/* While set, Com_Error jumps here after logging instead of aborting, so an API call can
   return an error. The engine's state after such an error is not cleaned up. */
extern jmp_buf* q2pt_host_error_jump;

/* Library mode only (see host.c). Without q2pt_host_set, files are read from the current
   directory and messages go to stdout and stderr. */
void q2pt_host_set(const q2pt_host_t* host);

/* The .mat files FS_ListFiles("materials", ".mat") returns, e.g. "materials/baseq2.mat". */
void q2pt_host_set_material_files(const char* const* paths, uint32_t count);

/* Sets up the engine's memory zone and hunks, and creates the settings the path tracer reads, with
   the client's defaults. Safe to call more than once. */
void q2pt_host_init(void);

#endif
