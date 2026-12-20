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

#ifndef Q2PT_HOSTFILES_H
#define Q2PT_HOSTFILES_H

#include <stddef.h>

/* Opens the archives in dir; returns how many. */
int hostfiles_open(const char* dir);
void* host_load_file(void* user, const char* path, size_t* size);
void host_free_file(void* user, void* data);

#endif
