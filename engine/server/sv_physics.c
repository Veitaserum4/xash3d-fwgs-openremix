/*
sv_physics.c - Box3D for the server's gibs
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

#include "common.h"
#include "server.h"
#include "studio.h"
#include "phys_world.h"

/*
Gibs are entities of the game (CGib: classname "gib", MOVETYPE_BOUNCE) that the engine
moves. Here Box3D moves them instead. The game still sees them as before: their origin,
angles and velocity follow the body, FL_ONGROUND is set when they rest, their touch runs
on impacts (blood decals, sounds), and its WaitTillLand still fades them out once their
velocity is zero.
*/

static CVAR_DEFINE_AUTO( sv_phys_gibs, "1", FCVAR_ARCHIVE, "gibs tumble and settle with Box3D physics" );
static CVAR_DEFINE_AUTO( sv_phys_debug, "0", 0, "print the gibs' bodies to the console once a second" );

#define SV_PHYS_MAX_DT   ( 1.0f / 20.0f )
#define SV_PHYS_REST        5.0f  // units/s: slower is resting on the ground
#define SV_PHYS_TOUCH_SPEED 60.0f // units/s: a hit at least this hard touches what it hit

typedef struct
{
	b3BodyId body;
	int      serial; // the edict's serial number when the body was made
} sv_phys_gib_t;

static struct
{
	poolhandle_t   pool;
	phys_world_t  *world;
	model_t       *worldmodel;
	sv_phys_gib_t *gibs; // by edict number
	int            max_gibs;
	int            num_gibs;
	double         next_debug;
} svphys;

static qboolean SV_Physics_IsGib( const edict_t *ent )
{
	if( ent->free || ent->v.movetype != MOVETYPE_BOUNCE )
		return false;

	const model_t *mod = SV_ModelHandle( ent->v.modelindex );
	if( !mod || mod->type != mod_studio )
		return false;

	return !Q_strcmp( SV_GetString( ent->v.classname ), "gib" );
}

static void SV_Physics_FreeGib( sv_phys_gib_t *g )
{
	if( svphys.world && b3Body_IsValid( g->body ))
	{
		b3DestroyBody( g->body );
		svphys.num_gibs--;
	}
	memset( g, 0, sizeof( *g ));
}

void SV_Physics_Clear( void )
{
	if( svphys.world )
	{
		for( int i = 0; i < svphys.max_gibs; i++ )
			SV_Physics_FreeGib( &svphys.gibs[i] );
		Phys_DestroyWorld( svphys.world );
	}

	if( svphys.gibs )
		Mem_Free( svphys.gibs );

	svphys.world = NULL;
	svphys.worldmodel = NULL;
	svphys.gibs = NULL;
	svphys.max_gibs = 0;
	svphys.num_gibs = 0;
}

static qboolean SV_Physics_Ready( void )
{
	if( sv.state != ss_active || !sv.worldmodel )
		return false;

	if( svphys.worldmodel != sv.worldmodel || svphys.max_gibs != GI->max_edicts )
	{
		SV_Physics_Clear();
		svphys.max_gibs = GI->max_edicts;
		svphys.gibs = Mem_Calloc( svphys.pool, sizeof( *svphys.gibs ) * svphys.max_gibs );
		svphys.world = Phys_CreateWorld( sv.worldmodel, svphys.max_gibs, svphys.pool );
		svphys.worldmodel = sv.worldmodel;
	}

	return svphys.world != NULL;
}

/*
=============
SV_Physics_TakeGib

a gib moves with Box3D: true when it does, and the engine shouldn't toss it
=============
*/
qboolean SV_Physics_TakeGib( edict_t *ent )
{
	if( !sv_phys_gibs.value || !SV_Physics_IsGib( ent ) || !SV_Physics_Ready( ))
		return false;

	const int num = NUM_FOR_EDICT( ent );
	if( num <= 0 || num >= svphys.max_gibs )
		return false;

	sv_phys_gib_t *g = &svphys.gibs[num];

	if( b3Body_IsValid( g->body ) && g->serial == ent->serialnumber )
		return true;

	SV_Physics_FreeGib( g );

	model_t *mod = SV_ModelHandle( ent->v.modelindex );
	const b3HullData *hull = Phys_StudioHull( svphys.world, mod, ent->v.body );
	if( !hull )
		return false;

	b3BodyDef def = b3DefaultBodyDef();

	def.type = b3_dynamicBody;
	def.position = Phys_Metres( ent->v.origin );
	def.rotation = Phys_QuatFromAngles( ent->v.angles, true );
	def.linearVelocity = Phys_Metres( ent->v.velocity );
	def.angularVelocity = (b3Vec3){ DEG2RAD( ent->v.avelocity[2] ), DEG2RAD( ent->v.avelocity[0] ), DEG2RAD( ent->v.avelocity[1] ) };
	def.angularDamping = 0.3f;
	def.linearDamping = 0.05f;
	def.sleepThreshold = 0.1f;
	def.userData = ent;

	g->body = b3CreateBody( Phys_WorldId( svphys.world ), &def );
	g->serial = ent->serialnumber;
	svphys.num_gibs++;

	// meat: heavy, grippy and hardly bouncy
	b3ShapeDef shape = Phys_ShapeDef( PHYS_CAT_GIB, 0.8f, 0.1f );
	shape.density = 1000.0f;
	shape.baseMaterial.rollingResistance = 0.1f;
	b3CreateHullShape( g->body, &shape, hull );

	return true;
}

// the game's moving solids: doors and platforms, and the living
static void SV_Physics_Colliders( float dt )
{
	Phys_BeginColliders( svphys.world );

	for( int i = 1; i < svgame.numEntities; i++ )
	{
		edict_t *ent = SV_EdictNum( i );

		if( !SV_IsValidEdict( ent ) || ent->free )
			continue;

		model_t *mod = SV_ModelHandle( ent->v.modelindex );
		if( !mod )
			continue;

		if( mod->type == mod_brush && ent->v.solid == SOLID_BSP )
			Phys_BrushCollider( svphys.world, i, mod, ent->v.origin, ent->v.angles, dt );
		else if( FBitSet( ent->v.flags, FL_CLIENT|FL_MONSTER ) && ( ent->v.solid == SOLID_SLIDEBOX || ent->v.solid == SOLID_BBOX ) && ent->v.deadflag == DEAD_NO )
			Phys_CharacterCollider( svphys.world, i, ent->v.origin, ent->v.mins, ent->v.maxs, dt );
	}

	Phys_EndColliders( svphys.world );
}

// a gib hitting something at speed touches it, as a bounce would: the game's touch
// places blood and plays a sound, so slow scrapes and rolling don't count
static void SV_Physics_Touches( void )
{
	const b3ContactEvents events = b3World_GetContactEvents( Phys_WorldId( svphys.world ));

	for( int i = 0; i < events.hitCount; i++ )
	{
		const b3ContactHitEvent *hit = &events.hitEvents[i];
		const float speed = hit->approachSpeed * PHYS_INVSCALE;

		if( speed < SV_PHYS_TOUCH_SPEED )
			continue;

		if( !b3Shape_IsValid( hit->shapeIdA ) || !b3Shape_IsValid( hit->shapeIdB ))
			continue;

		const b3BodyId a = b3Shape_GetBody( hit->shapeIdA ), b = b3Shape_GetBody( hit->shapeIdB );
		const qboolean a_gib = b3Body_GetType( a ) == b3_dynamicBody;
		const b3BodyId gib_body = a_gib ? a : b, other_body = a_gib ? b : a;

		if( b3Body_GetType( gib_body ) != b3_dynamicBody )
			continue;

		edict_t *gib = b3Body_GetUserData( gib_body );
		edict_t *other = b3Body_GetType( other_body ) == b3_dynamicBody ? b3Body_GetUserData( other_body ) : SV_EdictNum( Phys_ColliderEntity( other_body ));

		if( !SV_IsValidEdict( gib ) || !SV_IsValidEdict( other ))
			continue;

		trace_t trace = { 0 };
		vec3_t normal = { hit->normal.x, hit->normal.y, hit->normal.z }, velocity;

		// the normal points from A to B: make it point from the surface back at the gib
		if( a_gib )
			VectorNegate( normal, normal );

		trace.fraction = 0.0f;
		trace.ent = other;
		VectorCopy( normal, trace.plane.normal );
		Phys_Units( hit->point, trace.endpos );
		trace.plane.dist = DotProduct( normal, trace.endpos );

		// the game reads the gib's velocity for the sound's volume: give it the one it hit with
		VectorCopy( gib->v.velocity, velocity );
		VectorScale( normal, -speed, gib->v.velocity );
		if( sv_phys_debug.value >= 2 )
			Con_Printf( "sv_phys: gib %d hit %s at %.0f units/s\n", NUM_FOR_EDICT( gib ), SV_GetString( other->v.classname ), speed );
		SV_Impact( gib, other, &trace );
		if( !gib->free )
			VectorCopy( velocity, gib->v.velocity );
	}
}

/*
=============
SV_Physics_Frame

step the gibs once a server frame, before the entities run
=============
*/
void SV_Physics_Frame( void )
{
	if( !svphys.world || !svphys.num_gibs )
		return;

	const float dt = Q_min( (float)sv.frametime, SV_PHYS_MAX_DT );
	if( dt <= 0.0f )
		return;

	SV_Physics_Colliders( dt );
	Phys_Step( svphys.world, dt, svgame.movevars.gravity );

	for( int i = 1; i < svphys.max_gibs; i++ )
	{
		sv_phys_gib_t *g = &svphys.gibs[i];

		if( !b3Body_IsValid( g->body ))
			continue;

		edict_t *ent = SV_EdictNum( i );

		// removed, reused, or no longer bouncing (a sticky gib stuck to a wall)
		if( !ent || ent->free || ent->serialnumber != g->serial || !SV_Physics_IsGib( ent ) || !sv_phys_gibs.value )
		{
			SV_Physics_FreeGib( g );
			continue;
		}

		const b3WorldTransform xf = b3Body_GetTransform( g->body );
		const qboolean awake = b3Body_IsAwake( g->body );

		Phys_Units( xf.p, ent->v.origin );
		Phys_AnglesFromQuat( xf.q, ent->v.angles, true );
		VectorClear( ent->v.avelocity );

		if( awake )
			Phys_Units( b3Body_GetLinearVelocity( g->body ), ent->v.velocity );
		else VectorClear( ent->v.velocity );

		if( !awake || VectorLength( ent->v.velocity ) < SV_PHYS_REST )
		{
			SetBits( ent->v.flags, FL_ONGROUND );
			ent->v.groundentity = SV_EdictNum( 0 );
			if( !awake )
				VectorClear( ent->v.velocity ); // the game's WaitTillLand waits for exactly this
		}
		else ClearBits( ent->v.flags, FL_ONGROUND );

		// out of the map: the game removes it
		if( ent->v.origin[2] < svphys.worldmodel->mins[2] - 64.0f )
		{
			SetBits( ent->v.flags, FL_KILLME );
			SV_Physics_FreeGib( g );
			continue;
		}

		SV_LinkEdict( ent, false );
	}

	SV_Physics_Touches();

	if( sv_phys_debug.value && host.realtime >= svphys.next_debug )
	{
		int awake = 0;

		svphys.next_debug = host.realtime + 1.0;
		for( int i = 1; i < svphys.max_gibs; i++ )
		{
			const sv_phys_gib_t *g = &svphys.gibs[i];
			if( !b3Body_IsValid( g->body ))
				continue;

			const edict_t *ent = SV_EdictNum( i );
			awake += b3Body_IsAwake( g->body );
			Con_Printf( "sv_phys: gib %d at %.0f %.0f %.0f, speed %.0f, %s%s\n", i, ent->v.origin[0], ent->v.origin[1], ent->v.origin[2],
				VectorLength( ent->v.velocity ), b3Body_IsAwake( g->body ) ? "awake" : "asleep", FBitSet( ent->v.flags, FL_ONGROUND ) ? ", on ground" : "" );
		}
		Con_Printf( "sv_phys: %d gibs, %d awake\n", svphys.num_gibs, awake );
	}
}

void SV_Physics_Explosion( const vec3_t origin )
{
	if( !svphys.world || !svphys.num_gibs )
		return;

	b3ExplosionDef def = b3DefaultExplosionDef();

	def.maskBits = PHYS_CAT_DYNAMIC;
	def.position = Phys_Metres( origin );
	def.radius = 250.0f * PHYS_SCALE;
	def.falloff = 125.0f * PHYS_SCALE;
	def.impulsePerArea = 12.0f;
	b3World_Explode( Phys_WorldId( svphys.world ), &def );
}

void SV_Physics_Init( void )
{
	Cvar_RegisterVariable( &sv_phys_gibs );
	Cvar_RegisterVariable( &sv_phys_debug );
	svphys.pool = Mem_AllocPool( "Server Physics" );
}
