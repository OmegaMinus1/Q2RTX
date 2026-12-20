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

/* q2pt_linkformattest: writes every q2pt link message and reads them back (no GPU). */

#include "q2pt/q2pt_link.h"

#include <stdio.h>

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAILED: %s (line %d)\n", #x, __LINE__); failures++; } } while (0)

int main(void)
{
	q2pt_link_writer_t w = { 0 };

	/* meshes */
	q2pt_vertex_t v[3] = { { { 1, 2, 3 }, { 0, 0, 1 }, { 0.5f, 0.25f } },
		{ { 4, 5, 6 }, { 0, 0, 1 }, { 1, 0 } }, { { 7, 8, 9 }, { 0, 0, 1 }, { 0, 1 } } };
	uint32_t idx[3] = { 0, 1, 2 }, mat[1] = { 0 };
	q2pt_mesh_t m = { v, 3, idx, mat, 1, { 1, 0, 0, 5, 0, 1, 0, 6, 0, 0, 1, 7 } };
	CHECK(q2pt_link_write_meshes(&w, Q2PT_LINK_WORLD, &m, 1));
	uint32_t type = 0, size = 0;
	CHECK(q2pt_link_read_header(w.data, &type, &size));
	CHECK(type == Q2PT_LINK_WORLD && size == w.size - Q2PT_LINK_HEADER_SIZE);
	uint8_t* copy = malloc(size);
	memcpy(copy, w.data + Q2PT_LINK_HEADER_SIZE, size);
	q2pt_link_reader_t r = { copy, size, 0, false };
	q2pt_mesh_t* out = NULL;
	uint32_t n = 0;
	CHECK(q2pt_link_read_meshes(&r, &out, &n) && n == 1);
	if (out) {
		CHECK(out[0].vertex_count == 3 && out[0].triangle_count == 1);
		CHECK(out[0].vertices[2].position[2] == 9 && out[0].vertices[0].uv[1] == 0.25f);
		CHECK(out[0].transform[3] == 5 && out[0].indices[2] == 2 && out[0].material_indices[0] == 0);
		CHECK(r.pos == size);
		free(out);
	}
	q2pt_link_reader_t cut = { copy, size - 4, 0, false };
	CHECK(!q2pt_link_read_meshes(&cut, &out, &n) && !out);
	free(copy);

	/* strings, padded to 4 */
	CHECK(q2pt_link_write_material_attribute(&w, "e1u1/metal1_1", "kind", "CHROME") && w.size % 4 == 0);
	q2pt_link_reader_t s = { w.data + Q2PT_LINK_HEADER_SIZE, w.size - Q2PT_LINK_HEADER_SIZE, 0, false };
	uint32_t len;
	const char* a = q2pt_link_take_string(&s, &len);
	CHECK(len == 13 && !memcmp(a, "e1u1/metal1_1", 13));
	a = q2pt_link_take_string(&s, &len);
	CHECK(len == 4 && !memcmp(a, "kind", 4));
	a = q2pt_link_take_string(&s, &len);
	CHECK(len == 6 && !memcmp(a, "CHROME", 6) && !s.failed && s.pos == s.size);

	/* fixed-size messages */
	q2pt_material_t mats[2] = { { "e1u1/floor3_1", 0, 0 }, { "e1u1/baselt_2", 1, 800 } };
	CHECK(q2pt_link_write_materials(&w, mats, 2) && w.size == 12 + 4 + 2 * (12 + 16));
	q2pt_light_t l = { Q2PT_LIGHT_SPOT, { 1, 2, 3 }, 4, { 5, 6, 7 }, { 0, 0, -1 }, 0.9f, 0.95f };
	CHECK(q2pt_link_write_lights(&w, &l, 1) && w.size == 12 + 4 + 13 * 4);
	q2pt_fog_volume_t f = { { 0, 0, 0 }, { 1, 1, 1 }, { 1, 1, 1 }, 100, 6 };
	CHECK(q2pt_link_write_fog(&w, &f, 1) && w.size == 12 + 4 + 11 * 4);
	q2pt_camera_t c;
	memset(&c, 0, sizeof(c));
	CHECK(q2pt_link_write_camera(&w, &c) && w.size == 12 + 15 * 4);
	CHECK(q2pt_link_write_data(&w, Q2PT_LINK_LIGHT_DATA, "abcde", 5, 1) && w.size == 12 + 8 + 8);
	CHECK(q2pt_link_write_reset(&w) && w.size == 12);
	CHECK(q2pt_link_write_option(&w, "fsr", 1.f) && w.size == 12 + 4 + 4 + 4);
	CHECK(q2pt_link_write_result(&w, Q2PT_LINK_WORLD, Q2PT_ERROR_INVALID_ARGUMENT) && w.size == 20);

	/* not the link */
	uint8_t junk[12] = { 'G', 'E', 'T', ' ', '/', ' ', 'H', 'T', 'T', 'P', '/', '1' };
	CHECK(!q2pt_link_read_header(junk, &type, &size));

	q2pt_link_writer_free(&w);
	printf("q2pt_linkformattest: %s\n", failures ? "FAIL" : "OK");
	return failures != 0;
}
