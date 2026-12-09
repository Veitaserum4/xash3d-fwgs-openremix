/*
perflog.h - frame time log, for finding what slows the game down
Copyright (C) 2026 XashOpenremix contributors

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

#ifndef PERFLOG_H
#define PERFLOG_H

// parts of a frame, timed on the main thread; nested ones are part of their parent's time too
typedef enum
{
	PERF_INPUT = 0,
	PERF_SERVER,
	PERF_CLIENT_BEGIN, // Host_ClientBegin: the user command, the game's CL_CreateMove and prediction
	PERF_CLIENT_DLL,   // the game's HUD_Frame
	PERF_PACKETS,      // reading the server's messages
	PERF_PREDICT,
	PERF_ENTITIES,     // CL_EmitEntities: everything below up to scene
	PERF_PHYSICS,      //   Box3D step
	PERF_TEMPENTS,     //   the game's HUD_TempEntUpdate and the temp entities
	PERF_BEGIN_FRAME,  // ref R_BeginFrame
	PERF_CALC_REFDEF,  // the game's V_CalcRefdef
	PERF_SCENE,        // ref GL_RenderFrame: the 3D view (and the game's studio model drawing)
	PERF_R_WORLD,      //   the parts the renderer times (ref_perf_part_t)
	PERF_R_STUDIO,
	PERF_R_STUDIO_SKIN,
	PERF_R_STUDIO_SUBMIT,
	PERF_R_SPRITES,
	PERF_R_EFFECTS,
	PERF_R_LIGHTS,
	PERF_R_PARTICLES,
	PERF_HUD,          // the game's HUD and VGUI
	PERF_PRESENT,      // ref R_EndFrame: submitting and presenting, waiting on the GPU
	PERF_SOUND,        // SND_UpdateSound: everything below
	PERF_SOUND_RT,     //   Steam Audio: direct paths, sources, waiting for the reflection thread
	PERF_SOUND_COMMIT, //     the scene and simulator commit (doors moving, sources added)
	PERF_SOUND_DIRECT, //     occlusion rays, on the main thread
	PERF_SOUND_MIX,    //   mixing
	PERF_SOUND_EXTRA,  // more mixing while the 2D is drawn (S_ExtraUpdate)
	PERF_SECTIONS
} perf_section_t;

// what there was, sampled once a frame
typedef enum
{
	PERF_N_ENTITIES = 0, // in the last packet
	PERF_N_VISIBLE,      // given to the renderer
	PERF_N_TEMPENTS,
	PERF_N_PARTICLES,
	PERF_N_DLIGHTS,
	PERF_N_PHYS_BODIES,  // debris and shells
	PERF_N_PHYS_AWAKE,   // bodies of every kind
	PERF_N_RAGDOLLS,
	PERF_N_CHANNELS,     // sounds playing
	PERF_N_RT_SOURCES,   // sounds Steam Audio simulates
	PERF_N_RT_REFL_MS,   // the reflection thread's last run
	PERF_N_RT_REVERBS,   // sounds whose reverb is convolved (s_rt_reverb_sources)
	PERF_N_NET_IN,       // bytes this frame (summed over a second)
	PERF_N_NET_OUT,
	PERF_N_PLAYERS,
	PERF_N_MODELS,       // from the renderer (ref_perf_counter_t)
	PERF_N_MESHES,
	PERF_N_NEW_MESHES,
	PERF_COUNTERS
} perf_counter_t;

extern qboolean perf_active;

void Perf_Init( void );
void Perf_Shutdown( void );

static inline double Perf_Start( void )
{
	return perf_active ? Platform_DoubleTime() : 0.0;
}

void Perf_Stop( perf_section_t section, double start );
void Perf_Count( perf_counter_t counter, int value );
void Perf_Add( perf_counter_t counter, int amount );
void Perf_BeginFrame( void ); // a frame's work starts
void Perf_EndFrame( void );   // after everything a frame does, before it sleeps

#endif // PERFLOG_H
