/*
s_steamaudio.c - ray-traced audio through Steam Audio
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

/*
The map's brushes become a Steam Audio scene: the world as one mesh, every brush model (*N)
as a sub-scene placed where its entity is, so doors occlude while closed. Each texture's
acoustic material comes from the game's sound/materials.txt, the table footsteps use.

Every positioned sound gets a Steam Audio source. Each frame, on the main thread, a direct
simulation finds how much of it is occluded and what passes through the walls between; a
worker thread ray-traces its reflections, the room's reverb, a few times a second.

The mixer renders channels in blocks of S_RT_FRAME_SIZE. A positioned channel is mixed
alone, at the GoldSrc distance gain the game was balanced for, and goes through occlusion
and transmission filters, then HRTF, into the block; its reflections go into one mixer
whose ambisonic output is decoded binaurally once per block. The listener's own sounds
(weapons, footsteps) stay dry and centred as before, but the room reflects them too.

Steam Audio is loaded at runtime: without libphonon the engine mixes as GoldSrc did.
*/

#include "common.h"
#include "sound.h"
#include "client.h"
#include "library.h"
#include "s_steamaudio.h"
#include "perflog.h"

#if XASH_STEAMAUDIO

#if XASH_SDL == 3
#include <SDL3/SDL.h>
typedef SDL_Mutex s_rt_mutex_t;
typedef SDL_AtomicInt s_rt_atomic_t;
#define S_RT_TryLock( m ) SDL_TryLockMutex( m )
#define S_RT_AtomicGet( a ) SDL_GetAtomicInt( a )
#define S_RT_AtomicSet( a, v ) SDL_SetAtomicInt( a, v )
#define S_RT_AtomicAdd( a, v ) SDL_AddAtomicInt( a, v )
#define S_RT_NumCPUs() SDL_GetNumLogicalCPUCores()
#else
#include <SDL.h>
typedef SDL_mutex s_rt_mutex_t;
typedef SDL_atomic_t s_rt_atomic_t;
#define S_RT_TryLock( m ) ( SDL_TryLockMutex( m ) == 0 )
#define S_RT_AtomicGet( a ) SDL_AtomicGet( a )
#define S_RT_AtomicSet( a, v ) SDL_AtomicSet( a, v )
#define S_RT_AtomicAdd( a, v ) SDL_AtomicAdd( a, v )
#define S_RT_NumCPUs() SDL_GetCPUCount()
#endif

#include "phonon.h"
#include "s_steamaudio_funcs.h"

#if XASH_WIN32
#define RT_LIBRARY_NAME "phonon.dll"
#else
#define RT_LIBRARY_NAME "libphonon.so"
#endif

#define RT_SAMPLE_RATE       SOUND_DMA_SPEED
#define RT_UNITS_TO_METERS   0.0254f // 1 unit = 1 inch, as the renderer's sceneScale
#define RT_MAX_SOURCES       64      // sources simulated at once; more are heard with HRTF only
#define RT_MAX_RAYS          8192
#define RT_MAX_DURATION      2.0f    // longest impulse response, seconds
#define RT_AMBI_ORDER        1
#define RT_AMBI_CHANNELS     (( RT_AMBI_ORDER + 1 ) * ( RT_AMBI_ORDER + 1 ))
#define RT_OCCLUSION_RADIUS  ( 12.0f * RT_UNITS_TO_METERS ) // a sound's size for volumetric occlusion
#define RT_OCCLUSION_SAMPLES 16
#define RT_REFLECTION_PERIOD 50      // milliseconds between reflection simulations
#define RT_MAX_TEXTURES      1024    // texture to material cache
#define RT_TEXNAME_MAX       13      // CBTEXTURENAMEMAX: materials.txt names compare this far, less one

static CVAR_DEFINE_AUTO( s_rt, "1", FCVAR_ARCHIVE|FCVAR_FILTERABLE, "ray-traced audio through Steam Audio" );
static CVAR_DEFINE_AUTO( s_rt_hrtf, "1", FCVAR_ARCHIVE|FCVAR_FILTERABLE, "binaural (HRTF) 3D audio for headphones; 0 pans for speakers" );
static CVAR_DEFINE_AUTO( s_rt_reflections, "1", FCVAR_ARCHIVE|FCVAR_FILTERABLE, "ray-traced reflections and reverb in place of the map's room presets" );
static CVAR_DEFINE_AUTO( s_rt_occlusion, "1", FCVAR_ARCHIVE|FCVAR_FILTERABLE, "walls muffle the sounds behind them; thin and open materials let more through" );
static CVAR_DEFINE_AUTO( s_rt_quality, "1", FCVAR_ARCHIVE|FCVAR_FILTERABLE, "reflection quality: 0 low, 1 medium, 2 high" );
static CVAR_DEFINE_AUTO( s_rt_reverb_gain, "1", FCVAR_ARCHIVE|FCVAR_FILTERABLE, "level of the ray-traced reverb" );
static CVAR_DEFINE_AUTO( s_rt_reverb_lowcut, "25", FCVAR_ARCHIVE|FCVAR_FILTERABLE, "reverb high-pass in Hz, keeps gunfire from booming; 0 is off" );
static CVAR_DEFINE_AUTO( s_rt_reverb_sources, "8", FCVAR_ARCHIVE|FCVAR_FILTERABLE, "most sounds with their own ray-traced reverb at once, the loudest win (each costs a convolution); 0 is no limit" );
static CVAR_DEFINE_AUTO( s_rt_debug, "0", 0, "show what ray-traced audio is doing" );

static struct
{
	IPLint32 rays;
	IPLint32 bounces;
	IPLfloat32 duration;
} rt_quality[] =
{
	{ 2048, 8,  1.0f },
	{ 4096, 16, 1.5f },
	{ 8192, 32, 2.0f },
};

// sound/materials.txt types; the first is the default, as PM_FindTextureType's
static const struct
{
	char type;
	const char *name;
	IPLMaterial material; // absorption (low, mid, high), scattering, transmission (low, mid, high)
} rt_materials[] =
{
	{ 'C', "concrete", {{ 0.15f, 0.08f, 0.08f }, 0.05f, { 0.015f, 0.002f, 0.001f }}},
	{ 'M', "metal",    {{ 0.30f, 0.10f, 0.08f }, 0.05f, { 0.200f, 0.025f, 0.010f }}},
	{ 'D', "dirt",     {{ 0.60f, 0.70f, 0.80f }, 0.05f, { 0.031f, 0.012f, 0.008f }}},
	{ 'V', "vent",     {{ 0.35f, 0.12f, 0.08f }, 0.10f, { 0.300f, 0.100f, 0.050f }}},
	{ 'G', "grate",    {{ 0.10f, 0.10f, 0.10f }, 0.30f, { 0.900f, 0.800f, 0.700f }}},
	{ 'T', "tile",     {{ 0.08f, 0.03f, 0.03f }, 0.05f, { 0.060f, 0.044f, 0.011f }}},
	{ 'S', "slosh",    {{ 0.10f, 0.20f, 0.30f }, 0.05f, { 0.100f, 0.050f, 0.030f }}},
	{ 'W', "wood",     {{ 0.28f, 0.10f, 0.07f }, 0.05f, { 0.070f, 0.014f, 0.005f }}},
	{ 'P', "computer", {{ 0.20f, 0.12f, 0.10f }, 0.05f, { 0.100f, 0.040f, 0.020f }}},
	{ 'Y', "glass",    {{ 0.18f, 0.06f, 0.04f }, 0.05f, { 0.060f, 0.044f, 0.011f }}},
	{ 'F', "flesh",    {{ 0.24f, 0.69f, 0.73f }, 0.10f, { 0.020f, 0.005f, 0.003f }}},
	{ 'N', "snow",     {{ 0.45f, 0.75f, 0.90f }, 0.20f, { 0.020f, 0.005f, 0.003f }}},
};

#define RT_NUM_MATERIALS ARRAYSIZE( rt_materials )

typedef struct
{
	IPLSource           source;
	IPLDirectEffect     direct;
	IPLBinauralEffect   binaural;
	IPLReflectionEffect reflection;

	const sfx_t *sfx;     // what the effects last played: a new sound clears their tails
	s_rt_mode_t mode;
	qboolean    want_sim; // should be simulated
	qboolean    in_sim;   // added to the simulator and committed
	qboolean    have_direct;
	qboolean    buried; // no free point near the sound: heard unoccluded
	int         added_run; // reflection runs finished when it was added: it has none of its own before
	qboolean    ringing;   // its reverb still has a tail to play out after the sound stopped
	int         tail_blocks; // blocks of tail played, bounded by the longest impulse response
	uint        mixed_block; // the last block the channel itself was mixed in
	int         last_gain;   // its loudness when it was last mixed, to rank its tail
	qboolean    convolve;    // one of the loudest this block: its reverb is convolved
	IPLDirectEffectParams direct_params;
	IPLVector3  position;
} rt_chan_t;

typedef struct
{
	IPLScene      scene;
	IPLStaticMesh mesh;
} rt_bmodel_t;

typedef struct
{
	// what the scene has: changed only with the simulator locked, Embree applies it at once
	IPLInstancedMesh mesh;
	const model_t   *model;
	vec3_t           origin;
	vec3_t           angles;

	// where the entity is now, from the main thread
	const model_t   *want_model;
	vec3_t           want_origin;
	vec3_t           want_angles;
} rt_instance_t;

// what the reflection thread simulates next
typedef struct
{
	IPLCoordinateSpace3 listener;
	int        num_sources;
	IPLSource  sources[RT_MAX_SOURCES];
	IPLVector3 positions[RT_MAX_SOURCES];
	int        quality;
	qboolean   enabled;
} rt_snapshot_t;

static struct
{
	void    *lib;
	qboolean loaded;

#define X( ret, name, args ) ret ( IPLCALL *name ) args;
	STEAMAUDIO_FUNCS( X )
#undef X

	IPLContext      ctx;
	IPLAudioSettings audio;
	IPLHRTF         hrtf;
	IPLEmbreeDevice embree;
	IPLSceneType    scene_type;

	// mixing, on the main thread
	IPLReflectionMixer        mixer;
	IPLAmbisonicsDecodeEffect decode;
	IPLAudioBuffer in, refl_in, mono, stereo, ambi;
	float    accum[2][S_RT_FRAME_SIZE];

	// the reverb's high-pass: a 12 dB/octave Butterworth on each ear
	struct
	{
		float cutoff;
		float b0, b1, b2, a1, a2;
		float z1[2], z2[2];
	} lowcut;
	uint     block; // blocks rendered
	rt_chan_t *chans[MAX_CHANNELS];
	IPLCoordinateSpace3 listener;

	// the map
	const model_t *world;
	int            servercount;
	IPLSimulator   sim;
	IPLScene       scene;        // the top level: the world and brush entities, instanced
	IPLScene       world_scene;  // the world's own, built once: moving a door rebuilds only the top level
	IPLStaticMesh  world_mesh;
	IPLInstancedMesh world_instance;
	rt_bmodel_t    bmodels[MAX_MODELS]; // by submodel number, *N
	rt_instance_t *instances;
	int            num_instances;
	int            num_triangles;
	qboolean       scene_dirty;

	const texture_t *texture_cache[RT_MAX_TEXTURES];
	byte             texture_material[RT_MAX_TEXTURES];
	int              num_cached_textures;
	char           (*material_names)[RT_TEXNAME_MAX];
	char            *material_types;
	int              num_material_names;

	// the reflection thread
	SDL_Thread    *thread;
	s_rt_mutex_t  *sim_lock;  // held while a reflection simulation runs: commits wait for it
	s_rt_mutex_t  *snap_lock;
	s_rt_atomic_t  quit;
	rt_snapshot_t  snapshot;
	s_rt_atomic_t  refl_ir_size;   // impulse response length of the last finished simulation
	s_rt_atomic_t  refl_time_us;
	s_rt_atomic_t  refl_runs;
} rt;

static IPLVector3 RT_Point( const vec3_t v )
{
	// GoldSrc: X forward, Y left, Z up; Steam Audio: X right, Y up, -Z ahead
	IPLVector3 out = { -v[1] * RT_UNITS_TO_METERS, v[2] * RT_UNITS_TO_METERS, -v[0] * RT_UNITS_TO_METERS };
	return out;
}

static IPLVector3 RT_Direction( const vec3_t v )
{
	IPLVector3 out = { -v[1], v[2], -v[0] };
	return out;
}

static void IPLCALL RT_Log( IPLLogLevel level, const char *message )
{
	switch( level )
	{
	case IPL_LOGLEVEL_ERROR: Con_Printf( S_ERROR "Steam Audio: %s\n", message ); break;
	case IPL_LOGLEVEL_WARNING: Con_Printf( S_WARN "Steam Audio: %s\n", message ); break;
	default: Con_Reportf( "Steam Audio: %s\n", message ); break;
	}
}

/*
==============================================================================

MATERIALS

==============================================================================
*/
static qboolean RT_IsLetter( char c )
{
	return ( c >= 'a' && c <= 'z' ) || ( c >= 'A' && c <= 'Z' );
}

static void RT_LoadMaterialNames( void )
{
	fs_offset_t size;
	byte *file = FS_LoadFile( "sound/materials.txt", &size, false );
	char *data, token[MAX_TOKEN];
	int count = 0;

	rt.num_material_names = 0;
	if( !file )
		return;

	// each line: a type letter, then a texture name
	for( data = (char *)file; data && *data; )
	{
		const char *line = data;
		data = Q_strchr( data, '\n' );
		if( data ) data++;

		while( *line == ' ' || *line == '\t' ) line++;
		if( !RT_IsLetter( *line ))
			continue;
		count++;
	}

	rt.material_names = Mem_Calloc( sndpool, sizeof( *rt.material_names ) * Q_max( count, 1 ));
	rt.material_types = Mem_Calloc( sndpool, Q_max( count, 1 ));

	for( data = (char *)file; data && *data && rt.num_material_names < count; )
	{
		char *line = data, type;
		data = Q_strchr( data, '\n' );
		if( data ) *data++ = '\0';

		while( *line == ' ' || *line == '\t' ) line++;
		if( !RT_IsLetter( *line ))
			continue;

		type = Q_toupper( *line++ );
		if( !COM_ParseFile( line, token, sizeof( token )) || !token[0] )
			continue;

		Q_strncpy( rt.material_names[rt.num_material_names], token, RT_TEXNAME_MAX );
		rt.material_types[rt.num_material_names] = type;
		rt.num_material_names++;
	}

	Mem_Free( file );
}

static void RT_FreeMaterialNames( void )
{
	Mem_Free2( &rt.material_names );
	Mem_Free2( &rt.material_types );
	rt.num_material_names = 0;
	rt.num_cached_textures = 0;
}

// PM_FindTextureType's lookup, after PM_CatagorizeTextureType's prefixes
static int RT_MaterialForName( const char *name )
{
	char type = 'C';

	if(( name[0] == '-' || name[0] == '+' ) && name[1] )
		name += 2;
	if( name[0] == '{' || name[0] == '!' || name[0] == '~' || name[0] == ' ' )
		name++;

	for( int i = 0; i < rt.num_material_names; i++ )
	{
		if( !Q_strnicmp( name, rt.material_names[i], RT_TEXNAME_MAX - 1 ))
		{
			type = rt.material_types[i];
			break;
		}
	}

	for( int i = 0; i < RT_NUM_MATERIALS; i++ )
	{
		if( rt_materials[i].type == type )
			return i;
	}

	return 0;
}

static int RT_MaterialForTexture( const texture_t *texture )
{
	int i;

	if( !texture )
		return 0;

	for( i = 0; i < rt.num_cached_textures; i++ )
	{
		if( rt.texture_cache[i] == texture )
			return rt.texture_material[i];
	}

	int material = RT_MaterialForName( texture->name );

	if( rt.num_cached_textures < RT_MAX_TEXTURES )
	{
		rt.texture_cache[rt.num_cached_textures] = texture;
		rt.texture_material[rt.num_cached_textures] = material;
		rt.num_cached_textures++;
	}

	return material;
}

static void RT_Materials_f( void )
{
	if( !rt.world )
	{
		Con_Printf( "s_rt_materials: no map\n" );
		return;
	}

	for( int i = 0; i < rt.num_cached_textures; i++ )
		Con_Printf( "%-16s %s\n", rt.texture_cache[i]->name, rt_materials[rt.texture_material[i]].name );
	Con_Printf( "%i textures, %i names in sound/materials.txt\n", rt.num_cached_textures, rt.num_material_names );
}

/*
==============================================================================

SCENE

==============================================================================
*/
static qboolean RT_SurfaceIsSolid( const msurface_t *surf )
{
	// sky lets sound out; water is left out for now
	if( FBitSet( surf->flags, SURF_DRAWSKY|SURF_DRAWTURB ) || surf->numedges < 3 )
		return false;
	return true;
}

// a static mesh of a brush model's faces, in their model space
static qboolean RT_BuildMesh( const model_t *mod, IPLScene scene, IPLStaticMesh *out )
{
	int num_vertices = 0, num_triangles = 0;
	const msurface_t *surfaces = mod->surfaces + mod->firstmodelsurface;

	for( int i = 0; i < mod->nummodelsurfaces; i++ )
	{
		if( !RT_SurfaceIsSolid( &surfaces[i] ))
			continue;
		num_vertices += surfaces[i].numedges;
		num_triangles += surfaces[i].numedges - 2;
	}

	if( !num_triangles )
		return false;

	IPLVector3 *vertices = Mem_Malloc( sndpool, sizeof( *vertices ) * num_vertices );
	IPLTriangle *triangles = Mem_Malloc( sndpool, sizeof( *triangles ) * num_triangles );
	IPLint32 *materials = Mem_Malloc( sndpool, sizeof( *materials ) * num_triangles );
	IPLMaterial table[RT_NUM_MATERIALS];
	int v = 0, t = 0;

	for( int i = 0; i < RT_NUM_MATERIALS; i++ )
		table[i] = rt_materials[i].material;

	for( int i = 0; i < mod->nummodelsurfaces; i++ )
	{
		const msurface_t *surf = &surfaces[i];

		if( !RT_SurfaceIsSolid( surf ))
			continue;

		const int first = v;
		const int material = RT_MaterialForTexture( surf->texinfo ? surf->texinfo->texture : NULL );

		for( int j = 0; j < surf->numedges; j++ )
		{
			vec3_t pos;
			Mod_SurfaceVertex( mod, surf, j, pos );
			vertices[v++] = RT_Point( pos );
		}

		// a fan over the face's convex edge loop
		for( int j = 1; j < surf->numedges - 1; j++ )
		{
			triangles[t].indices[0] = first;
			triangles[t].indices[1] = first + j;
			triangles[t].indices[2] = first + j + 1;
			materials[t] = material;
			t++;
		}
	}

	IPLStaticMeshSettings settings =
	{
		.numVertices = num_vertices,
		.numTriangles = num_triangles,
		.numMaterials = RT_NUM_MATERIALS,
		.vertices = vertices,
		.triangles = triangles,
		.materialIndices = materials,
		.materials = table,
	};

	IPLerror err = rt.iplStaticMeshCreate( scene, &settings, out );

	Mem_Free( vertices );
	Mem_Free( triangles );
	Mem_Free( materials );

	if( err != IPL_STATUS_SUCCESS )
	{
		Con_Printf( S_ERROR "Steam Audio: couldn't make the mesh of %s (%d)\n", mod->name, err );
		*out = NULL;
		return false;
	}

	rt.iplStaticMeshAdd( *out, scene );
	rt.num_triangles += num_triangles;
	return true;
}

static IPLScene RT_CreateScene( void )
{
	IPLSceneSettings settings = { .type = rt.scene_type, .embreeDevice = rt.embree };
	IPLScene scene = NULL;

	if( rt.iplSceneCreate( rt.ctx, &settings, &scene ) != IPL_STATUS_SUCCESS )
		return NULL;
	return scene;
}

// where an entity puts its brush model, in Steam Audio's space
static IPLMatrix4x4 RT_EntityTransform( const vec3_t origin, const vec3_t angles )
{
	// C maps GoldSrc axes to Steam Audio's (see RT_Point); the rotation is C * R * C^T
	static const float C[3][3] = {{ 0, -1, 0 }, { 0, 0, 1 }, { -1, 0, 0 }};
	matrix4x4 m;
	float CR[3][3];
	IPLMatrix4x4 out;
	IPLVector3 t = RT_Point( origin );

	Matrix4x4_CreateFromEntity( m, angles, vec3_origin, 1.0f );

	for( int i = 0; i < 3; i++ )
		for( int j = 0; j < 3; j++ )
			CR[i][j] = C[i][0] * m[0][j] + C[i][1] * m[1][j] + C[i][2] * m[2][j];

	for( int i = 0; i < 3; i++ )
		for( int j = 0; j < 3; j++ )
			out.elements[i][j] = CR[i][0] * C[j][0] + CR[i][1] * C[j][1] + CR[i][2] * C[j][2];

	out.elements[0][3] = t.x;
	out.elements[1][3] = t.y;
	out.elements[2][3] = t.z;
	out.elements[3][0] = out.elements[3][1] = out.elements[3][2] = 0.0f;
	out.elements[3][3] = 1.0f;
	return out;
}

// brush entities: doors, platforms, walls that move or turn; only reads the client
static void RT_UpdateBrushEntities( void )
{
	for( int i = 1; i < rt.num_instances; i++ )
	{
		const cl_entity_t *ent = CL_GetEntityByIndex( i );
		rt_instance_t *inst = &rt.instances[i];
		const model_t *mod = ent ? ent->model : NULL;

		if( mod && mod->type == mod_brush && mod->name[0] == '*' && ent->curstate.solid != SOLID_NOT )
		{
			const int submodel = Q_atoi( mod->name + 1 );

			if( submodel <= 0 || submodel >= MAX_MODELS || !rt.bmodels[submodel].scene )
				mod = NULL;
		}
		else mod = NULL;

		// out of the packet the entity keeps its last place: a door out of sight still occludes
		if( ent && ent->curstate.messagenum != cl.parsecount )
		{
			if( !mod || mod != inst->want_model )
				inst->want_model = NULL;
			continue;
		}

		inst->want_model = mod;
		if( mod )
		{
			VectorCopy( ent->origin, inst->want_origin );
			VectorCopy( ent->angles, inst->want_angles );
		}
	}
}

// the brush entities into the scene: the reflection thread must not be tracing it
static void RT_ApplyBrushEntities( void )
{
	for( int i = 1; i < rt.num_instances; i++ )
	{
		rt_instance_t *inst = &rt.instances[i];
		const model_t *mod = inst->want_model;

		if( inst->mesh && inst->model != mod )
		{
			rt.iplInstancedMeshRemove( inst->mesh, rt.scene );
			rt.iplInstancedMeshRelease( &inst->mesh );
			inst->model = NULL;
			rt.scene_dirty = true;
		}

		if( !mod )
			continue;

		if( !inst->mesh )
		{
			const rt_bmodel_t *bmodel = &rt.bmodels[Q_atoi( mod->name + 1 )];
			IPLInstancedMeshSettings settings = { bmodel->scene, RT_EntityTransform( inst->want_origin, inst->want_angles ) };

			if( rt.iplInstancedMeshCreate( rt.scene, &settings, &inst->mesh ) != IPL_STATUS_SUCCESS )
			{
				inst->mesh = NULL;
				inst->want_model = NULL;
				continue;
			}

			rt.iplInstancedMeshAdd( inst->mesh, rt.scene );
			inst->model = mod;
			VectorCopy( inst->want_origin, inst->origin );
			VectorCopy( inst->want_angles, inst->angles );
			rt.scene_dirty = true;
		}
		else if( !VectorCompareEpsilon( inst->origin, inst->want_origin, 0.1f ) || !VectorCompareEpsilon( inst->angles, inst->want_angles, 0.1f ))
		{
			rt.iplInstancedMeshUpdateTransform( inst->mesh, rt.scene, RT_EntityTransform( inst->want_origin, inst->want_angles ));
			VectorCopy( inst->want_origin, inst->origin );
			VectorCopy( inst->want_angles, inst->angles );
			rt.scene_dirty = true;
		}
	}
}

static qboolean RT_BrushEntitiesChanged( void )
{
	for( int i = 1; i < rt.num_instances; i++ )
	{
		const rt_instance_t *inst = &rt.instances[i];

		if( inst->model != inst->want_model )
			return true;

		if( inst->mesh && ( !VectorCompareEpsilon( inst->origin, inst->want_origin, 0.1f ) || !VectorCompareEpsilon( inst->angles, inst->want_angles, 0.1f )))
			return true;
	}

	return false;
}

/*
==============================================================================

THE REFLECTION THREAD

==============================================================================
*/
static int SDLCALL RT_ReflectionThread( void *unused )
{
	static rt_snapshot_t snap;

	while( !S_RT_AtomicGet( &rt.quit ))
	{
		const Uint64 start = SDL_GetTicks();

		SDL_LockMutex( rt.snap_lock );
		snap = rt.snapshot;
		SDL_UnlockMutex( rt.snap_lock );

		if( snap.enabled && snap.num_sources > 0 )
		{
			const int q = bound( 0, snap.quality, ARRAYSIZE( rt_quality ) - 1 );
			IPLSimulationSharedInputs shared =
			{
				.listener = snap.listener,
				.numRays = rt_quality[q].rays,
				.numBounces = rt_quality[q].bounces,
				.duration = rt_quality[q].duration,
				.order = RT_AMBI_ORDER,
				.irradianceMinDistance = 1.0f,
			};

			SDL_LockMutex( rt.sim_lock );

			rt.iplSimulatorSetSharedInputs( rt.sim, IPL_SIMULATIONFLAGS_REFLECTIONS, &shared );

			for( int i = 0; i < snap.num_sources; i++ )
			{
				IPLSimulationInputs inputs = { 0 };

				inputs.flags = IPL_SIMULATIONFLAGS_REFLECTIONS;
				inputs.source.origin = snap.positions[i];
				inputs.source.ahead = snap.listener.ahead;
				inputs.source.up = snap.listener.up;
				inputs.source.right = snap.listener.right;
				inputs.reverbScale[0] = inputs.reverbScale[1] = inputs.reverbScale[2] = 1.0f;
				rt.iplSourceSetInputs( snap.sources[i], IPL_SIMULATIONFLAGS_REFLECTIONS, &inputs );
			}

			rt.iplSimulatorRunReflections( rt.sim );

			SDL_UnlockMutex( rt.sim_lock );

			S_RT_AtomicSet( &rt.refl_ir_size, (int)( rt_quality[q].duration * RT_SAMPLE_RATE ));
			S_RT_AtomicSet( &rt.refl_time_us, (int)(( SDL_GetTicks() - start ) * 1000 ));
			if( S_RT_AtomicAdd( &rt.refl_runs, 1 ) == 0 )
				Con_Reportf( "Steam Audio: first reflections, %i sources, %u ms\n", snap.num_sources, (uint)( SDL_GetTicks() - start ));
		}

		const Uint64 elapsed = SDL_GetTicks() - start;
		SDL_Delay( elapsed < RT_REFLECTION_PERIOD ? RT_REFLECTION_PERIOD - (Uint32)elapsed : 5 );
	}

	return 0;
}

/*
==============================================================================

CHANNELS

==============================================================================
*/
static rt_chan_t *RT_GetChannel( int index )
{
	rt_chan_t *rc = rt.chans[index];

	if( rc || !rt.sim )
		return rc;

	rc = Mem_Calloc( sndpool, sizeof( *rc ));

	IPLSourceSettings source_settings = { IPL_SIMULATIONFLAGS_DIRECT|IPL_SIMULATIONFLAGS_REFLECTIONS };
	IPLDirectEffectSettings direct_settings = { 1 };
	IPLBinauralEffectSettings binaural_settings = { rt.hrtf };
	IPLReflectionEffectSettings reflection_settings = { IPL_REFLECTIONEFFECTTYPE_CONVOLUTION, (IPLint32)( RT_MAX_DURATION * RT_SAMPLE_RATE ), RT_AMBI_CHANNELS };

	if( rt.iplSourceCreate( rt.sim, &source_settings, &rc->source ) != IPL_STATUS_SUCCESS
		|| rt.iplDirectEffectCreate( rt.ctx, &rt.audio, &direct_settings, &rc->direct ) != IPL_STATUS_SUCCESS
		|| rt.iplBinauralEffectCreate( rt.ctx, &rt.audio, &binaural_settings, &rc->binaural ) != IPL_STATUS_SUCCESS
		|| rt.iplReflectionEffectCreate( rt.ctx, &rt.audio, &reflection_settings, &rc->reflection ) != IPL_STATUS_SUCCESS )
	{
		Con_Printf( S_ERROR "Steam Audio: couldn't make a source\n" );
		if( rc->source ) rt.iplSourceRelease( &rc->source );
		if( rc->direct ) rt.iplDirectEffectRelease( &rc->direct );
		if( rc->binaural ) rt.iplBinauralEffectRelease( &rc->binaural );
		if( rc->reflection ) rt.iplReflectionEffectRelease( &rc->reflection );
		Mem_Free( rc );
		return NULL;
	}

	rt.chans[index] = rc;
	return rc;
}

// with the reflection thread stopped
static void RT_FreeChannels( void )
{
	for( int i = 0; i < MAX_CHANNELS; i++ )
	{
		rt_chan_t *rc = rt.chans[i];

		if( !rc )
			continue;

		if( rc->in_sim )
			rt.iplSourceRemove( rc->source, rt.sim );
		rt.iplSourceRelease( &rc->source );
		rt.iplDirectEffectRelease( &rc->direct );
		rt.iplBinauralEffectRelease( &rc->binaural );
		rt.iplReflectionEffectRelease( &rc->reflection );
		Mem_Free( rc );
		rt.chans[i] = NULL;
	}
}

// Where Steam Audio hears a channel from. GoldSrc plays a brush entity's sound at the centre of
// its brush, inside the faces it adds to the scene, and mappers bury speakers in walls; every
// ray from there is blocked and the sound goes quiet. The point moves out of solid towards the
// listener; one still buried returns false, to be heard unoccluded.
#define RT_UNSTICK_STEP     4.0f
#define RT_UNSTICK_DISTANCE 64.0f
#define RT_SOURCE_LIFT      12.0f // the occlusion sphere's radius, in units

static qboolean RT_SourcePosition( const channel_t *ch, vec3_t out )
{
	vec3_t dir;
	float dist;

	VectorCopy( ch->origin, out );
	VectorSubtract( snd.origin, out, dir );
	dist = VectorNormalizeLength( dir );
	if( dist < 1.0f )
		return true;

	// a brush entity: from where the line to the listener leaves its bounds
	const cl_entity_t *ent = ch->entnum > 0 ? CL_GetEntityByIndex( ch->entnum ) : NULL;

	if( ent && ent->model && ent->model->type == mod_brush && ent->curstate.messagenum == cl.parsecount )
	{
		float exit = dist;

		for( int k = 0; k < 3; k++ )
		{
			const float low = ent->origin[k] + ent->model->mins[k], high = ent->origin[k] + ent->model->maxs[k];

			if( dir[k] > 0.0f )
				exit = Q_min( exit, ( high - out[k] ) / dir[k] );
			else if( dir[k] < 0.0f )
				exit = Q_min( exit, ( low - out[k] ) / dir[k] );
		}

		exit = Q_min( Q_max( exit, 0.0f ) + 2.0f, dist );
		VectorMA( out, exit, dir, out );
		dist -= exit;
	}

	// out of the world's solid
	for( float moved = 0.0f; PM_CL_PointContents( out, NULL ) == CONTENTS_SOLID; moved += RT_UNSTICK_STEP )
	{
		if( moved >= RT_UNSTICK_DISTANCE || moved + RT_UNSTICK_STEP >= dist )
		{
			VectorCopy( ch->origin, out );
			return false;
		}
		VectorMA( out, RT_UNSTICK_STEP, dir, out );
	}

	// standing on a floor (monsters, items): half the occlusion sphere would be under it
	vec3_t below = { out[0], out[1], out[2] - RT_SOURCE_LIFT };
	vec3_t above = { out[0], out[1], out[2] + RT_SOURCE_LIFT };

	if( PM_CL_PointContents( below, NULL ) == CONTENTS_SOLID && PM_CL_PointContents( above, NULL ) != CONTENTS_SOLID )
		VectorCopy( above, out );

	return true;
}

static void RT_UpdateSources( void )
{
	int num_wanted = 0;

	for( int i = NUM_AMBIENTS; i < MAX_CHANNELS; i++ )
	{
		const channel_t *ch = &snd.channels[i];
		const s_rt_mode_t mode = ( i < snd.total_channels && ch->sfx ) ? S_RT_ChannelMode( ch ) : S_RT_NONE;
		const qboolean audible = mode != S_RT_NONE && ( ch->leftvol >= 8 || ch->rightvol >= 8 );
		rt_chan_t *rc = audible ? RT_GetChannel( i ) : rt.chans[i];

		if( !rc )
			continue;

		// a stopped sound keeps its place and its reflections until its reverb has died away
		rc->want_sim = ( audible || rc->ringing ) && num_wanted < RT_MAX_SOURCES;
		if( rc->want_sim )
			num_wanted++;

		if( !audible )
			continue;

		rc->mode = mode;
		if( mode == S_RT_SELF )
		{
			rc->position = rt.listener.origin;
			rc->buried = false;
		}
		else
		{
			vec3_t position;

			rc->buried = !RT_SourcePosition( ch, position );
			rc->position = RT_Point( position );
		}
	}
}

// sources in and out of the simulator, and moved brush entities: never while it simulates
static void RT_Commit( void )
{
	qboolean changed = rt.scene_dirty || RT_BrushEntitiesChanged();

	for( int i = 0; i < MAX_CHANNELS && !changed; i++ )
	{
		if( rt.chans[i] && rt.chans[i]->want_sim != rt.chans[i]->in_sim )
			changed = true;
	}

	if( !changed || !S_RT_TryLock( rt.sim_lock ))
		return;

	for( int i = 0; i < MAX_CHANNELS; i++ )
	{
		rt_chan_t *rc = rt.chans[i];

		if( !rc || rc->want_sim == rc->in_sim )
			continue;

		if( rc->want_sim )
			rt.iplSourceAdd( rc->source, rt.sim );
		else rt.iplSourceRemove( rc->source, rt.sim );

		rc->in_sim = rc->want_sim;
		rc->have_direct = false;
		if( !rc->in_sim )
			rc->ringing = false;
		rc->added_run = S_RT_AtomicGet( &rt.refl_runs );
	}

	RT_ApplyBrushEntities();

	if( rt.scene_dirty )
	{
		rt.iplSceneCommit( rt.scene );
		rt.scene_dirty = false;
	}

	rt.iplSimulatorCommit( rt.sim );
	SDL_UnlockMutex( rt.sim_lock );
}

static void RT_RunDirect( void )
{
	IPLSimulationSharedInputs shared = { .listener = rt.listener };

	if( !s_rt_occlusion.value )
	{
		for( int i = 0; i < MAX_CHANNELS; i++ )
		{
			if( rt.chans[i] )
				rt.chans[i]->have_direct = false;
		}
		return;
	}

	rt.iplSimulatorSetSharedInputs( rt.sim, IPL_SIMULATIONFLAGS_DIRECT, &shared );

	for( int i = 0; i < MAX_CHANNELS; i++ )
	{
		rt_chan_t *rc = rt.chans[i];
		IPLSimulationInputs inputs = { 0 };

		if( !rc || !rc->in_sim || rc->mode != S_RT_SPATIAL )
			continue;

		inputs.flags = IPL_SIMULATIONFLAGS_DIRECT;
		inputs.directFlags = IPL_DIRECTSIMULATIONFLAGS_OCCLUSION|IPL_DIRECTSIMULATIONFLAGS_TRANSMISSION|IPL_DIRECTSIMULATIONFLAGS_AIRABSORPTION;
		inputs.source.origin = rc->position;
		inputs.source.ahead = rt.listener.ahead;
		inputs.source.up = rt.listener.up;
		inputs.source.right = rt.listener.right;
		inputs.distanceAttenuationModel.type = IPL_DISTANCEATTENUATIONTYPE_DEFAULT;
		inputs.airAbsorptionModel.type = IPL_AIRABSORPTIONTYPE_DEFAULT;
		inputs.occlusionType = IPL_OCCLUSIONTYPE_VOLUMETRIC;
		inputs.occlusionRadius = RT_OCCLUSION_RADIUS;
		inputs.numOcclusionSamples = RT_OCCLUSION_SAMPLES;
		inputs.numTransmissionRays = 1;
		rt.iplSourceSetInputs( rc->source, IPL_SIMULATIONFLAGS_DIRECT, &inputs );
	}

	rt.iplSimulatorRunDirect( rt.sim );

	for( int i = 0; i < MAX_CHANNELS; i++ )
	{
		rt_chan_t *rc = rt.chans[i];
		IPLSimulationOutputs outputs;

		if( !rc || !rc->in_sim || rc->mode != S_RT_SPATIAL )
			continue;

		memset( &outputs, 0, sizeof( outputs ));
		rt.iplSourceGetOutputs( rc->source, IPL_SIMULATIONFLAGS_DIRECT, &outputs );
		rc->direct_params = outputs.direct;
		rc->have_direct = true;
	}
}

static void RT_PostSnapshot( void )
{
	SDL_LockMutex( rt.snap_lock );

	rt.snapshot.listener = rt.listener;
	rt.snapshot.quality = s_rt_quality.value;
	rt.snapshot.enabled = s_rt_reflections.value != 0.0f;
	rt.snapshot.num_sources = 0;

	for( int i = 0; i < MAX_CHANNELS && rt.snapshot.num_sources < RT_MAX_SOURCES; i++ )
	{
		const rt_chan_t *rc = rt.chans[i];

		if( !rc || !rc->in_sim )
			continue;

		rt.snapshot.sources[rt.snapshot.num_sources] = rc->source;
		rt.snapshot.positions[rt.snapshot.num_sources] = rc->position;
		rt.snapshot.num_sources++;
	}

	SDL_UnlockMutex( rt.snap_lock );
}

/*
==============================================================================

MAP

==============================================================================
*/
static void RT_FreeMap( void )
{
	if( rt.thread )
	{
		S_RT_AtomicSet( &rt.quit, 1 );
		SDL_WaitThread( rt.thread, NULL );
		rt.thread = NULL;
	}

	RT_FreeChannels();

	if( rt.instances )
	{
		for( int i = 0; i < rt.num_instances; i++ )
		{
			if( rt.instances[i].mesh )
			{
				rt.iplInstancedMeshRemove( rt.instances[i].mesh, rt.scene );
				rt.iplInstancedMeshRelease( &rt.instances[i].mesh );
			}
		}
		Mem_Free2( &rt.instances );
		rt.num_instances = 0;
	}

	for( int i = 0; i < MAX_MODELS; i++ )
	{
		if( rt.bmodels[i].mesh )
			rt.iplStaticMeshRelease( &rt.bmodels[i].mesh );
		if( rt.bmodels[i].scene )
			rt.iplSceneRelease( &rt.bmodels[i].scene );
	}
	memset( rt.bmodels, 0, sizeof( rt.bmodels ));

	if( rt.world_instance )
	{
		rt.iplInstancedMeshRemove( rt.world_instance, rt.scene );
		rt.iplInstancedMeshRelease( &rt.world_instance );
	}

	if( rt.world_mesh )
	{
		rt.iplStaticMeshRemove( rt.world_mesh, rt.world_scene );
		rt.iplStaticMeshRelease( &rt.world_mesh );
	}

	if( rt.world_scene )
		rt.iplSceneRelease( &rt.world_scene );

	if( rt.sim )
		rt.iplSimulatorRelease( &rt.sim );
	if( rt.scene )
		rt.iplSceneRelease( &rt.scene );

	if( rt.mixer )
		rt.iplReflectionMixerReset( rt.mixer );
	if( rt.decode )
		rt.iplAmbisonicsDecodeEffectReset( rt.decode );

	RT_FreeMaterialNames();
	memset( &rt.lowcut, 0, sizeof( rt.lowcut ));
	memset( &rt.snapshot, 0, sizeof( rt.snapshot ));
	S_RT_AtomicSet( &rt.refl_ir_size, 0 );
	S_RT_AtomicSet( &rt.refl_runs, 0 );
	rt.world = NULL;
	rt.num_triangles = 0;
	rt.scene_dirty = false;
}

static qboolean RT_BuildMap( void )
{
	const double start = Platform_DoubleTime();

	RT_LoadMaterialNames();

	rt.scene = RT_CreateScene();
	if( !rt.scene )
	{
		Con_Printf( S_ERROR "Steam Audio: couldn't make the scene\n" );
		return false;
	}

	// the world in a scene of its own, instanced: a door moving recommits the top level over
	// a few instances, not the world's every triangle (tens of ms on the main thread)
	rt.world_scene = RT_CreateScene();
	if( !rt.world_scene )
	{
		Con_Printf( S_ERROR "Steam Audio: couldn't make the scene\n" );
		return false;
	}

	if( RT_BuildMesh( cl.worldmodel, rt.world_scene, &rt.world_mesh ))
	{
		const vec3_t zero = { 0.0f, 0.0f, 0.0f };
		IPLInstancedMeshSettings settings = { rt.world_scene, RT_EntityTransform( zero, zero ) };

		rt.iplSceneCommit( rt.world_scene );
		if( rt.iplInstancedMeshCreate( rt.scene, &settings, &rt.world_instance ) == IPL_STATUS_SUCCESS )
			rt.iplInstancedMeshAdd( rt.world_instance, rt.scene );
		else rt.world_instance = NULL;
	}

	for( int i = 0; i <= cl.nummodels && i < ARRAYSIZE( cl.models ); i++ )
	{
		const model_t *mod = cl.models[i];
		const int submodel = mod && mod->type == mod_brush && mod->name[0] == '*' ? Q_atoi( mod->name + 1 ) : 0;

		if( submodel <= 0 || submodel >= MAX_MODELS || rt.bmodels[submodel].scene )
			continue;

		rt_bmodel_t *bmodel = &rt.bmodels[submodel];

		bmodel->scene = RT_CreateScene();
		if( !bmodel->scene )
			continue;

		if( RT_BuildMesh( mod, bmodel->scene, &bmodel->mesh ))
			rt.iplSceneCommit( bmodel->scene );
		else rt.iplSceneRelease( &bmodel->scene );
	}

	rt.num_instances = clgame.maxEntities;
	rt.instances = Mem_Calloc( sndpool, sizeof( *rt.instances ) * rt.num_instances );
	RT_UpdateBrushEntities();
	RT_ApplyBrushEntities();
	rt.iplSceneCommit( rt.scene );
	rt.scene_dirty = false;

	IPLSimulationSettings settings =
	{
		.flags = IPL_SIMULATIONFLAGS_DIRECT|IPL_SIMULATIONFLAGS_REFLECTIONS,
		.sceneType = rt.scene_type,
		.reflectionType = IPL_REFLECTIONEFFECTTYPE_CONVOLUTION,
		.maxNumOcclusionSamples = RT_OCCLUSION_SAMPLES,
		.maxNumRays = RT_MAX_RAYS,
		.numDiffuseSamples = 32,
		.maxDuration = RT_MAX_DURATION,
		.maxOrder = RT_AMBI_ORDER,
		.maxNumSources = RT_MAX_SOURCES,
		.numThreads = bound( 1, S_RT_NumCPUs() / 4, 4 ),
		.samplingRate = RT_SAMPLE_RATE,
		.frameSize = S_RT_FRAME_SIZE,
	};

	if( rt.iplSimulatorCreate( rt.ctx, &settings, &rt.sim ) != IPL_STATUS_SUCCESS )
	{
		Con_Printf( S_ERROR "Steam Audio: couldn't make the simulator\n" );
		return false;
	}

	rt.iplSimulatorSetScene( rt.sim, rt.scene );
	rt.iplSimulatorCommit( rt.sim );

	rt.world = cl.worldmodel;
	rt.servercount = cl.servercount;

	S_RT_AtomicSet( &rt.quit, 0 );
	rt.thread = SDL_CreateThread( RT_ReflectionThread, "Steam Audio reflections", NULL );
	if( !rt.thread )
		Con_Printf( S_ERROR "Steam Audio: no reflection thread: %s\n", SDL_GetError( ));

	Con_Reportf( "Steam Audio: %s: %i triangles, %s, %.0f ms\n", cl.worldmodel->name, rt.num_triangles,
		rt.scene_type == IPL_SCENETYPE_EMBREE ? "Embree" : "built-in ray tracer", ( Platform_DoubleTime() - start ) * 1000.0 );
	return true;
}

/*
==============================================================================

ENGINE INTERFACE

==============================================================================
*/
qboolean S_RT_Active( void )
{
	return rt.loaded && s_rt.value && rt.sim;
}

qboolean S_RT_ReplacesRoomFX( void )
{
	return S_RT_Active() && s_rt_reflections.value;
}

s_rt_mode_t S_RT_ChannelMode( const channel_t *ch )
{
	if( !S_RT_Active() || !ch->sfx || ch - snd.channels < NUM_AMBIENTS )
		return S_RT_NONE;

	if( FBitSet( ch->flags, FL_CHAN_LOCAL_SOUND ))
		return S_RT_NONE;

	// anything from the view entity plays at the listener: dry, but the room still answers
	if( ch->entnum == snd.entnum )
		return s_rt_reflections.value ? S_RT_SELF : S_RT_NONE;

	// sounds without attenuation are everywhere at once
	if( ch->dist_mult <= 0.0f )
		return S_RT_NONE;

	return S_RT_SPATIAL;
}

void S_RT_FreeChannel( const channel_t *ch )
{
	rt_chan_t *rc = rt.chans[ch - snd.channels];

	if( rc )
		rc->sfx = NULL;
}

void S_RT_Update( void )
{
	if( !rt.loaded )
		return;

	const qboolean want = s_rt.value && cls.state == ca_active && cl.worldmodel;

	if( rt.world && ( !want || rt.world != cl.worldmodel || rt.servercount != cl.servercount ))
		RT_FreeMap();

	if( !want )
		return;

	if( !rt.world && !RT_BuildMap( ))
	{
		RT_FreeMap();
		Cvar_DirectSet( &s_rt, "0" );
		Con_Printf( S_ERROR "Steam Audio: turned off, s_rt 1 to try again\n" );
		return;
	}

	rt.listener.origin = RT_Point( snd.origin );
	rt.listener.ahead = RT_Direction( snd.forward );
	rt.listener.up = RT_Direction( snd.up );
	rt.listener.right = RT_Direction( snd.right );

	RT_UpdateBrushEntities();
	RT_UpdateSources();

	double perf = Perf_Start();
	RT_Commit();
	Perf_Stop( PERF_SOUND_COMMIT, perf );

	perf = Perf_Start();
	RT_RunDirect();
	Perf_Stop( PERF_SOUND_DIRECT, perf );

	RT_PostSnapshot();

	if( s_rt_debug.value )
	{
		con_nprint_t info = { .index = 1, .time_to_live = 0.5f, .color = { 0.4f, 1.0f, 0.6f }};
		int in_sim = 0;

		for( int i = 0; i < MAX_CHANNELS; i++ )
			if( rt.chans[i] && rt.chans[i]->in_sim )
				in_sim++;

		Con_NXPrintf( &info, "Steam Audio: %i triangles, %i sources, reflections %.1f ms (%i runs), %s\n",
			rt.num_triangles, in_sim, S_RT_AtomicGet( &rt.refl_time_us ) / 1000.0f,
			S_RT_AtomicGet( &rt.refl_runs ), s_rt_hrtf.value ? "HRTF" : "panning" );

		for( int i = 0; i < MAX_CHANNELS && info.index < 24; i++ )
		{
			const rt_chan_t *rc = rt.chans[i];

			if( !rc || !rc->in_sim || !snd.channels[i].sfx )
				continue;

			info.index++;
			Con_NXPrintf( &info, "%-28s %s occl %.2f trans %.2f/%.2f/%.2f\n", snd.channels[i].sfx->name,
				rc->mode == S_RT_SELF ? "self" : "    ", rc->direct_params.occlusion,
				rc->direct_params.transmission[0], rc->direct_params.transmission[1], rc->direct_params.transmission[2] );
		}
	}
}

typedef struct
{
	float priority;
	int   index;
} rt_rank_t;

static int RT_CompareRank( const void *a, const void *b )
{
	const float pa = ((const rt_rank_t *)a )->priority, pb = ((const rt_rank_t *)b )->priority;

	return ( pa < pb ) - ( pa > pb ); // loudest first
}

// each reverb convolution costs about as much as all the rest of a sound's mixing:
// only the loudest sounds and tails get one, the others are heard dry
static void RT_PickConvolved( void )
{
	const int limit = s_rt_reverb_sources.value > 0.0f ? (int)s_rt_reverb_sources.value : MAX_CHANNELS;
	const int ir_size = S_RT_AtomicGet( &rt.refl_ir_size );
	const float max_blocks = ir_size / S_RT_FRAME_SIZE + 2;
	rt_rank_t ranks[MAX_CHANNELS];
	int num_ranks = 0;

	for( int i = 0; i < MAX_CHANNELS; i++ )
	{
		rt_chan_t *rc = rt.chans[i];

		if( !rc )
			continue;

		rc->convolve = false;
		if( !rc->in_sim )
			continue;

		const channel_t *ch = &snd.channels[i];
		float priority;

		if( i < snd.total_channels && ch->sfx && S_RT_ChannelMode( ch ) != S_RT_NONE )
			priority = Q_max( ch->leftvol, ch->rightvol );
		else if( rc->ringing )
			priority = rc->last_gain * 0.5f * Q_max( 0.0f, 1.0f - rc->tail_blocks / max_blocks ); // fading out
		else continue;

		if( priority > 0.0f )
		{
			ranks[num_ranks].priority = priority;
			ranks[num_ranks].index = i;
			num_ranks++;
		}
	}

	if( num_ranks > limit )
		qsort( ranks, num_ranks, sizeof( *ranks ), RT_CompareRank );

	for( int i = 0; i < num_ranks && i < limit; i++ )
		rt.chans[ranks[i].index]->convolve = true;
}

void S_RT_BeginBlock( void )
{
	memset( rt.accum, 0, sizeof( rt.accum ));

	if( s_rt_reflections.value )
		RT_PickConvolved();
}

void S_RT_ProcessChannel( const channel_t *ch, s_rt_mode_t mode, const portable_samplepair_t *buf, int num_samples )
{
	rt_chan_t *rc = RT_GetChannel( ch - snd.channels );
	float *in = rt.in.data[0];

	if( !rc || num_samples != S_RT_FRAME_SIZE )
		return;

	// no reset on a new sound: the slot's convolution still holds the last one's echo
	rc->sfx = ch->sfx;
	rc->mixed_block = rt.block;

	for( int i = 0; i < num_samples; i++ )
		in[i] = ( buf[i].left + buf[i].right ) * ( 0.5f / 32768.0f );

	if( mode == S_RT_SPATIAL )
	{
		IPLDirectEffectParams direct = { 0 };

		if( rc->have_direct && s_rt_occlusion.value )
		{
			direct = rc->direct_params;
			direct.flags = IPL_DIRECTEFFECTFLAGS_APPLYAIRABSORPTION;
			if( !rc->buried )
				direct.flags |= IPL_DIRECTEFFECTFLAGS_APPLYOCCLUSION|IPL_DIRECTEFFECTFLAGS_APPLYTRANSMISSION;
			direct.transmissionType = IPL_TRANSMISSIONTYPE_FREQDEPENDENT;
		}

		rt.iplDirectEffectApply( rc->direct, &direct, &rt.in, &rt.mono );

		IPLVector3 dir = rt.iplCalculateRelativeDirection( rt.ctx, RT_Point( ch->origin ), rt.listener.origin, rt.listener.ahead, rt.listener.up );

		if( s_rt_hrtf.value )
		{
			IPLBinauralEffectParams binaural = { dir, IPL_HRTFINTERPOLATION_BILINEAR, 1.0f, rt.hrtf, NULL };

			rt.iplBinauralEffectApply( rc->binaural, &binaural, &rt.mono, &rt.stereo );

			for( int i = 0; i < num_samples; i++ )
			{
				rt.accum[0][i] += rt.stereo.data[0][i];
				rt.accum[1][i] += rt.stereo.data[1][i];
			}
		}
		else
		{
			// GoldSrc's pan law: both ears at full level in front
			const float left = 1.0f - dir.x, right = 1.0f + dir.x;

			for( int i = 0; i < num_samples; i++ )
			{
				rt.accum[0][i] += rt.mono.data[0][i] * left;
				rt.accum[1][i] += rt.mono.data[0][i] * right;
			}
		}
	}

	const int ir_size = S_RT_AtomicGet( &rt.refl_ir_size );

	// the run going on when it was added may not have had it: wait for one that started after
	if( !s_rt_reflections.value || !rc->in_sim || !rc->convolve || !ir_size || S_RT_AtomicGet( &rt.refl_runs ) < rc->added_run + 2 )
		return;

	// the room hears the sound before the GoldSrc distance gain: its own paths fade it
	const int gain = Q_max( ch->leftvol, ch->rightvol );
	rc->last_gain = gain;
	const float scale = gain > 0 ? Q_min( (float)ch->master_vol / gain, 8.0f ) : 0.0f;

	for( int i = 0; i < num_samples; i++ )
		rt.refl_in.data[0][i] = in[i] * scale;

	IPLSimulationOutputs outputs;
	memset( &outputs, 0, sizeof( outputs ));
	rt.iplSourceGetOutputs( rc->source, IPL_SIMULATIONFLAGS_REFLECTIONS, &outputs );

	IPLReflectionEffectParams reflections = outputs.reflections;
	reflections.type = IPL_REFLECTIONEFFECTTYPE_CONVOLUTION;
	reflections.numChannels = RT_AMBI_CHANNELS;
	reflections.irSize = ir_size;

	rt.iplReflectionEffectApply( rc->reflection, &reflections, &rt.refl_in, &rt.ambi, rt.mixer );
	rc->ringing = true;
	rc->tail_blocks = 0;
}

// sounds that stopped: their reflection effects keep convolving silence until the echo is out
static void RT_LowCut( float **data, int num_samples )
{
	const float cutoff = bound( 0.0f, s_rt_reverb_lowcut.value, RT_SAMPLE_RATE * 0.25f );

	if( cutoff < 1.0f )
	{
		rt.lowcut.cutoff = 0.0f;
		return;
	}

	if( cutoff != rt.lowcut.cutoff )
	{
		const double w = 2.0 * M_PI * cutoff / RT_SAMPLE_RATE;
		const double alpha = sin( w ) / ( 2.0 * 0.70710678 );
		const double c = cos( w ), a0 = 1.0 + alpha;

		rt.lowcut.b0 = (float)(( 1.0 + c ) * 0.5 / a0 );
		rt.lowcut.b1 = (float)( -( 1.0 + c ) / a0 );
		rt.lowcut.b2 = rt.lowcut.b0;
		rt.lowcut.a1 = (float)( -2.0 * c / a0 );
		rt.lowcut.a2 = (float)(( 1.0 - alpha ) / a0 );
		if( rt.lowcut.cutoff < 1.0f )
			memset( rt.lowcut.z1, 0, sizeof( rt.lowcut.z1 )), memset( rt.lowcut.z2, 0, sizeof( rt.lowcut.z2 ));
		rt.lowcut.cutoff = cutoff;
	}

	for( int ch = 0; ch < 2; ch++ )
	{
		float z1 = rt.lowcut.z1[ch], z2 = rt.lowcut.z2[ch];

		for( int i = 0; i < num_samples; i++ )
		{
			const float x = data[ch][i];
			const float y = rt.lowcut.b0 * x + z1;

			z1 = rt.lowcut.b1 * x - rt.lowcut.a1 * y + z2;
			z2 = rt.lowcut.b2 * x - rt.lowcut.a2 * y;
			data[ch][i] = y;
		}

		rt.lowcut.z1[ch] = z1;
		rt.lowcut.z2[ch] = z2;
	}
}

static void RT_PlayTails( int ir_size )
{
	const int max_blocks = ir_size / S_RT_FRAME_SIZE + 2;
	qboolean cleared = false;

	for( int i = 0; i < MAX_CHANNELS; i++ )
	{
		rt_chan_t *rc = rt.chans[i];

		if( !rc || !rc->ringing || rc->mixed_block == rt.block )
			continue;

		if( !rc->in_sim || ++rc->tail_blocks > max_blocks )
		{
			rc->ringing = false;
			continue;
		}

		if( !rc->convolve )
			continue; // quieter tails than the loudest few: cut short

		if( !cleared )
		{
			memset( rt.refl_in.data[0], 0, sizeof( float ) * S_RT_FRAME_SIZE );
			cleared = true;
		}

		IPLSimulationOutputs outputs;
		memset( &outputs, 0, sizeof( outputs ));
		rt.iplSourceGetOutputs( rc->source, IPL_SIMULATIONFLAGS_REFLECTIONS, &outputs );

		IPLReflectionEffectParams reflections = outputs.reflections;
		reflections.type = IPL_REFLECTIONEFFECTTYPE_CONVOLUTION;
		reflections.numChannels = RT_AMBI_CHANNELS;
		reflections.irSize = ir_size;

		if( rt.iplReflectionEffectApply( rc->reflection, &reflections, &rt.refl_in, &rt.ambi, rt.mixer ) == IPL_AUDIOEFFECTSTATE_TAILCOMPLETE )
			rc->ringing = false;
	}
}

void S_RT_EndBlock( portable_samplepair_t *dst, int num_samples )
{
	const int ir_size = S_RT_AtomicGet( &rt.refl_ir_size );

	if( num_samples != S_RT_FRAME_SIZE )
		return;

	// every block, so the reverb's tail keeps ringing after its sounds stop
	if( s_rt_reflections.value && ir_size )
	{
		RT_PlayTails( ir_size );

		IPLReflectionEffectParams reflections = { 0 };
		reflections.type = IPL_REFLECTIONEFFECTTYPE_CONVOLUTION;
		reflections.numChannels = RT_AMBI_CHANNELS;
		reflections.irSize = ir_size;

		rt.iplReflectionMixerApply( rt.mixer, &reflections, &rt.ambi );

		IPLAmbisonicsDecodeEffectParams decode = { RT_AMBI_ORDER, rt.hrtf, rt.listener, s_rt_hrtf.value ? IPL_TRUE : IPL_FALSE };
		rt.iplAmbisonicsDecodeEffectApply( rt.decode, &decode, &rt.ambi, &rt.stereo );

		RT_LowCut( rt.stereo.data, num_samples );

		const float gain = s_rt_reverb_gain.value;
		for( int i = 0; i < num_samples; i++ )
		{
			rt.accum[0][i] += rt.stereo.data[0][i] * gain;
			rt.accum[1][i] += rt.stereo.data[1][i] * gain;
		}
	}

	for( int i = 0; i < num_samples; i++ )
	{
		dst[i].left += (int)( rt.accum[0][i] * 32768.0f );
		dst[i].right += (int)( rt.accum[1][i] * 32768.0f );
	}

	rt.block++;
}

static qboolean RT_LoadLibrary( void )
{
	rt.lib = COM_LoadLibrary( RT_LIBRARY_NAME, false, true );

	if( !rt.lib )
	{
		Con_Reportf( "Steam Audio: %s not found, ray-traced audio is off (%s)\n", RT_LIBRARY_NAME, COM_GetLibraryError( ));
		return false;
	}

#define X( ret, name, args ) \
	if(!( rt.name = (ret ( IPLCALL * ) args)COM_GetProcAddress( rt.lib, #name ))) \
	{ \
		Con_Printf( S_ERROR "Steam Audio: %s lacks %s\n", RT_LIBRARY_NAME, #name ); \
		return false; \
	}
	STEAMAUDIO_FUNCS( X )
#undef X

	return true;
}

static void RT_FreeGlobals( void )
{
	if( rt.ctx )
	{
		IPLAudioBuffer *buffers[] = { &rt.in, &rt.refl_in, &rt.mono, &rt.stereo, &rt.ambi };

		for( int i = 0; i < ARRAYSIZE( buffers ); i++ )
		{
			if( buffers[i]->data )
				rt.iplAudioBufferFree( rt.ctx, buffers[i] );
		}

		if( rt.decode ) rt.iplAmbisonicsDecodeEffectRelease( &rt.decode );
		if( rt.mixer ) rt.iplReflectionMixerRelease( &rt.mixer );
		if( rt.hrtf ) rt.iplHRTFRelease( &rt.hrtf );
		if( rt.embree ) rt.iplEmbreeDeviceRelease( &rt.embree );
		rt.iplContextRelease( &rt.ctx );
	}

	if( rt.sim_lock ) SDL_DestroyMutex( rt.sim_lock );
	if( rt.snap_lock ) SDL_DestroyMutex( rt.snap_lock );
	if( rt.lib ) COM_FreeLibrary( rt.lib );

	memset( &rt, 0, sizeof( rt ));
}

void S_RT_Init( void )
{
	Cvar_RegisterVariable( &s_rt );
	Cvar_RegisterVariable( &s_rt_hrtf );
	Cvar_RegisterVariable( &s_rt_reflections );
	Cvar_RegisterVariable( &s_rt_occlusion );
	Cvar_RegisterVariable( &s_rt_quality );
	Cvar_RegisterVariable( &s_rt_reverb_gain );
	Cvar_RegisterVariable( &s_rt_reverb_lowcut );
	Cvar_RegisterVariable( &s_rt_reverb_sources );
	Cvar_RegisterVariable( &s_rt_debug );
	Cmd_AddCommand( "s_rt_materials", RT_Materials_f, "print the acoustic material of each texture in the map" );

	if( snd.format.speed != RT_SAMPLE_RATE || Sys_CheckParm( "-nosteamaudio" ))
		return;

	if( !RT_LoadLibrary( ))
	{
		RT_FreeGlobals();
		return;
	}

	IPLContextSettings context_settings = { .version = STEAMAUDIO_VERSION, .logCallback = RT_Log, .simdLevel = IPL_SIMDLEVEL_AVX2 };

	if( rt.iplContextCreate( &context_settings, &rt.ctx ) != IPL_STATUS_SUCCESS )
	{
		Con_Printf( S_ERROR "Steam Audio: couldn't start (version %d.%d.%d expected)\n",
			STEAMAUDIO_VERSION_MAJOR, STEAMAUDIO_VERSION_MINOR, STEAMAUDIO_VERSION_PATCH );
		RT_FreeGlobals();
		return;
	}

	rt.audio.samplingRate = RT_SAMPLE_RATE;
	rt.audio.frameSize = S_RT_FRAME_SIZE;

	IPLHRTFSettings hrtf_settings = { .type = IPL_HRTFTYPE_DEFAULT, .volume = 1.0f, .normType = IPL_HRTFNORMTYPE_NONE };
	IPLReflectionEffectSettings reflection_settings = { IPL_REFLECTIONEFFECTTYPE_CONVOLUTION, (IPLint32)( RT_MAX_DURATION * RT_SAMPLE_RATE ), RT_AMBI_CHANNELS };
	IPLAmbisonicsDecodeEffectSettings decode_settings = { .speakerLayout = { .type = IPL_SPEAKERLAYOUTTYPE_STEREO }, .maxOrder = RT_AMBI_ORDER };

	if( rt.iplHRTFCreate( rt.ctx, &rt.audio, &hrtf_settings, &rt.hrtf ) != IPL_STATUS_SUCCESS )
	{
		Con_Printf( S_ERROR "Steam Audio: couldn't load the HRTF\n" );
		RT_FreeGlobals();
		return;
	}

	rt.scene_type = IPL_SCENETYPE_EMBREE;
	if( rt.iplEmbreeDeviceCreate( rt.ctx, NULL, &rt.embree ) != IPL_STATUS_SUCCESS )
	{
		rt.embree = NULL;
		rt.scene_type = IPL_SCENETYPE_DEFAULT;
	}

	decode_settings.hrtf = rt.hrtf;

	if( rt.iplReflectionMixerCreate( rt.ctx, &rt.audio, &reflection_settings, &rt.mixer ) != IPL_STATUS_SUCCESS
		|| rt.iplAmbisonicsDecodeEffectCreate( rt.ctx, &rt.audio, &decode_settings, &rt.decode ) != IPL_STATUS_SUCCESS
		|| rt.iplAudioBufferAllocate( rt.ctx, 1, S_RT_FRAME_SIZE, &rt.in ) != IPL_STATUS_SUCCESS
		|| rt.iplAudioBufferAllocate( rt.ctx, 1, S_RT_FRAME_SIZE, &rt.refl_in ) != IPL_STATUS_SUCCESS
		|| rt.iplAudioBufferAllocate( rt.ctx, 1, S_RT_FRAME_SIZE, &rt.mono ) != IPL_STATUS_SUCCESS
		|| rt.iplAudioBufferAllocate( rt.ctx, 2, S_RT_FRAME_SIZE, &rt.stereo ) != IPL_STATUS_SUCCESS
		|| rt.iplAudioBufferAllocate( rt.ctx, RT_AMBI_CHANNELS, S_RT_FRAME_SIZE, &rt.ambi ) != IPL_STATUS_SUCCESS )
	{
		Con_Printf( S_ERROR "Steam Audio: couldn't make the mixer\n" );
		RT_FreeGlobals();
		return;
	}

	rt.sim_lock = SDL_CreateMutex();
	rt.snap_lock = SDL_CreateMutex();
	if( !rt.sim_lock || !rt.snap_lock )
	{
		RT_FreeGlobals();
		return;
	}

	rt.loaded = true;
	Con_Printf( "Steam Audio %d.%d.%d: ray-traced audio, %s\n", STEAMAUDIO_VERSION_MAJOR, STEAMAUDIO_VERSION_MINOR,
		STEAMAUDIO_VERSION_PATCH, rt.scene_type == IPL_SCENETYPE_EMBREE ? "Embree" : "built-in ray tracer" );
}

void S_RT_Shutdown( void )
{
	Cmd_RemoveCommand( "s_rt_materials" );

	if( !rt.loaded )
		return;

	RT_FreeMap();
	RT_FreeGlobals();
}

#endif // XASH_STEAMAUDIO

// for perf_log
void S_RT_Stats( int *sources, int *refl_ms, int *reverbs )
{
	*sources = rt.loaded ? rt.snapshot.num_sources : 0;
	*refl_ms = rt.loaded ? S_RT_AtomicGet( &rt.refl_time_us ) / 1000 : 0;
	*reverbs = 0;

	for( int i = 0; rt.loaded && i < MAX_CHANNELS; i++ )
		if( rt.chans[i] && rt.chans[i]->convolve )
			( *reverbs )++;
}
