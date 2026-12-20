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
q2pt_viewer <baseq2 directory> [--port N] [--materials materials/x.mat ...]

A window that path traces what an editor sends it over a localhost TCP connection (the q2pt
link, inc/q2pt/q2pt_link.h): materials, world, instances, camera, lights, fog, the host's own
light and fog data, live material changes and renderer options. One editor at a time. It renders only once a
world and a camera have arrived; while nothing moves, the picture keeps accumulating.
*/

#include "q2pt/q2pt.h"
#include "q2pt/q2pt_link.h"
#include "hostfiles.h"

#define Q2PT_MAX_LIGHTS_ON_LINK 32
#define Q2PT_MAX_FOG_ON_LINK 8

#include <SDL2/SDL.h>

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static void host_log(void* user, q2pt_log_level_t level, const char* message)
{
	(void)user;
	if (level == Q2PT_LOG_DEBUG)
		return;
	fputs(message, stderr);
}

typedef struct
{
	int fd;
	uint8_t* buffer;              /* received, not yet handled */
	size_t size, capacity;
} client_t;

static bool have_world, have_camera;

static int32_t handle_message(q2pt_context_t* context, uint32_t type, q2pt_link_reader_t* r)
{
	switch (type) {
	case Q2PT_LINK_MATERIALS: {
		uint32_t count = q2pt_link_take_u32(r);
		if (r->failed || count > r->size / 12)
			return Q2PT_ERROR_INVALID_ARGUMENT;
		q2pt_material_t* m = calloc(count ? count : 1, sizeof(*m));
		char** names = calloc(count ? count : 1, sizeof(*names));
		for (uint32_t i = 0; i < count && !r->failed; i++) {
			m[i].surface_flags = q2pt_link_take_u32(r);
			m[i].light_value = (int32_t)q2pt_link_take_u32(r);
			uint32_t len;
			const char* s = q2pt_link_take_string(r, &len);
			if (s && (names[i] = malloc(len + 1))) {
				memcpy(names[i], s, len);
				names[i][len] = 0;
			}
			m[i].name = names[i];
		}
		int32_t result = r->failed ? Q2PT_ERROR_INVALID_ARGUMENT : q2pt_set_materials(context, m, count);
		for (uint32_t i = 0; i < count; i++)
			free(names[i]);
		free(names);
		free(m);
		return result;
	}
	case Q2PT_LINK_WORLD:
	case Q2PT_LINK_INSTANCES: {
		q2pt_mesh_t* meshes;
		uint32_t count;
		if (!q2pt_link_read_meshes(r, &meshes, &count))
			return Q2PT_ERROR_INVALID_ARGUMENT;
		int32_t result = type == Q2PT_LINK_WORLD
			? q2pt_set_world(context, meshes, count)
			: q2pt_set_instances(context, meshes, count);
		free(meshes);
		if (type == Q2PT_LINK_WORLD && result == Q2PT_OK)
			have_world = true;
		return result;
	}
	case Q2PT_LINK_CAMERA: {
		q2pt_camera_t c;
		q2pt_link_take_floats(r, c.origin, 3);
		q2pt_link_take_floats(r, c.forward, 3);
		q2pt_link_take_floats(r, c.right, 3);
		q2pt_link_take_floats(r, c.up, 3);
		c.fov_x = q2pt_link_take_f32(r);
		c.fov_y = q2pt_link_take_f32(r);
		c.z_near = q2pt_link_take_f32(r);
		if (r->failed)
			return Q2PT_ERROR_INVALID_ARGUMENT;
		int32_t result = q2pt_set_camera(context, &c);
		have_camera |= result == Q2PT_OK;
		return result;
	}
	case Q2PT_LINK_LIGHTS: {
		uint32_t count = q2pt_link_take_u32(r);
		if (r->failed || count > Q2PT_MAX_LIGHTS_ON_LINK)
			return Q2PT_ERROR_INVALID_ARGUMENT;
		q2pt_light_t lights[Q2PT_MAX_LIGHTS_ON_LINK];
		memset(lights, 0, sizeof(lights));
		for (uint32_t i = 0; i < count; i++) {
			lights[i].kind = (q2pt_light_kind_t)q2pt_link_take_u32(r);
			q2pt_link_take_floats(r, lights[i].origin, 3);
			lights[i].radius = q2pt_link_take_f32(r);
			q2pt_link_take_floats(r, lights[i].color, 3);
			q2pt_link_take_floats(r, lights[i].spot_direction, 3);
			lights[i].spot_cos_total_width = q2pt_link_take_f32(r);
			lights[i].spot_cos_falloff_start = q2pt_link_take_f32(r);
			lights[i].max_distance = q2pt_link_take_f32(r);
			lights[i].umbra_angle = q2pt_link_take_f32(r);
			lights[i].penumbra_angle = q2pt_link_take_f32(r);
		}
		return r->failed ? Q2PT_ERROR_INVALID_ARGUMENT : q2pt_set_lights(context, lights, count);
	}
	case Q2PT_LINK_FOG: {
		uint32_t count = q2pt_link_take_u32(r);
		if (r->failed || count > Q2PT_MAX_FOG_ON_LINK)
			return Q2PT_ERROR_INVALID_ARGUMENT;
		q2pt_fog_volume_t fog[Q2PT_MAX_FOG_ON_LINK];
		memset(fog, 0, sizeof(fog));
		for (uint32_t i = 0; i < count; i++) {
			q2pt_link_take_floats(r, fog[i].mins, 3);
			q2pt_link_take_floats(r, fog[i].maxs, 3);
			q2pt_link_take_floats(r, fog[i].color, 3);
			fog[i].half_extinction_distance = q2pt_link_take_f32(r);
			fog[i].softface = (int)q2pt_link_take_u32(r);
		}
		return r->failed ? Q2PT_ERROR_INVALID_ARGUMENT : q2pt_set_fog(context, fog, count);
	}
	case Q2PT_LINK_LIGHT_DATA:
	case Q2PT_LINK_FOG_DATA: {
		uint32_t count = q2pt_link_take_u32(r);
		uint32_t size = q2pt_link_take_u32(r);
		const void* data = q2pt_link_take(r, size);
		if (r->failed)
			return Q2PT_ERROR_INVALID_ARGUMENT;
		return type == Q2PT_LINK_LIGHT_DATA
			? q2pt_set_light_data(context, data, size, count)
			: q2pt_set_fog_data(context, data, size, count);
	}
	case Q2PT_LINK_MATERIAL_ATTRIBUTE: {
		char strings[3][256];
		for (int i = 0; i < 3; i++) {
			uint32_t len;
			const char* s = q2pt_link_take_string(r, &len);
			if (!s || len >= sizeof(strings[i]))
				return Q2PT_ERROR_INVALID_ARGUMENT;
			memcpy(strings[i], s, len);
			strings[i][len] = 0;
		}
		return q2pt_set_material_attribute(context, strings[0], strings[1], strings[2]);
	}
	case Q2PT_LINK_OPTION: {
		uint32_t len;
		const char* s = q2pt_link_take_string(r, &len);
		float value = q2pt_link_take_f32(r);
		char name[64];
		if (!s || r->failed || len >= sizeof(name))
			return Q2PT_ERROR_INVALID_ARGUMENT;
		memcpy(name, s, len);
		name[len] = 0;
		return q2pt_set_option(context, name, value);
	}
	case Q2PT_LINK_RESET_ACCUMULATION:
		q2pt_reset_accumulation(context);
		return Q2PT_OK;
	default:
		return Q2PT_ERROR_INVALID_ARGUMENT;
	}
}

static void send_all(int fd, const uint8_t* data, size_t size)
{
	while (size) {
		ssize_t n = send(fd, data, size, MSG_NOSIGNAL);
		if (n <= 0) {
			if (n < 0 && (errno == EAGAIN || errno == EINTR))
				continue;
			return;
		}
		data += n;
		size -= (size_t)n;
	}
}

/* Reads what has arrived and handles each complete message. Returns false when the client
   has gone or sent something that is not the link. */
static bool serve(q2pt_context_t* context, client_t* c, q2pt_link_writer_t* reply)
{
	for (;;) {
		if (c->capacity - c->size < 65536) {
			size_t cap = c->capacity ? c->capacity * 2 : 1u << 20;
			uint8_t* grown = realloc(c->buffer, cap);
			if (!grown)
				return false;
			c->buffer = grown;
			c->capacity = cap;
		}
		ssize_t n = recv(c->fd, c->buffer + c->size, c->capacity - c->size, 0);
		if (n == 0)
			return false;
		if (n < 0) {
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				break;
			if (errno == EINTR)
				continue;
			return false;
		}
		c->size += (size_t)n;
	}

	size_t pos = 0;
	while (c->size - pos >= Q2PT_LINK_HEADER_SIZE) {
		uint32_t type, payload;
		if (!q2pt_link_read_header(c->buffer + pos, &type, &payload))
			return false;
		if (c->size - pos - Q2PT_LINK_HEADER_SIZE < payload)
			break;

		/* the payload is 4-byte aligned in the buffer: every message is a multiple of 4 */
		q2pt_link_reader_t r = { c->buffer + pos + Q2PT_LINK_HEADER_SIZE, payload, 0, false };
		int32_t result = handle_message(context, type, &r);
		if (result != Q2PT_OK)
			fprintf(stderr, "q2pt_viewer: message %u -> %d\n", type, result);
		if (q2pt_link_write_result(reply, type, result))
			send_all(c->fd, reply->data, reply->size);
		pos += Q2PT_LINK_HEADER_SIZE + payload;
	}
	memmove(c->buffer, c->buffer + pos, c->size - pos);
	c->size -= pos;
	return true;
}

static int listen_on(int port)
{
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0)
		return -1;
	int yes = 1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
	struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port),
		.sin_addr.s_addr = htonl(INADDR_LOOPBACK) };   /* this machine only */
	if (bind(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0 || listen(fd, 1) < 0) {
		close(fd);
		return -1;
	}
	fcntl(fd, F_SETFL, O_NONBLOCK);
	return fd;
}

int main(int argc, char** argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: %s <baseq2 directory> [--port N] [--materials materials/x.mat ...]\n", argv[0]);
		return 2;
	}
	int port = Q2PT_LINK_DEFAULT_PORT;
	const char* material_files[64];
	uint32_t num_material_files = 0;
	for (int i = 2; i < argc; i++) {
		if (!strcmp(argv[i], "--port") && i + 1 < argc)
			port = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--materials")) {
			while (i + 1 < argc && strncmp(argv[i + 1], "--", 2) && num_material_files < 64)
				material_files[num_material_files++] = argv[++i];
		}
		else {
			fprintf(stderr, "unknown argument %s\n", argv[i]);
			return 2;
		}
	}
	if (!num_material_files)
		material_files[num_material_files++] = "materials/baseq2.mat";

	if (hostfiles_open(argv[1]) <= 0)
		fprintf(stderr, "q2pt_viewer: no .pak/.pkz archives in %s; loose files only\n", argv[1]);

	int listener = listen_on(port);
	if (listener < 0) {
		fprintf(stderr, "q2pt_viewer: cannot listen on 127.0.0.1:%d\n", port);
		return 1;
	}

	if (SDL_Init(SDL_INIT_VIDEO) != 0) {
		fprintf(stderr, "q2pt_viewer: %s\n", SDL_GetError());
		return 1;
	}
	int width = 1280, height = 720;
	SDL_Window* window = SDL_CreateWindow("q2pt viewer", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
		width, height, SDL_WINDOW_RESIZABLE);
	SDL_Renderer* renderer = window ? SDL_CreateRenderer(window, -1, 0) : NULL;
	if (!renderer) {
		fprintf(stderr, "q2pt_viewer: %s\n", SDL_GetError());
		return 1;
	}
	SDL_Texture* texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, width, height);
	uint8_t* pixels = malloc((size_t)width * height * 4);

	q2pt_create_info_t info = {
		.host = { NULL, host_log, host_load_file, host_free_file },
		.width = (uint32_t)width,
		.height = (uint32_t)height,
		.material_files = material_files,
		.material_file_count = num_material_files,
	};
	q2pt_context_t* context;
	q2pt_result_t r = q2pt_create(&info, &context);
	if (r != Q2PT_OK) {
		fprintf(stderr, "q2pt_viewer: q2pt_create -> %d\n", r);
		return 1;
	}

	client_t client = { -1, NULL, 0, 0 };
	q2pt_link_writer_t reply = { 0 };
	bool running = true;
	char title[128];
	const char* status = "";
	while (running) {
		SDL_Event ev;
		while (SDL_PollEvent(&ev)) {
			if (ev.type == SDL_QUIT)
				running = false;
			else if (ev.type == SDL_WINDOWEVENT && ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED
				&& ev.window.data1 > 0 && ev.window.data2 > 0) {
				width = ev.window.data1;
				height = ev.window.data2;
				q2pt_resize(context, (uint32_t)width, (uint32_t)height);
				SDL_DestroyTexture(texture);
				texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, width, height);
				free(pixels);
				pixels = malloc((size_t)width * height * 4);
			}
		}

		if (client.fd < 0) {
			int fd = accept(listener, NULL, NULL);
			if (fd >= 0) {
				fcntl(fd, F_SETFL, O_NONBLOCK);
				int yes = 1;
				setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
				client.fd = fd;
				client.size = 0;
			}
		}
		if (client.fd >= 0 && !serve(context, &client, &reply)) {
			close(client.fd);
			client.fd = -1;
		}

		if (have_world && have_camera && pixels) {
			r = q2pt_render_to_memory(context, pixels, (size_t)width * height * 4);
			if (r == Q2PT_OK) {
				SDL_UpdateTexture(texture, NULL, pixels, width * 4);
				SDL_RenderClear(renderer);
				SDL_RenderCopy(renderer, texture, NULL, NULL);
				SDL_RenderPresent(renderer);
			}
			status = client.fd >= 0 ? "connected" : "editor gone";
		} else {
			SDL_SetRenderDrawColor(renderer, 24, 24, 28, 255);
			SDL_RenderClear(renderer);
			SDL_RenderPresent(renderer);
			status = client.fd >= 0 ? "connected, waiting for world and camera" : "waiting for an editor";
			SDL_Delay(16);
		}
		snprintf(title, sizeof(title), "q2pt viewer - %s - port %d", status, port);
		SDL_SetWindowTitle(window, title);
	}

	if (client.fd >= 0)
		close(client.fd);
	close(listener);
	q2pt_destroy(context);
	q2pt_link_writer_free(&reply);
	free(client.buffer);
	free(pixels);
	SDL_DestroyTexture(texture);
	SDL_DestroyRenderer(renderer);
	SDL_DestroyWindow(window);
	SDL_Quit();
	return 0;
}
