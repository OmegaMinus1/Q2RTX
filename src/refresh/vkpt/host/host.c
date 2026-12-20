/*
Copyright (C) 2026, the Q2RTX fork contributors.
Parts copied from src/client/refresh.c and src/common/files.c:
Copyright (C) 2003-2006 Andrey Nazarov, Copyright (C) 1997-2001 Id Software, Inc.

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
q2pt library mode: the engine services the path tracer calls, for hosts that are not the
Quake II client. Linked only into library-mode builds (target q2pt_host); the game links the
real engine instead and never sees this file.

- Console output goes to q2pt_host_t.log; Com_Error logs and aborts (TODO: return errors
  through the q2pt API once it exists).
- Files are read whole through q2pt_host_t.load_file; nothing is ever written.
- Console commands are not registered; cvars are a small store with the same cvar_t
  struct, so the path tracer's settings keep working and q2pt can set them.
- Client, input, screen and video state exist as zeroed globals; the q2pt API fills in what
  the path tracer reads.
*/

#include "shared/shared.h"
#include "common/cmd.h"
#include "common/common.h"
#include "common/cvar.h"
#include "common/files.h"
#include "common/prompt.h"
#include "common/zone.h"
#include "system/hunk.h"
#include "client/client.h"
#include "client/keys.h"
#include "client/video.h"
#include "refresh/refresh.h"
#include "refresh/images.h"
#include "refresh/models.h"
#include "system/system.h"
#include "../../../client/client.h"
#include "../../../client/ui/ui.h"
#include "../../../server/server.h"
#include "common/async.h"
#include "q2pt_host.h"

#include <SDL.h>

#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---- host ---- */

static void default_log(void* user, q2pt_log_level_t level, const char* message)
{
	(void)user;
	static const char* prefix[] = { "debug: ", "", "warning: ", "error: " };
	fprintf(level >= Q2PT_LOG_WARNING ? stderr : stdout, "%s%s", prefix[level], message);
}

static void* default_load_file(void* user, const char* path, size_t* size)
{
	(void)user;
	FILE* f = fopen(path, "rb");
	if (!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	void* data = malloc(n > 0 ? (size_t)n : 1);
	if (data && n > 0 && fread(data, 1, (size_t)n, f) != (size_t)n) {
		free(data);
		data = NULL;
	}
	fclose(f);
	if (data)
		*size = (size_t)n;
	return data;
}

static void default_free_file(void* user, void* data)
{
	(void)user;
	free(data);
}

static q2pt_host_t host = { NULL, default_log, default_load_file, default_free_file };

void q2pt_host_set(const q2pt_host_t* h)
{
	host = *h;
	if (!host.log) host.log = default_log;
	if (!host.load_file || !host.free_file) {
		host.load_file = default_load_file;
		host.free_file = default_free_file;
	}
}

/* ---- console output and errors (common/common.c) ---- */

jmp_buf* q2pt_host_error_jump;

cvar_t* cl_paused;
cvar_t* sv_paused;

void Com_LPrintf(print_type_t type, const char* fmt, ...)
{
	char msg[MAXPRINTMSG];
	va_list args;
	va_start(args, fmt);
	Q_vsnprintf(msg, sizeof(msg), fmt, args);
	va_end(args);

	q2pt_log_level_t level = Q2PT_LOG_INFO;
	if (type == PRINT_DEVELOPER) level = Q2PT_LOG_DEBUG;
	else if (type == PRINT_WARNING) level = Q2PT_LOG_WARNING;
	else if (type == PRINT_ERROR) level = Q2PT_LOG_ERROR;
	host.log(host.user, level, msg);
}

void Com_Error(error_type_t code, const char* fmt, ...)
{
	char msg[MAXERRORMSG];
	va_list args;
	va_start(args, fmt);
	Q_vsnprintf(msg, sizeof(msg), fmt, args);
	va_end(args);

	Q_strlcat(msg, "\n", sizeof(msg));
	host.log(host.user, Q2PT_LOG_ERROR, msg);
	(void)code;
	if (q2pt_host_error_jump)
		longjmp(*q2pt_host_error_jump, 1);
	abort();
}

static char last_error[MAXERRORMSG];

void Com_SetLastError(const char* msg)
{
	Q_strlcpy(last_error, msg ? msg : "", sizeof(last_error));
}

const char* Com_GetLastError(void)
{
	return last_error[0] ? last_error : "no error";
}

/* work that the engine runs on a thread (e.g. saving screenshots) runs at once here */
void Com_QueueAsyncWork(asyncwork_t* work)
{
	work->work_cb(work->cb_arg);
	work->done_cb(work->cb_arg);
}

void Com_AddConfigFile(const char* name, unsigned flags)
{
	(void)name; (void)flags;
}

unsigned Sys_Milliseconds(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (unsigned)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

/* ---- console commands (common/cmd.c): nothing is registered in library mode ---- */

char* cmd_optarg = "";
int cmd_optind;

void Cmd_Register(const cmdreg_t* reg) { (void)reg; }
void Cmd_AddCommand(const char* cmd_name, xcommand_t function) { (void)cmd_name; (void)function; }
void Cmd_RemoveCommand(const char* cmd_name) { (void)cmd_name; }
void Cmd_Deregister(const cmdreg_t* reg) { (void)reg; }
int Cmd_Argc(void) { return 0; }
char* Cmd_Argv(int arg) { (void)arg; return ""; }
int Cmd_ParseOptions(const cmd_option_t* opt) { (void)opt; return -1; }
void Cmd_PrintHelp(const cmd_option_t* opt) { (void)opt; }
void Cmd_PrintUsage(const cmd_option_t* opt, const char* suffix) { (void)opt; (void)suffix; }
void Cmd_Option_c(const cmd_option_t* opt, xgenerator_t g, genctx_t* ctx, int argnum)
{
	(void)opt; (void)g; (void)ctx; (void)argnum;
}
void Prompt_AddMatch(genctx_t* ctx, const char* s) { (void)ctx; (void)s; }

/* ---- cvars (common/cvar.c): a plain store with the engine's cvar_t ---- */

static cvar_t* host_cvars;

static cvar_t* cvar_find(const char* name)
{
	for (cvar_t* var = host_cvars; var; var = var->next)
		if (!strcmp(var->name, name))
			return var;
	return NULL;
}

static void cvar_set_string(cvar_t* var, const char* value)
{
	if (var->string && !strcmp(var->string, value))
		return;
	Z_Free(var->string);
	var->string = Z_CopyString(value);
	var->value = (float)atof(value);
	var->integer = Q_atoi(value);
	var->modified = true;
	if (var->changed)
		var->changed(var);
}

cvar_t* Cvar_Get(const char* var_name, const char* value, int flags)
{
	cvar_t* var = cvar_find(var_name);
	if (var) {
		var->flags |= flags;
		if (!var->default_string && value)
			var->default_string = Z_CopyString(value);
		return var;
	}
	if (!value)
		return NULL;

	var = Z_Mallocz(sizeof(*var));
	var->name = Z_CopyString(var_name);
	var->string = Z_CopyString(value);
	var->default_string = Z_CopyString(value);
	var->value = (float)atof(value);
	var->integer = Q_atoi(value);
	var->flags = flags;
	var->next = host_cvars;
	host_cvars = var;
	return var;
}

void Cvar_SetByVar(cvar_t* var, const char* value, from_t from)
{
	(void)from;
	if (var)
		cvar_set_string(var, value ? value : "");
}

cvar_t* Cvar_Set(const char* var_name, const char* value)
{
	cvar_t* var = cvar_find(var_name);
	if (!var)
		return Cvar_Get(var_name, value, 0);
	cvar_set_string(var, value);
	return var;
}

void Cvar_SetValue(cvar_t* var, float value, from_t from)
{
	char buffer[MAX_QPATH];
	if (value == (int)value)
		Q_snprintf(buffer, sizeof(buffer), "%i", (int)value);
	else
		Q_snprintf(buffer, sizeof(buffer), "%f", value);
	Cvar_SetByVar(var, buffer, from);
}

void Cvar_SetInteger(cvar_t* var, int value, from_t from)
{
	char buffer[MAX_QPATH];
	Q_snprintf(buffer, sizeof(buffer), "%d", value);
	Cvar_SetByVar(var, buffer, from);
}

int Cvar_ClampInteger(cvar_t* var, int min, int max)
{
	if (var->integer < min) { Cvar_SetInteger(var, min, FROM_CODE); return min; }
	if (var->integer > max) { Cvar_SetInteger(var, max, FROM_CODE); return max; }
	return var->integer;
}

float Cvar_ClampValue(cvar_t* var, float min, float max)
{
	if (var->value < min) { Cvar_SetValue(var, min, FROM_CODE); return min; }
	if (var->value > max) { Cvar_SetValue(var, max, FROM_CODE); return max; }
	return var->value;
}

/* ---- files (common/files.c): read-only, whole files from the host ---- */

cvar_t* fs_game;
char fs_gamedir[MAX_OSPATH];

#define MAX_HOST_FILES 64

typedef struct {
	byte* data;
	size_t size;
	size_t pos;
	bool used;
} host_file_t;

static host_file_t host_files[MAX_HOST_FILES];

static void* host_load(const char* path, size_t* size)
{
	char normalized[MAX_OSPATH];
	FS_NormalizePathBuffer(normalized, path, sizeof(normalized));
	return host.load_file(host.user, normalized, size);
}

int64_t FS_OpenFile(const char* filename, qhandle_t* f, unsigned mode)
{
	*f = 0;
	if ((mode & FS_MODE_MASK) != FS_MODE_READ)
		return Q_ERR(EPERM);

	int i = 0;
	while (i < MAX_HOST_FILES && host_files[i].used)
		i++;
	if (i == MAX_HOST_FILES)
		return Q_ERR(EMFILE);

	size_t size = 0;
	void* data = host_load(filename, &size);
	if (!data)
		return Q_ERR(ENOENT);

	host_files[i] = (host_file_t){ data, size, 0, true };
	*f = i + 1;
	return (int64_t)size;
}

static host_file_t* host_file(qhandle_t f)
{
	if (f < 1 || f > MAX_HOST_FILES || !host_files[f - 1].used)
		return NULL;
	return &host_files[f - 1];
}

int FS_CloseFile(qhandle_t f)
{
	host_file_t* file = host_file(f);
	if (!file)
		return Q_ERR(EBADF);
	host.free_file(host.user, file->data);
	memset(file, 0, sizeof(*file));
	return 0;
}

int FS_Read(void* buffer, size_t len, qhandle_t f)
{
	host_file_t* file = host_file(f);
	if (!file)
		return Q_ERR(EBADF);
	size_t left = file->size - file->pos;
	if (len > left)
		len = left;
	memcpy(buffer, file->data + file->pos, len);
	file->pos += len;
	return (int)len;
}

int64_t FS_Length(qhandle_t f)
{
	host_file_t* file = host_file(f);
	return file ? (int64_t)file->size : Q_ERR(EBADF);
}

int FS_FPrintf(qhandle_t f, const char* format, ...)
{
	(void)f; (void)format;
	return Q_ERR(EPERM);
}

int FS_LoadFileEx(const char* path, void** buffer, unsigned flags, memtag_t tag)
{
	(void)flags;
	if (buffer)
		*buffer = NULL;
	size_t size = 0;
	void* data = host_load(path, &size);
	if (!data)
		return Q_ERR(ENOENT);
	if (size > INT_MAX) {
		host.free_file(host.user, data);
		return Q_ERR(EFBIG);
	}
	if (buffer) {
		byte* copy = Z_TagMalloc(size + 1, tag);
		memcpy(copy, data, size);
		copy[size] = 0;
		*buffer = copy;
	}
	host.free_file(host.user, data);
	return (int)size;
}

int FS_LastModified(char const* file, uint64_t* last_modified)
{
	(void)file; (void)last_modified;
	return Q_ERR(ENOSYS);
}

static char** material_files;
static uint32_t num_material_files;

void q2pt_host_set_material_files(const char* const* paths, uint32_t count)
{
	for (uint32_t i = 0; i < num_material_files; i++)
		Z_Free(material_files[i]);
	Z_Free(material_files);
	material_files = NULL;
	num_material_files = 0;
	if (!count)
		return;
	material_files = Z_Mallocz(count * sizeof(*material_files));
	for (uint32_t i = 0; i < count; i++)
		material_files[num_material_files++] = Z_CopyString(paths[i]);
}

/* Only the material loader lists files: it gets the host's .mat files, with names relative
   to "materials/" as the engine's FS_ListFiles returns them. */
void** FS_ListFiles(const char* path, const char* filter, unsigned flags, int* count_p)
{
	(void)flags;
	if (count_p)
		*count_p = 0;
	if (!path || !filter || strcmp(path, "materials") || strcmp(filter, ".mat") || !num_material_files)
		return NULL;

	void** list = Z_Mallocz((num_material_files + 1) * sizeof(*list));
	int n = 0;
	for (uint32_t i = 0; i < num_material_files; i++) {
		const char* name = material_files[i];
		if (!Q_strncasecmp(name, "materials/", 10))
			name += 10;
		list[n++] = Z_CopyString(name);
	}
	if (count_p)
		*count_p = n;
	return list;
}

/* nothing is written in library mode (screenshots, profiler dumps) */
int FS_CreatePath(char* path) { (void)path; return Q_ERR(EPERM); }
int FS_WriteFile(const char* path, const void* data, size_t len)
{
	(void)path; (void)data; (void)len;
	return Q_ERR(EPERM);
}
qhandle_t FS_EasyOpenFile(char* buf, size_t size, unsigned mode,
	const char* dir, const char* name, const char* ext)
{
	(void)buf; (void)size; (void)mode; (void)dir; (void)name; (void)ext;
	return 0;
}
FILE* Q_fopen(const char* path, const char* mode)
{
	(void)path; (void)mode;
	errno = EPERM;
	return NULL;
}

/* copied unchanged from src/common/files.c */
static inline bool validate_char(int c)
{
    if (!Q_isprint(c))
        return false;

#ifdef _WIN32
    if (strchr("<>:\"|?*", c))
        return false;
#endif

    return true;
}

void FS_CleanupPath(char *s)
{
    for (; *s; s++) {
        if (!validate_char(*s))
            *s = '_';
    }
}

/* copied unchanged from src/common/files.c */
size_t FS_NormalizePathBuffer(char *out, const char *in, size_t size)
{
    char *start = out;
    uint32_t pre = '/';

    if (!size)
        return 0;

    while (1) {
        int c = *in++;

        if (c == '/' || c == '\\' || c == 0) {
            if ((pre & 0xffffff) == (('/' << 16) | ('.' << 8) | '.')) {
                if (out < start + 4) {
                    // can't go past root
                    out = start;
                    if (c == 0)
                        break;
                } else {
                    out -= 4;
                    while (out > start && *out != '/')
                        out--;
                    if (c == 0)
                        break;
                    if (out > start)
                        // save the slash
                        out++;
                }
                pre = '/';
                continue;
            }

            if ((pre & 0xffff) == (('/' << 8) | '.')) {
                // eat the dot
                out--;
                if (c == 0) {
                    if (out > start)
                        // eat the slash
                        out--;
                    break;
                }
                pre = '/';
                continue;
            }

            if ((pre & 0xff) == '/') {
                if (c == 0)
                    break;
                continue;
            }

            if (c == 0)
                break;
            c = '/';
        }

        if (out - start == size - 1) {
            *out = 0;
            return size;
        }

        pre = (pre << 8) | c;
        *out++ = c;
    }

    *out = 0;
    return out - start;
}

/* ---- refresh interface (client/refresh.c): the pointers the path tracer fills in ---- */

int registration_sequence;

/* there is no window: the path tracer renders into its own images (see main.c) */
static bool host_vid_init(graphics_api_t api) { return api == GAPI_VULKAN; }
static void host_vid_shutdown(void) {}
static bool host_vid_get_mouse_motion(int* dx, int* dy) { (void)dx; (void)dy; return false; }

vid_driver_t vid = {
	.name = "q2pt",
	.init = host_vid_init,
	.shutdown = host_vid_shutdown,
	.fatal_shutdown = host_vid_shutdown,
	.get_mouse_motion = host_vid_get_mouse_motion,
};

/* as in src/client/refresh.c, but there is no 2D screen to scale automatically to */
float R_ClampScale(cvar_t* var)
{
	if (!var)
		return 1.0f;

	if (var->value)
		return 1.0f / Cvar_ClampValue(var, 1.0f, 10.0f);

	return 1.0f;
}
refcfg_t r_config;

ref_type_t(*R_Init)(bool total) = NULL;
void(*R_Shutdown)(bool total) = NULL;
void(*R_BeginRegistration)(const char *map) = NULL;
void(*R_SetSky)(const char *name, float rotate, int autorotate, const vec3_t axis) = NULL;
void(*R_EndRegistration)(void) = NULL;
void(*R_RenderFrame)(refdef_t *fd) = NULL;
void(*R_LightPoint)(const vec3_t origin, vec3_t light) = NULL;
void(*R_ClearColor)(void) = NULL;
void(*R_SetAlpha)(float clpha) = NULL;
void(*R_SetAlphaScale)(float alpha) = NULL;
void(*R_SetColor)(uint32_t color) = NULL;
void(*R_SetClipRect)(const clipRect_t *clip) = NULL;
void(*R_SetScale)(float scale) = NULL;
void(*R_DrawChar)(int x, int y, int flags, int ch, qhandle_t font) = NULL;
int(*R_DrawString)(int x, int y, int flags, size_t maxChars,
	const char *string, qhandle_t font) = NULL;
void(*R_DrawPic)(int x, int y, qhandle_t pic) = NULL;
void(*R_DrawStretchPic)(int x, int y, int w, int h, qhandle_t pic) = NULL;
void(*R_DrawKeepAspectPic)(int x, int y, int w, int h, qhandle_t pic) = NULL;
void(*R_DrawStretchRaw)(int x, int y, int w, int h) = NULL;
void(*R_TileClear)(int x, int y, int w, int h, qhandle_t pic) = NULL;
void(*R_DrawFill8)(int x, int y, int w, int h, int c) = NULL;
void(*R_DrawFill32)(int x, int y, int w, int h, uint32_t color) = NULL;
void(*R_UpdateRawPic)(int pic_w, int pic_h, const uint32_t *pic) = NULL;
void(*R_DiscardRawPic)(void) = NULL;
void(*R_BeginFrame)(void) = NULL;
void(*R_EndFrame)(void) = NULL;
void(*R_ModeChanged)(int width, int height, int flags) = NULL;
void(*R_AddDecal)(decal_t *d) = NULL;
bool(*R_InterceptKey)(unsigned key, bool down) = NULL;
bool(*R_IsHDR)(void) = NULL;

bool (*R_SupportsDebugLines)(void) = NULL;
void (*R_AddDebugText_)(const vec3_t origin, const vec3_t angles, const char *text,
                        float size, uint32_t color, uint32_t time, bool depth_test) = NULL;

void(*IMG_Unload)(image_t *image) = NULL;
void(*IMG_Load)(image_t *image, byte *pic) = NULL;
void(*IMG_ReadPixels)(screenshot_t *s) = NULL;
void(*IMG_ReadPixelsHDR)(screenshot_t *s) = NULL;

int(*MOD_LoadMD2)(model_t *model, const void *rawdata, size_t length, const char* mod_name) = NULL;
#if USE_MD3
int(*MOD_LoadMD3)(model_t *model, const void *rawdata, size_t length, const char* mod_name) = NULL;
#endif
int(*MOD_LoadIQM)(model_t* model, const void* rawdata, size_t length, const char* mod_name) = NULL;
void(*MOD_Reference)(model_t *model) = NULL;


/* ---- client, input, screen and view state: zeroed until the q2pt API sets them ---- */

client_state_t cl;
client_static_t cls;
uiStatic_t uis;
server_t sv;
mtexinfo_t nulltexinfo;
cvar_t* gl_use_hd_assets;

cvar_t* cl_player_model;
cvar_t* info_hand;
cvar_t* cl_adjustfov;
cvar_t* cl_gunfov;
cvar_t* scr_viewsize;
cvar_t* cvar_pt_particle_emissive;

float autosens_x;
float autosens_y;
cvar_t* m_accel;
cvar_t* m_autosens;
cvar_t* m_pitch;
cvar_t* m_invert;
cvar_t* m_yaw;
cvar_t* sensitivity;

void CL_PrepRefresh(void) {}
int Key_IsDown(int key) { (void)key; return 0; }
const char* Key_GetBindingForKey(int keynum) { (void)keynum; return NULL; }
qhandle_t SCR_GetFont(void) { return 0; }
void SCR_SetHudAlpha(float alpha) { (void)alpha; }
int SCR_DrawStringEx(int x, int y, int flags, size_t maxlen, const char* s, qhandle_t font)
{
	(void)y; (void)flags; (void)maxlen; (void)s; (void)font;
	return x;
}

/* copied unchanged from src/client/view.c */
float V_CalcFov(float fov_x, float width, float height)
{
    float    a;
    float    x;

    if (fov_x <= 0 || fov_x > 179)
        Com_Error(ERR_DROP, "%s: bad fov: %f", __func__, fov_x);

    x = width / tan(fov_x * (M_PI / 360));

    a = atan(height / x);
    a = a * (360 / M_PI);

    return a;
}

SDL_Window* get_sdl_window(void)
{
	return NULL;
}

void q2pt_host_init(void)
{
	static bool initialized;
	if (initialized)
		return;
	initialized = true;

	Z_Init();
	Hunk_Init();

	/* the client's defaults for the settings the path tracer reads */
	cl_paused = Cvar_Get("cl_paused", "0", 0);
	sv_paused = Cvar_Get("sv_paused", "0", 0);
	fs_game = Cvar_Get("game", "", 0);
	gl_use_hd_assets = Cvar_Get("gl_use_hd_assets", "0", 0);
	/* one GPU: library mode has no multi-GPU (device group) path */
	Cvar_Get("sli", "0", 0);
	/* the host owns the camera: no free camera or depth of field in photo mode */
	Cvar_Get("pt_freecam", "0", 0);
	Cvar_Get("pt_dof", "0", 0);
	cls.ref_type = REF_TYPE_VKPT;
	cl_player_model = Cvar_Get("cl_player_model", va("%d", CL_PLAYER_MODEL_FIRST_PERSON), 0);
	info_hand = Cvar_Get("hand", "0", 0);
	cl_adjustfov = Cvar_Get("cl_adjustfov", "1", 0);
	cl_gunfov = Cvar_Get("cl_gunfov", "90", 0);
	scr_viewsize = Cvar_Get("viewsize", "100", 0);
	cvar_pt_particle_emissive = Cvar_Get("pt_particle_emissive", "10.0", 0);
	m_accel = Cvar_Get("m_accel", "0", 0);
	m_autosens = Cvar_Get("m_autosens", "0", 0);
	m_pitch = Cvar_Get("m_pitch", "0.022", 0);
	m_invert = Cvar_Get("m_invert", "0", 0);
	m_yaw = Cvar_Get("m_yaw", "0.022", 0);
	sensitivity = Cvar_Get("sensitivity", "3", 0);
}
