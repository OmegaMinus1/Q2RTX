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
q2pt_createtest <baseq2 directory>

Starts the path tracer through the q2pt API with no window, the way a host such as a level
editor would: q2pt_create, a few empty frames, q2pt_resize, more frames, q2pt_destroy, then
a second create and destroy. Uses the GPU.

Files come from a host-side reader (this file) over the directory, its .pkz (zip) files and
its .pak files, as the q2pt API expects: q2pt itself reads no archives.
*/

#include "q2pt/q2pt.h"

#include <ctype.h>
#include <dirent.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

/* the refresh entry points behind the q2pt API, used here to run empty frames */
extern void (*R_BeginFrame)(void);
extern void (*R_EndFrame)(void);

/* ---- a host file reader: directory, then zip (.pkz), then .pak ---- */

typedef struct {
	char name[128];
	uint32_t offset, size, packed_size;
	uint16_t method;
	bool local_header; /* zip: offset is the local header, data follows it */
} entry_t;

typedef struct {
	char path[1024];
	entry_t* entries;
	int count;
} archive_t;

static char base_dir[512];
static archive_t archives[16];
static int num_archives;

static uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }

static void lower(char* s) { for (; *s; s++) *s = (char)tolower((unsigned char)*s); }

static void* read_range(FILE* f, long offset, size_t size)
{
	void* data = malloc(size ? size : 1);
	if (fseek(f, offset, SEEK_SET) || fread(data, 1, size, f) != size) {
		free(data);
		return NULL;
	}
	return data;
}

static bool open_zip(archive_t* a, FILE* f)
{
	fseek(f, 0, SEEK_END);
	long file_size = ftell(f);
	long tail = file_size < 65557 ? file_size : 65557;
	uint8_t* buf = read_range(f, file_size - tail, (size_t)tail);
	if (!buf)
		return false;
	long eocd = -1;
	for (long i = tail - 22; i >= 0; i--)
		if (le32(buf + i) == 0x06054b50) { eocd = i; break; }
	if (eocd < 0) { free(buf); return false; }
	uint32_t count = le16(buf + eocd + 10), dir_size = le32(buf + eocd + 12), dir_offset = le32(buf + eocd + 16);
	free(buf);

	uint8_t* dir = read_range(f, dir_offset, dir_size);
	if (!dir)
		return false;
	a->entries = calloc(count, sizeof(entry_t));
	uint8_t* p = dir;
	for (uint32_t i = 0; i < count && p + 46 <= dir + dir_size && le32(p) == 0x02014b50; i++) {
		uint16_t name_len = le16(p + 28), extra_len = le16(p + 30), comment_len = le16(p + 32);
		entry_t* e = &a->entries[a->count];
		if (name_len < sizeof(e->name)) {
			memcpy(e->name, p + 46, name_len);
			lower(e->name);
			e->method = le16(p + 10);
			e->packed_size = le32(p + 20);
			e->size = le32(p + 24);
			e->offset = le32(p + 42);
			e->local_header = true;
			a->count++;
		}
		p += 46 + name_len + extra_len + comment_len;
	}
	free(dir);
	return true;
}

static bool open_pak(archive_t* a, FILE* f)
{
	uint8_t header[12];
	if (fread(header, 1, 12, f) != 12 || memcmp(header, "PACK", 4))
		return false;
	uint32_t dir_offset = le32(header + 4), dir_size = le32(header + 8);
	uint8_t* dir = read_range(f, dir_offset, dir_size);
	if (!dir)
		return false;
	int count = (int)(dir_size / 64);
	a->entries = calloc((size_t)count, sizeof(entry_t));
	for (int i = 0; i < count; i++) {
		entry_t* e = &a->entries[i];
		memcpy(e->name, dir + i * 64, 56);
		e->name[56] = 0;
		lower(e->name);
		e->offset = le32(dir + i * 64 + 56);
		e->size = e->packed_size = le32(dir + i * 64 + 60);
	}
	a->count = count;
	free(dir);
	return true;
}

static void open_archives(void)
{
	static const char* suffixes[] = { ".pkz", ".pak" };
	for (int s = 0; s < 2; s++) {
		DIR* d = opendir(base_dir);
		if (!d)
			return;
		struct dirent* de;
		while ((de = readdir(d)) && num_archives < 16) {
			size_t n = strlen(de->d_name);
			if (n < 4 || strcmp(de->d_name + n - 4, suffixes[s]))
				continue;
			archive_t* a = &archives[num_archives];
			snprintf(a->path, sizeof(a->path), "%s/%s", base_dir, de->d_name);
			FILE* f = fopen(a->path, "rb");
			if (!f)
				continue;
			if (s == 0 ? open_zip(a, f) : open_pak(a, f))
				num_archives++;
			fclose(f);
		}
		closedir(d);
	}
}

static void* load_from_archive(const archive_t* a, const entry_t* e, size_t* size)
{
	FILE* f = fopen(a->path, "rb");
	if (!f)
		return NULL;
	long data_offset = e->offset;
	if (e->local_header) {
		uint8_t local[30];
		if (fseek(f, e->offset, SEEK_SET) || fread(local, 1, 30, f) != 30) { fclose(f); return NULL; }
		data_offset += 30 + le16(local + 26) + le16(local + 28);
	}
	uint8_t* packed = read_range(f, data_offset, e->packed_size);
	fclose(f);
	if (!packed)
		return NULL;
	if (e->method == 0) {
		*size = e->size;
		return packed;
	}
	if (e->method != 8) { free(packed); return NULL; }

	uint8_t* data = malloc(e->size ? e->size : 1);
	z_stream z = { 0 };
	z.next_in = packed;
	z.avail_in = e->packed_size;
	z.next_out = data;
	z.avail_out = e->size;
	bool ok = inflateInit2(&z, -MAX_WBITS) == Z_OK && inflate(&z, Z_FINISH) == Z_STREAM_END;
	inflateEnd(&z);
	free(packed);
	if (!ok) { free(data); return NULL; }
	*size = e->size;
	return data;
}

static void* host_load_file(void* user, const char* path, size_t* size)
{
	(void)user;
	char full[1024];
	snprintf(full, sizeof(full), "%s/%s", base_dir, path);
	FILE* f = fopen(full, "rb");
	if (f) {
		fseek(f, 0, SEEK_END);
		long n = ftell(f);
		void* data = read_range(f, 0, (size_t)n);
		fclose(f);
		if (data) { *size = (size_t)n; return data; }
	}

	char name[256];
	snprintf(name, sizeof(name), "%s", path);
	lower(name);
	for (int i = 0; i < num_archives; i++)
		for (int j = 0; j < archives[i].count; j++)
			if (!strcmp(archives[i].entries[j].name, name))
				return load_from_archive(&archives[i], &archives[i].entries[j], size);
	return NULL;
}

static void host_free_file(void* user, void* data) { (void)user; free(data); }

static int warnings, errors;

static void host_log(void* user, q2pt_log_level_t level, const char* message)
{
	(void)user;
	if (level == Q2PT_LOG_DEBUG)
		return;
	if (level == Q2PT_LOG_WARNING) warnings++;
	if (level == Q2PT_LOG_ERROR) errors++;
	fputs(message, level >= Q2PT_LOG_WARNING ? stderr : stdout);
}

/* ---- the test ---- */

static void frames(int n)
{
	for (int i = 0; i < n; i++) {
		R_BeginFrame();
		R_EndFrame();
	}
}

int main(int argc, char** argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: %s <baseq2 directory>\n", argv[0]);
		return 2;
	}
	snprintf(base_dir, sizeof(base_dir), "%s", argv[1]);
	open_archives();
	printf("host: %d archives under %s\n", num_archives, base_dir);

	q2pt_create_info_t info = {
		.host = { NULL, host_log, host_load_file, host_free_file },
		.width = 640,
		.height = 360,
	};

	for (int round = 1; round <= 2; round++) {
		q2pt_context_t* context = NULL;
		q2pt_result_t result = q2pt_create(&info, &context);
		printf("round %d: q2pt_create -> %d\n", round, result);
		if (result != Q2PT_OK)
			return 1;

		q2pt_create_info_t second = info;
		q2pt_context_t* other = NULL;
		if (q2pt_create(&second, &other) == Q2PT_OK) {
			printf("FAIL: a second context was created while one exists\n");
			return 1;
		}

		frames(3);
		if (q2pt_resize(context, 800, 450) != Q2PT_OK) {
			printf("FAIL: q2pt_resize\n");
			return 1;
		}
		frames(3);
		q2pt_destroy(context);
		printf("round %d: destroyed\n", round);
	}

	printf("q2pt_createtest: %s (%d warnings, %d errors logged)\n",
		errors ? "FAIL" : "OK", warnings, errors);
	return errors ? 1 : 0;
}
