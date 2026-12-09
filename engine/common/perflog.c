/*
perflog.c - frame time log, for finding what slows the game down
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

#include <time.h>
#include "common.h"
#include "perflog.h"

/*
perf_log 1 appends to perflog.txt in the game's folder: a line a second with the frame rate,
how long each part of a frame took (average and worst, in ms) and how much of everything
there was (most in that second); and a line for each slow frame (over perf_log_spike ms),
with that frame's own times. Lines start with the time of day, to match what was seen.
*/

static CVAR_DEFINE_AUTO( perf_log, "0", FCVAR_ARCHIVE, "log frame times and what took them to perflog.txt in the game folder, once a second and for each slow frame" );
static CVAR_DEFINE_AUTO( perf_log_spike, "40", FCVAR_ARCHIVE, "perf_log: frames slower than this many ms get a line of their own" );

qboolean perf_active;

static const char *perf_section_names[PERF_SECTIONS] =
{
	"input", "server", "cl_begin", "cl_dll", "packets", "predict", "entities", "physics", "tempents",
	"begin", "refdef", "scene", "r_world", "r_studio", "r_skin", "r_submit", "r_sprites", "r_effects", "r_lights", "r_particles", "hud", "present", "sound", "sound_rt", "sound_commit", "sound_direct", "sound_mix", "sound_extra",
};

// the parts that aren't inside another: what they leave of a frame's work is "other"
static const qboolean perf_section_top[PERF_SECTIONS] =
{
	[PERF_INPUT] = true, [PERF_SERVER] = true, [PERF_CLIENT_BEGIN] = true, [PERF_CLIENT_DLL] = true,
	[PERF_PACKETS] = true, [PERF_PREDICT] = true, [PERF_ENTITIES] = true, [PERF_BEGIN_FRAME] = true,
	[PERF_CALC_REFDEF] = true, [PERF_SCENE] = true, [PERF_HUD] = true, [PERF_PRESENT] = true,
	[PERF_SOUND] = true, [PERF_SOUND_EXTRA] = true,
};

static const struct
{
	const char *name;
	qboolean    sum; // a total over the second, not the most at once
} perf_counter_info[PERF_COUNTERS] =
{
	{ "ents" }, { "visible" }, { "tempents" }, { "particles" }, { "dlights" },
	{ "phys" }, { "awake" }, { "ragdolls" }, { "sounds" }, { "rt_sources" }, { "rt_refl_ms" }, { "rt_reverbs" },
	{ "net_in_B", true }, { "net_out_B", true }, { "players" },
	{ "models" }, { "meshes" }, { "new_meshes", true },
};

static struct
{
	file_t *file;

	// this frame
	double  frame[PERF_SECTIONS];
	int     count[PERF_COUNTERS];
	double  last_end;
	double  frame_start;

	// this second
	double  second_start;
	int     frames;
	double  interval_sum, interval_max;
	double  work_sum, work_max;
	double  sum[PERF_SECTIONS], max[PERF_SECTIONS];
	double  other_sum, other_max;
	int     counters[PERF_COUNTERS];
	int     spikes;
	int     spikes_dropped;
} perf;

static void Perf_TimeOfDay( char *out, size_t size )
{
	const time_t now = time( NULL );
	const struct tm *t = localtime( &now );

	if( !t || !strftime( out, size, "%H:%M:%S", t ))
		Q_strncpy( out, "--:--:--", size );
}

static void Perf_Open( void )
{
	char when[64];
	const time_t now = time( NULL );
	const struct tm *t = localtime( &now );

	perf.file = FS_Open( "perflog.txt", "a", true );
	if( !perf.file )
	{
		Con_Printf( S_ERROR "perf_log: can't write perflog.txt\n" );
		Cvar_DirectSet( &perf_log, "0" );
		return;
	}

	if( !t || !strftime( when, sizeof( when ), "%Y-%m-%d %H:%M:%S", t ))
		Q_strncpy( when, "unknown time", sizeof( when ));

	FS_Printf( perf.file, "\n==== perf_log started %s, game %s, renderer %s, spikes over %g ms\n", when, GI->gamefolder,
		Cvar_VariableString( "r_refdll_loaded" ), perf_log_spike.value );
	FS_Printf( perf.file, "==== per second: fps, frame = time between frames (avg/max ms), work = time spent on a frame (avg/max), then each part's avg/max ms, then the most of everything (net: bytes in the second)\n" );
	FS_Printf( perf.file, "==== parts: input server cl_begin cl_dll packets predict entities(physics tempents) begin refdef scene(r_world r_studio(r_skin r_submit) r_sprites r_effects r_lights r_particles); r_effects is the game's own 3D triangles, r_particles beams, particles and tracers hud present sound(sound_rt(sound_commit sound_direct) sound_mix) sound_extra, other = the rest of the work (2D, console, menus); scene is the renderer and the game's model drawing, present is waiting on the GPU\n" );
	FS_Flush( perf.file );

	Con_Printf( "perf_log: writing to perflog.txt\n" );
	memset( perf.sum, 0, sizeof( perf.sum ));
	memset( perf.max, 0, sizeof( perf.max ));
	memset( perf.counters, 0, sizeof( perf.counters ));
	perf.spikes = perf.spikes_dropped = 0;
	perf.second_start = perf.last_end = Platform_DoubleTime();
	perf.other_sum = perf.other_max = 0.0;
	perf.frames = 0;
	perf.interval_sum = perf.interval_max = perf.work_sum = perf.work_max = 0.0;
}

static void Perf_Close( void )
{
	if( !perf.file )
		return;

	FS_Printf( perf.file, "==== perf_log stopped\n" );
	FS_Close( perf.file );
	perf.file = NULL;
}

void Perf_Stop( perf_section_t section, double start )
{
	if( start <= 0.0 || section < 0 || section >= PERF_SECTIONS )
		return;

	perf.frame[section] += Platform_DoubleTime() - start;
}

void Perf_Count( perf_counter_t counter, int value )
{
	if( perf_active && counter >= 0 && counter < PERF_COUNTERS )
		perf.count[counter] = value;
}

void Perf_Add( perf_counter_t counter, int amount )
{
	if( perf_active && counter >= 0 && counter < PERF_COUNTERS )
		perf.count[counter] += amount;
}

static void Perf_WriteSecond( double now )
{
	char line[2048], when[16];
	size_t len = 0;

	if( !perf.frames )
		return;

	Perf_TimeOfDay( when, sizeof( when ));

	len += Q_snprintf( line + len, sizeof( line ) - len, "%s fps %4.0f | frame %5.1f/%6.1f | work %5.1f/%6.1f |", when,
		perf.frames / ( now - perf.second_start ), perf.interval_sum * 1000.0 / perf.frames, perf.interval_max * 1000.0,
		perf.work_sum * 1000.0 / perf.frames, perf.work_max * 1000.0 );

	for( int i = 0; i < PERF_SECTIONS && len < sizeof( line ); i++ )
	{
		const double avg = perf.sum[i] * 1000.0 / perf.frames, max = perf.max[i] * 1000.0;

		if( max < 0.05 )
			continue; // nothing there
		len += Q_snprintf( line + len, sizeof( line ) - len, " %s %.1f/%.1f", perf_section_names[i], avg, max );
	}

	len += Q_snprintf( line + len, sizeof( line ) - len, " other %.1f/%.1f |", perf.other_sum * 1000.0 / perf.frames, perf.other_max * 1000.0 );
	for( int i = 0; i < PERF_COUNTERS && len < sizeof( line ); i++ )
		len += Q_snprintf( line + len, sizeof( line ) - len, " %s %d", perf_counter_info[i].name, perf.counters[i] );

	if( perf.spikes_dropped )
		len += Q_snprintf( line + len, sizeof( line ) - len, " | %d more slow frames not listed", perf.spikes_dropped );

	FS_Printf( perf.file, "%s\n", line );
	FS_Flush( perf.file );
}

static void Perf_WriteSpike( double interval, double work, double other )
{
	char line[1536], when[16];
	size_t len = 0;

	Perf_TimeOfDay( when, sizeof( when ));

	len += Q_snprintf( line + len, sizeof( line ) - len, "%s   SLOW frame %.1f ms (work %.1f):", when, interval * 1000.0, work * 1000.0 );

	for( int i = 0; i < PERF_SECTIONS && len < sizeof( line ); i++ )
	{
		if( perf.frame[i] * 1000.0 < 0.05 )
			continue;
		len += Q_snprintf( line + len, sizeof( line ) - len, " %s %.1f", perf_section_names[i], perf.frame[i] * 1000.0 );
	}

	len += Q_snprintf( line + len, sizeof( line ) - len, " other %.1f |", other * 1000.0 );
	for( int i = 0; i < PERF_COUNTERS && len < sizeof( line ); i++ )
		len += Q_snprintf( line + len, sizeof( line ) - len, " %s %d", perf_counter_info[i].name, perf.count[i] );

	FS_Printf( perf.file, "%s\n", line );
}

void Perf_EndFrame( void )
{
	const qboolean want = perf_log.value != 0.0f;

	if( want && !perf.file )
		Perf_Open();
	else if( !want && perf.file )
		Perf_Close();

	const qboolean was_active = perf_active;
	perf_active = perf.file != NULL;

	if( !was_active )
	{
		// the first timed frame starts now
		memset( perf.frame, 0, sizeof( perf.frame ));
		perf.frame_start = perf.last_end = Platform_DoubleTime();
		return;
	}

	const double now = Platform_DoubleTime();
	const double interval = now - perf.last_end; // with the sleep before this frame
	const double work = now - perf.frame_start;  // set by the caller's start of frame

	perf.last_end = now;
	perf.frames++;
	perf.interval_sum += interval;
	perf.interval_max = Q_max( perf.interval_max, interval );
	perf.work_sum += work;
	perf.work_max = Q_max( perf.work_max, work );

	double other = work;
	for( int i = 0; i < PERF_SECTIONS; i++ )
	{
		perf.sum[i] += perf.frame[i];
		perf.max[i] = Q_max( perf.max[i], perf.frame[i] );
		if( perf_section_top[i] )
			other -= perf.frame[i];
	}
	other = Q_max( 0.0, other );
	perf.other_sum += other;
	perf.other_max = Q_max( perf.other_max, other );

	for( int i = 0; i < PERF_COUNTERS; i++ )
	{
		if( perf_counter_info[i].sum )
			perf.counters[i] += perf.count[i];
		else perf.counters[i] = Q_max( perf.counters[i], perf.count[i] );
	}

	if( interval * 1000.0 > perf_log_spike.value && perf.frames > 1 )
	{
		if( perf.spikes < 5 )
		{
			Perf_WriteSpike( interval, work, other );
			perf.spikes++;
		}
		else perf.spikes_dropped++;
	}

	if( now - perf.second_start >= 1.0 )
	{
		Perf_WriteSecond( now );

		perf.second_start = now;
		perf.frames = 0;
		perf.interval_sum = perf.interval_max = perf.work_sum = perf.work_max = 0.0;
		perf.other_sum = perf.other_max = 0.0;
		memset( perf.sum, 0, sizeof( perf.sum ));
		memset( perf.max, 0, sizeof( perf.max ));
		memset( perf.counters, 0, sizeof( perf.counters ));
		perf.spikes = perf.spikes_dropped = 0;
	}

	memset( perf.frame, 0, sizeof( perf.frame ));
	memset( perf.count, 0, sizeof( perf.count ));
}

// a frame begins: its work is timed from here
void Perf_BeginFrame( void )
{
	if( perf_active )
		perf.frame_start = Platform_DoubleTime();
}

void Perf_Init( void )
{
	Cvar_RegisterVariable( &perf_log );
	Cvar_RegisterVariable( &perf_log_spike );
}

void Perf_Shutdown( void )
{
	Perf_Close();
	perf_active = false;
}
