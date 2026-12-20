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
Proves that q2pt links without the Quake II client: the whole library is linked in
(--whole-archive), with only q2pt_host behind it. It initialises the library-mode settings,
registers the path tracer's refresh functions and checks they are set. It does not touch the
GPU.
*/

#include "shared/shared.h"
#include "common/cvar.h"
#include "refresh/refresh.h"
#include "q2pt_host.h"

#include <stdio.h>

void R_RegisterFunctionsRTX(void);

int main(void)
{
	q2pt_host_init();
	R_RegisterFunctionsRTX();

	int ok = R_Init && R_RenderFrame && R_BeginRegistration && R_Shutdown;
	cvar_t* fov = Cvar_Get("cl_gunfov", NULL, 0);
	printf("q2pt linked without the client: refresh functions %s, cl_gunfov = %s\n",
		ok ? "registered" : "MISSING", fov ? fov->string : "MISSING");
	return ok && fov ? 0 : 1;
}
