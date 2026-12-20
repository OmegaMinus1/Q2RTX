# q2pt: what the path tracer still needs from the Quake II engine

Generated 2026-12-20 from the `q2pt` static library (`nm -u` over its 29 objects, minus
symbols it defines itself and the C library / Vulkan / SDL). 176 symbols remain.
This is the work list for Phase 3 of `/home/om1/TrenchBroom/PT-UPGRADE-PLAN.md`: each group
says how it is cut so the library can run under a host that is not the Quake II client,
behind `inc/q2pt/q2pt.h`.

The game must keep rendering exactly as before. The client keeps supplying all of these;
library mode supplies its own versions. After every step, check that the library's
objects are unchanged where nothing was meant to change, and compare frames on fixed
timedemos.

Most calls come from `main.c` (102), then `material.c` (31), `models.c` (21),
`freecam.c` (19), `textures.c` (18) and `bsp_mesh.c` (18).

## Library mode (2026-12-20)

`q2pt` now links without the client. In library mode the `q2pt_host` library sits under it:

- **Compiled in unchanged** (`Q2PT_ENGINE_SOURCES`): `shared/shared.c`, `common/math.c`,
  `common/error.c`, `common/utils.c`, `common/bsp.c`, `common/zone.c`, `common/mdfour.c`,
  `unix/hunk.c`, `refresh/images.c`, `refresh/models.c`, `refresh/model_iqm.c`,
  `refresh/stb/stb.c`, `refresh/debug.c`, `refresh/debug_text.c`.
- **Replaced** by `src/refresh/vkpt/host/host.c`, built on `q2pt_host_t`:
  - console output: goes to `log`;
  - `Com_Error`: logs, then aborts;
  - commands: none are registered;
  - cvars: a small store using the real `cvar_t`;
  - files: read-only, loaded whole through `load_file`; writes fail;
  - client, input, screen and server state: zeroed globals with the client's default settings.

`q2pt_linktest` links all of q2pt (whole archive) against `q2pt_host` alone, then registers
the path tracer's functions. The game binary is byte-identical with and without this.

Still tied to the game in library mode, for the API work to remove:
- SDL: the window and surface come from `get_sdl_window`, which returns NULL here.
- The world still comes from `BSP_Load`.
- `Com_Error` aborts instead of returning an error.

## The world without a BSP (2026-12-20)

`q2pt_set_world` builds the smallest `bsp_t` that Q2RTX's world code accepts, in memory
(`src/refresh/vkpt/host/world.c`): one leaf that is also the whole tree, one cluster that
sees itself, one face per triangle with its own texinfo, model 0 only, no lightmaps. The
game's own code then builds textures, light polygons, tangents and acceleration structures.
`vkpt_library_load_world` in `main.c` (library mode only) is `R_BeginRegistration_RTX`
without the file loading and map config files.

Found while testing, in the engine rather than the library: at 640x360 the god rays pass
(`gr_enable`) draws bright, blocky patches in a closed room with the default physical sky.
They follow neither the sun's direction nor the geometry, and are gone at 1280x720 or with
`gr_enable 0`. Not yet checked in the game itself at that size.

## How each group is cut

| Group | Symbols | Cut |
|---|---|---|
| Console output and errors | `Com_LPrintf`, `Com_Error`, `Com_SetLastError`, `Q_ErrorString` | route through `q2pt_host_t.log`; errors become `q2pt_result_t` returns |
| Console commands | `Cmd_*`, `cmd_optarg`, `Prompt_AddMatch` | library mode registers nothing; commands stay in the client glue |
| Cvars | `Cvar_*`, `cvar_pt_particle_emissive` | a q2pt settings struct; the client maps its cvars onto it each frame |
| File system | `FS_*`, `fs_game`, `COM_FilePath`, `Com_AddConfigFile` | `q2pt_host_t.load_file`; map config files stay in the client |
| Memory | `Z_*`, `Hunk_*` | a small q2pt allocator over malloc; the client build keeps the engine's zones |
| Strings and maths | `Q_*`, `va`, `COM_Parse`, `Com_HashString`, `Vector*`, `AngleVectors`, `MakeNormalVectors`, `RadiusFromBounds`, `ClearBounds`, `SetupRotationMatrix`, `bytedirs` | compile `shared/shared.c` and `common/math.c` into q2pt; they have no engine state |
| BSP | `BSP_*` | replaced by `q2pt_set_world`; light lists without PVS clusters (one list, then a grid) |
| Images | `IMG_*`, `r_images`, `r_numImages`, `d_8to24table`, `load_img` | replaced by `q2pt_material_t` images supplied by the host |
| Models | `MOD_*`, `r_models`, `R_ComputeIQMTransforms` | replaced by `q2pt_set_instances` meshes |
| Client and view state | `cl`, `cls`, `cl_*`, `CL_PrepRefresh`, `V_CalcFov`, `scr_viewsize`, `sv_paused`, `uis`, `vid`, `info_hand`, `get_sdl_window` | replaced by `q2pt_set_camera` and the create info; the gun, HUD and window stay in the client |
| Free camera input | `Key_*`, `m_*`, `sensitivity`, `autosens_*` | `freecam.c` stays in the client glue, outside the library |
| 2D drawing and the refresh interface | `R_*` pointers, `SCR_*`, `r_config`, `R_*Debug*`, `registration_sequence` | the client glue keeps the `R_*` interface; library mode has no 2D drawing |

## Every symbol, with the files that use it

| Symbol | Used in |
|---|---|
| `AngleVectors` | cameras freecam matrix |
| `BSP_ClusterVis` | main |
| `BSP_Free` | main |
| `BSP_GetPvs2` | bsp_mesh |
| `BSP_GetPvs` | bsp_mesh vertex_buffer |
| `BSP_Load` | main |
| `BSP_PointLeaf` | bsp_mesh main transparency |
| `BSP_SavePatchedPVS` | bsp_mesh |
| `CL_PrepRefresh` | material |
| `COM_FilePath` | models |
| `COM_Parse` | fog |
| `ClearBounds` | models |
| `Cmd_AddCommand` | main |
| `Cmd_Argc` | material |
| `Cmd_Argv` | material |
| `Cmd_Option_c` | fog |
| `Cmd_ParseOptions` | fog |
| `Cmd_PrintHelp` | fog |
| `Cmd_PrintUsage` | fog |
| `Cmd_Register` | cameras fog material |
| `Cmd_RemoveCommand` | cameras fog main material |
| `Com_AddConfigFile` | main |
| `Com_Error` | bsp_mesh main material models textures |
| `Com_HashString` | material |
| `Com_LPrintf` | bsp_mesh cameras draw fog main material path_tracer precomputed_sky profiler textures vertex_buffer vk_util |
| `Com_SetLastError` | models |
| `Cvar_ClampInteger` | main vertex_buffer |
| `Cvar_ClampValue` | freecam matrix |
| `Cvar_Get` | bloom debug fsr god_rays main path_tracer physical_sky tone_mapping transparency vertex_buffer |
| `Cvar_Set` | main |
| `Cvar_SetByVar` | freecam main physical_sky |
| `Cvar_SetInteger` | main vertex_buffer |
| `Cvar_SetValue` | physical_sky |
| `FS_CloseFile` | material |
| `FS_FPrintf` | material |
| `FS_LastModified` | textures |
| `FS_Length` | material |
| `FS_ListFiles` | material |
| `FS_LoadFileEx` | bsp_mesh cameras main material precomputed_sky textures |
| `FS_NormalizePathBuffer` | bsp_mesh main models |
| `FS_OpenFile` | material |
| `FS_Read` | material |
| `Hunk_Alloc` | models |
| `Hunk_Begin` | models |
| `Hunk_End` | models |
| `Hunk_Free` | main models |
| `Hunk_TryAlloc` | models |
| `IMG_Clone` | textures |
| `IMG_Find` | main material physical_sky |
| `IMG_FindExisting` | textures |
| `IMG_ForHandle` | draw main |
| `IMG_FreeAll` | main |
| `IMG_FreeUnused` | main |
| `IMG_GetDimensions` | material |
| `IMG_GetPalette` | main |
| `IMG_Init` | main |
| `IMG_Load` | main material textures |
| `IMG_ReadPixels` | main |
| `IMG_ReadPixelsHDR` | main |
| `IMG_Shutdown` | main |
| `IMG_Unload` | main |
| `Key_GetBindingForKey` | freecam |
| `Key_IsDown` | freecam |
| `MOD_ForHandle` | main transparency |
| `MOD_FreeUnused` | main |
| `MOD_Init` | main |
| `MOD_LoadIQM` | main |
| `MOD_LoadIQM_Base` | models |
| `MOD_LoadMD2` | main |
| `MOD_LoadMD3` | main |
| `MOD_Reference` | main |
| `MOD_Shutdown` | main |
| `MOD_ValidateMD2` | models |
| `MOD_ValidateMD3` | models |
| `MOD_ValidateMD3Mesh` | models |
| `MakeNormalVectors` | transparency |
| `Prompt_AddMatch` | main material |
| `Q_ErrorString` | main material |
| `Q_atoi` | bsp_mesh material |
| `Q_concat_array` | bsp_mesh main material |
| `Q_memccpy` | models |
| `Q_rand` | bsp_mesh shadow_map |
| `Q_snprintf` | bsp_mesh cameras main material models precomputed_sky vertex_buffer vk_util |
| `Q_strcasecmp` | fog main material |
| `Q_strlcat` | material |
| `Q_strlcpy` | fog material textures |
| `R_AddDebugText_` | main |
| `R_AddDebugText_Lines` | debug |
| `R_AddDecal` | main |
| `R_BeginFrame` | main |
| `R_BeginRegistration` | main |
| `R_ClampScale` | profiler tone_mapping |
| `R_ClearColor` | main |
| `R_ComputeIQMTransforms` | main |
| `R_DiscardRawPic` | main |
| `R_DrawChar` | main |
| `R_DrawFill32` | main |
| `R_DrawFill8` | main |
| `R_DrawKeepAspectPic` | main |
| `R_DrawPic` | main |
| `R_DrawStretchPic` | draw main |
| `R_DrawStretchRaw` | main |
| `R_DrawString` | main profiler tone_mapping |
| `R_EndFrame` | main |
| `R_EndRegistration` | main |
| `R_ExpireDebugLines` | main |
| `R_Init` | main |
| `R_InterceptKey` | main |
| `R_IsHDR` | main |
| `R_LightPoint` | main |
| `R_ModeChanged` | main |
| `R_RegisterImage` | profiler tone_mapping |
| `R_RegisterRawImage` | draw |
| `R_RenderFrame` | main |
| `R_SetAlpha` | main |
| `R_SetAlphaScale` | main |
| `R_SetClipRect` | main |
| `R_SetColor` | main |
| `R_SetScale` | main profiler tone_mapping |
| `R_SetSky` | main |
| `R_Shutdown` | main |
| `R_SupportsDebugLines` | main |
| `R_TileClear` | main |
| `R_UnregisterImage` | draw |
| `R_UpdateRawPic` | main |
| `RadiusFromBounds` | models |
| `SCR_DrawStringEx` | main |
| `SCR_GetFont` | main |
| `SCR_SetHudAlpha` | main |
| `SetupRotationMatrix` | main |
| `Sys_Milliseconds` | bloom main physical_sky |
| `V_CalcFov` | matrix |
| `VectorNormalize2` | bsp_mesh main precomputed_sky |
| `VectorNormalize` | bsp_mesh main models physical_sky shadow_map transparency |
| `Z_Free` | bsp_mesh buddy_allocator cameras device_memory_allocator main material precomputed_sky profiler textures |
| `Z_Freep` | main transparency vertex_buffer |
| `Z_Malloc` | bsp_mesh draw main profiler textures |
| `Z_Mallocz` | bsp_mesh buddy_allocator device_memory_allocator main transparency vertex_buffer |
| `Z_Realloc` | bsp_mesh |
| `Z_TagMalloc` | main material textures |
| `autosens_x` | freecam |
| `autosens_y` | freecam |
| `bytedirs` | models |
| `cl` | freecam main physical_sky |
| `cl_adjustfov` | matrix |
| `cl_gunfov` | matrix |
| `cl_paused` | freecam main |
| `cl_player_model` | freecam main path_tracer |
| `cls` | main |
| `cmd_optarg` | fog |
| `cvar_pt_particle_emissive` | transparency |
| `d_8to24table` | draw transparency |
| `fs_game` | material |
| `get_sdl_window` | main |
| `info_hand` | main matrix |
| `load_img` | textures |
| `m_accel` | freecam |
| `m_autosens` | freecam |
| `m_invert` | freecam |
| `m_pitch` | freecam |
| `m_yaw` | freecam |
| `r_config` | draw main |
| `r_debug_lines_active` | debug |
| `r_debug_lines_free` | debug |
| `r_images` | draw main material physical_sky textures transparency vertex_buffer |
| `r_models` | main models vertex_buffer |
| `r_numImages` | textures |
| `registration_sequence` | main material models textures |
| `scr_viewsize` | main |
| `sensitivity` | freecam |
| `stbi_image_free` | textures |
| `stbi_load_16_from_memory` | textures |
| `sv_paused` | freecam main |
| `uis` | main |
| `va` | debug draw freecam main path_tracer physical_sky textures uniform_buffer vertex_buffer |
| `vid` | freecam main |
