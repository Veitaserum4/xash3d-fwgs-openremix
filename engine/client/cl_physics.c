/*
cl_physics.c - Box3D for the client's debris and shell casings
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
#include "client.h"
#include "studio.h"
#include "phys_world.h"
#include "cl_tent.h"

/*
Breakable debris and shell casings are temp entities the game's own code moves
(HUD_TempEntUpdate). The ones made into bodies here keep everything else the game does
with them (lifetime, fading, smoke trails) but not their movement: before each update
their velocity and spin are zeroed and their collide/gravity flags cleared, so the game
leaves them where Box3D put them.
*/

static CVAR_DEFINE_AUTO( cl_phys_debris, "1", FCVAR_ARCHIVE, "breakable debris tumbles and settles with Box3D physics" );
static CVAR_DEFINE_AUTO( cl_phys_shells, "1", FCVAR_ARCHIVE, "shell casings tumble and settle with Box3D physics" );
static CVAR_DEFINE_AUTO( cl_phys_lifetime, "10", FCVAR_ARCHIVE, "seconds debris and shells stay at least, before fading out; 0 keeps them until there are cl_phys_max of them" );
static CVAR_DEFINE_AUTO( cl_phys_max, "256", FCVAR_ARCHIVE, "most debris and shells at once; past it the oldest fade out (at most half the temp entities, which other effects need too)" );
static CVAR_DEFINE_AUTO( cl_phys_debug, "0", 0, "show the client physics' body counts and step time" );

#define CL_PHYS_MAX_DT        ( 1.0f / 30.0f ) // longer frames run slow rather than unstable
#define CL_PHYS_BULLET_IMPULSE 2.5f            // N s
#define CL_PHYS_HIT_SPEED      40.0f           // units/s, slower impacts are silent
#define CL_PHYS_WATER_DAMPING  4.0f

typedef enum
{
	CL_PHYS_NONE = 0,
	CL_PHYS_DEBRIS,
	CL_PHYS_SHELL,
} cl_phys_kind_t;

typedef struct
{
	TEMPENTITY    *tent;
	b3BodyId       body;
	cl_phys_kind_t kind;
	double         born;
	qboolean       in_water;
	qboolean       alive;  // seen in the active list this frame
	qboolean       fading; // made room for a newer one
} cl_phys_tent_t;

static struct
{
	poolhandle_t    pool;
	phys_world_t   *world;
	model_t        *worldmodel;

	cl_phys_tent_t *tents; // by temp entity slot
	int             max_tents;
	int             num_bodies;
	int             num_fading;

	int             in_event;
	double          step_ms;
} clphys;

/*
==============================================================================

WORLD

==============================================================================
*/
static void CL_Physics_FreeTent( cl_phys_tent_t *t )
{
	if( t->kind == CL_PHYS_NONE )
		return;

	if( clphys.world && b3Body_IsValid( t->body ))
		b3DestroyBody( t->body );

	if( t->fading )
		clphys.num_fading--;
	memset( t, 0, sizeof( *t ));
	clphys.num_bodies--;
}

void CL_Physics_Clear( void )
{
	CL_Ragdoll_Clear();

	for( int i = 0; i < clphys.max_tents; i++ )
		CL_Physics_FreeTent( &clphys.tents[i] );

	if( clphys.world )
		Phys_DestroyWorld( clphys.world );

	clphys.world = NULL;
	clphys.worldmodel = NULL;
	clphys.num_bodies = 0;
	clphys.num_fading = 0;
}

static qboolean CL_Physics_Ready( void );

// the client's world, for the ragdolls; make: make it now if it's due
phys_world_t *CL_Physics_World( qboolean make )
{
	if( make && !CL_Physics_Ready( ))
		return NULL;
	return clphys.world;
}

static qboolean CL_Physics_Ready( void )
{
	if( !cl.worldmodel || cls.state != ca_active )
	{
		if( clphys.world )
			CL_Physics_Clear();
		return false;
	}

	if( clphys.worldmodel != cl.worldmodel )
	{
		CL_Physics_Clear();
		clphys.world = Phys_CreateWorld( cl.worldmodel, clgame.maxEntities, clphys.pool );
		clphys.worldmodel = cl.worldmodel;
	}

	if( clphys.max_tents != GI->max_tents )
	{
		CL_Physics_Clear();
		if( clphys.tents )
			Mem_Free( clphys.tents );
		clphys.max_tents = GI->max_tents;
		clphys.tents = Mem_Calloc( clphys.pool, sizeof( *clphys.tents ) * clphys.max_tents );
		return false; // the world is made again next frame
	}

	return clphys.world != NULL;
}

// the game's moving solids, for this step
static void CL_Physics_Colliders( float dt )
{
	const int local = cl.playernum + 1;

	Phys_BeginColliders( clphys.world );

	for( int i = 1; i < clgame.maxEntities; i++ )
	{
		cl_entity_t *ent = CL_GetEntityByIndex( i );

		if( !ent || !ent->model || ent->curstate.messagenum != cl.parsecount || FBitSet( ent->curstate.effects, EF_NODRAW ))
			continue;

		if( CL_Ragdoll_Has( ent ))
			continue; // the corpse is its ragdoll: no pushing that

		if( ent->model->type == mod_brush && ent->curstate.solid == SOLID_BSP )
			Phys_BrushCollider( clphys.world, i, ent->model, ent->origin, ent->angles, dt );
		else if( ent->model->type == mod_studio && ( ent->curstate.solid == SOLID_SLIDEBOX || ent->curstate.solid == SOLID_BBOX ))
		{
			if( VectorIsNull( ent->curstate.mins ) && VectorIsNull( ent->curstate.maxs ))
				continue;

			// the local player where prediction has them
			const float *origin = ( i == local ) ? cl.simorg : ent->origin;

			Phys_CharacterCollider( clphys.world, i, origin, ent->curstate.mins, ent->curstate.maxs, dt );
		}
	}

	Phys_EndColliders( clphys.world );
}

static void CL_Physics_HitSounds( void )
{
	const b3ContactEvents events = b3World_GetContactEvents( Phys_WorldId( clphys.world ));

	for( int i = 0; i < events.hitCount; i++ )
	{
		const b3ContactHitEvent *hit = &events.hitEvents[i];
		const float speed = hit->approachSpeed * PHYS_INVSCALE;

		if( speed < CL_PHYS_HIT_SPEED )
			continue;

		for( int s = 0; s < 2; s++ )
		{
			const b3ShapeId shape = s ? hit->shapeIdB : hit->shapeIdA;

			if( !b3Shape_IsValid( shape ))
				continue;

			const b3BodyId body = b3Shape_GetBody( shape );
			if( b3Body_GetType( body ) != b3_dynamicBody || !FBitSet( b3Shape_GetFilter( shape ).categoryBits, PHYS_CAT_DEBRIS ))
				continue; // colliders carry entity numbers, ragdolls themselves

			cl_phys_tent_t *t = b3Body_GetUserData( body );
			if( t && t->tent )
				CL_TempEntHitSound( t->tent, speed );
		}
	}
}

// water slows what sinks in it
static void CL_Physics_Water( cl_phys_tent_t *t, const vec3_t origin )
{
	const qboolean in_water = PM_CL_PointContents( origin, NULL ) <= CONTENTS_WATER;

	if( in_water == t->in_water )
		return;

	t->in_water = in_water;
	b3Body_SetLinearDamping( t->body, in_water ? CL_PHYS_WATER_DAMPING : 0.0f );
	b3Body_SetAngularDamping( t->body, in_water ? CL_PHYS_WATER_DAMPING : t->kind == CL_PHYS_SHELL ? 0.4f : 0.2f );
}

void CL_Physics_Frame( void )
{
	if( !CL_Physics_Ready( ))
		return;

	const float dt = Q_min( (float)( cl.time - cl.oldtime ), CL_PHYS_MAX_DT );
	if( dt <= 0.0f )
		return; // paused

	const double start = Sys_DoubleTime();

	CL_Physics_Colliders( dt );
	Phys_Step( clphys.world, dt, clgame.movevars.gravity );
	CL_Physics_HitSounds();
	CL_Ragdoll_Frame();

	clphys.step_ms = ( Sys_DoubleTime() - start ) * 1000.0;

	if( cl_phys_debug.value )
	{
		const b3WorldId id = Phys_WorldId( clphys.world );
		int ragdolls_moving;
		const int ragdolls = CL_Ragdoll_Count( &ragdolls_moving );

		Con_NPrintf( 2, "physics: %d debris/shells, %d ragdolls (%d moving), %d awake bodies, step %.2f ms\n",
			clphys.num_bodies, ragdolls, ragdolls_moving, b3World_GetAwakeBodyCount( id ), clphys.step_ms );

		static double next_print;
		if( cl_phys_debug.value >= 2 && host.realtime >= next_print )
		{
			int awake = 0;

			for( int i = 0; i < clphys.max_tents; i++ )
			{
				if( clphys.tents[i].kind != CL_PHYS_NONE && b3Body_IsAwake( clphys.tents[i].body ))
					awake++;
			}

			Con_Printf( "physics: %d debris/shells (%d moving), %d ragdolls (%d moving), %d awake bodies, step %.2f ms\n",
				clphys.num_bodies, awake, ragdolls, ragdolls_moving, b3World_GetAwakeBodyCount( id ), clphys.step_ms );
			if( cl_phys_debug.value >= 3 )
				Phys_PrintAwakeColliders( clphys.world );
			for( int i = 0; i < clphys.max_tents; i++ )
			{
				const cl_phys_tent_t *t = &clphys.tents[i];
				if( cl_phys_debug.value >= 3 && t->kind != CL_PHYS_NONE && b3Body_IsAwake( t->body ))
				{
					const b3Vec3 v = b3Body_GetLinearVelocity( t->body ), w = b3Body_GetAngularVelocity( t->body ), p = b3Body_GetPosition( t->body );
					Con_Printf( "  %s at %.0f %.0f %.0f, v %.3f m/s, w %.3f rad/s\n", t->kind == CL_PHYS_SHELL ? "shell" : "debris",
						p.x * PHYS_INVSCALE, p.y * PHYS_INVSCALE, p.z * PHYS_INVSCALE, b3Length( v ), b3Length( w ));
				}
			}
			next_print = host.realtime + 0.5;
		}
	}
}

/*
==============================================================================

TEMP ENTITIES

==============================================================================
*/
static cl_phys_tent_t *CL_Physics_SlotFor( int index )
{
	if( !clphys.tents || index < 0 || index >= clphys.max_tents )
		return NULL;
	return &clphys.tents[index];
}

// past the limit the oldest one fades out, a resting one before one still moving; the
// limit keeps half the temp entities free, for muzzle flashes, sparks and the like
static void CL_Physics_MakeRoom( void )
{
	const int limit = Q_min( (int)cl_phys_max.value, clphys.max_tents / 2 );

	while( clphys.num_bodies - clphys.num_fading >= limit )
	{
		cl_phys_tent_t *oldest = NULL;
		qboolean oldest_awake = true;

		for( int i = 0; i < clphys.max_tents; i++ )
		{
			cl_phys_tent_t *t = &clphys.tents[i];

			if( t->kind == CL_PHYS_NONE || t->fading )
				continue;

			const qboolean awake = b3Body_IsAwake( t->body );
			if( !oldest || ( oldest_awake && !awake ) || ( awake == oldest_awake && t->born < oldest->born ))
			{
				oldest = t;
				oldest_awake = awake;
			}
		}

		if( !oldest )
			return;

		oldest->fading = true;
		oldest->tent->die = Q_min( oldest->tent->die, cl.time + 1.0f );
		SetBits( oldest->tent->flags, FTENT_FADEOUT );
		clphys.num_fading++;
	}
}

void CL_Physics_TempEntSpawn( TEMPENTITY *tent, int index, qboolean shell )
{
	if( !tent || !tent->entity.model || tent->entity.model->type != mod_studio )
		return;

	if( shell ? !cl_phys_shells.value : !cl_phys_debris.value )
		return;

	if( !CL_Physics_Ready( ))
		return;

	cl_phys_tent_t *t = CL_Physics_SlotFor( index );
	if( !t )
		return;

	CL_Physics_FreeTent( t );
	CL_Physics_MakeRoom();

	const b3HullData *hull = Phys_StudioHull( clphys.world, tent->entity.model, tent->entity.curstate.body );
	if( !hull )
		return;

	b3BodyDef def = b3DefaultBodyDef();
	const vec3_t *avel = &tent->entity.baseline.angles;

	def.type = b3_dynamicBody;
	def.position = Phys_Metres( tent->entity.origin );
	def.rotation = Phys_QuatFromAngles( tent->entity.angles, true );
	def.linearVelocity = Phys_Metres( tent->entity.baseline.origin );
	def.angularVelocity = (b3Vec3){ DEG2RAD( (*avel)[2] ), DEG2RAD( (*avel)[0] ), DEG2RAD( (*avel)[1] ) };
	def.angularDamping = shell ? 0.4f : 0.2f; // round shells would roll on forever
	def.userData = t;
	def.sleepThreshold = 0.1f; // m/s: small pieces under HL's gravity jitter just above the default
	def.isBullet = shell; // small and fast: no tunnelling through thin floors

	const b3BodyId body = b3CreateBody( Phys_WorldId( clphys.world ), &def );
	b3ShapeDef shape = Phys_ShapeDef( PHYS_CAT_DEBRIS, shell ? 0.5f : 0.6f, shell ? 0.25f : 0.15f );

	shape.density = shell ? 4000.0f : 600.0f;
	if( shell )
		shape.baseMaterial.rollingResistance = 0.2f;
	b3CreateHullShape( body, &shape, hull );

	// they come to rest now, so they're seen lying there: stay a while, then fade
	if( cl_phys_lifetime.value <= 0.0f )
		tent->die = cl.time + 1e6; // until the limit makes room for newer ones
	else tent->die = Q_max( tent->die, cl.time + cl_phys_lifetime.value + COM_RandomFloat( 0.0f, 1.0f ));
	SetBits( tent->flags, FTENT_FADEOUT );
	if( !tent->entity.baseline.renderamt )
		tent->entity.baseline.renderamt = tent->entity.curstate.renderamt; // shells have none to fade from

	t->tent = tent;
	t->body = body;
	t->kind = shell ? CL_PHYS_SHELL : CL_PHYS_DEBRIS;
	t->born = cl.time;
	clphys.num_bodies++;
}

void CL_Physics_TempEntFree( int index )
{
	CL_Ragdoll_TempEntFree( index );

	cl_phys_tent_t *t = CL_Physics_SlotFor( index );

	if( t )
		CL_Physics_FreeTent( t );
}

// before the game updates them: where Box3D has them, and nothing to move them by
void CL_Physics_TempEntsBeforeUpdate( void )
{
	if( !clphys.world )
		return;

	for( int i = 0; i < clphys.max_tents; i++ )
	{
		cl_phys_tent_t *t = &clphys.tents[i];

		if( t->kind == CL_PHYS_NONE )
			continue;

		TEMPENTITY *tent = t->tent;
		const b3WorldTransform xf = b3Body_GetTransform( t->body );

		Phys_Units( xf.p, tent->entity.origin );
		Phys_AnglesFromQuat( xf.q, tent->entity.angles, true );

		// out of the map (pushed through a wall): gone
		if( tent->entity.origin[2] < clphys.worldmodel->mins[2] - 64.0f )
		{
			tent->die = cl.time;
			ClearBits( tent->flags, FTENT_FADEOUT );
			CL_Physics_FreeTent( t );
			continue;
		}

		CL_Physics_Water( t, tent->entity.origin );

		VectorClear( tent->entity.baseline.origin );
		VectorClear( tent->entity.baseline.angles );
		ClearBits( tent->flags, FTENT_GRAVITY|FTENT_SLOWGRAVITY|FTENT_ROTATE|FTENT_COLLIDEWORLD|FTENT_COLLIDEALL|FTENT_COLLIDEKILL|FTENT_SINEWAVE|FTENT_SPIRAL );
		t->alive = false;
	}
}

// after the game updated them: the ones it let go of are let go here too
void CL_Physics_TempEntsAfterUpdate( TEMPENTITY *active, TEMPENTITY *pool )
{
	CL_Ragdoll_TempEnts( active, pool, clphys.max_tents ? clphys.max_tents : GI->max_tents );

	if( !clphys.world )
		return;

	for( TEMPENTITY *p = active; p; p = p->next )
	{
		cl_phys_tent_t *t = CL_Physics_SlotFor( p - pool );

		if( t && t->tent == p )
			t->alive = true;
	}

	for( int i = 0; i < clphys.max_tents; i++ )
	{
		cl_phys_tent_t *t = &clphys.tents[i];

		if( t->kind != CL_PHYS_NONE && !t->alive )
			CL_Physics_FreeTent( t );
	}
}

/*
==============================================================================

PUSHES

==============================================================================
*/
void CL_Physics_Explosion( const vec3_t origin, float scale )
{
	if( !clphys.world )
		return;

	b3ExplosionDef def = b3DefaultExplosionDef();
	const float radius = bound( 120.0f, 80.0f + scale * 6.0f, 400.0f );

	def.maskBits = PHYS_CAT_DYNAMIC;
	def.position = Phys_Metres( origin );
	def.radius = radius * PHYS_SCALE;
	def.falloff = radius * 0.5f * PHYS_SCALE;
	def.impulsePerArea = 12.0f;
	b3World_Explode( Phys_WorldId( clphys.world ), &def );
	CL_Ragdoll_RecordBlast( origin, radius ); // for the ones it kills
}

void CL_Physics_BeginEvent( void )
{
	clphys.in_event++;
}

void CL_Physics_EndEvent( void )
{
	clphys.in_event--;
}

// a weapon event's trace: what it passes through gets a push
void CL_Physics_EventTrace( const vec3_t start, const vec3_t end )
{
	if( !clphys.world || clphys.in_event <= 0 )
		return;

	CL_Ragdoll_RecordShot( start, end ); // for the ones it kills

	vec3_t delta;
	VectorSubtract( end, start, delta );

	b3QueryFilter filter = b3DefaultQueryFilter();
	filter.maskBits = PHYS_CAT_DYNAMIC;

	const b3Vec3 from = Phys_Metres( start ), translation = Phys_Metres( delta );
	const b3RayResult hit = b3World_CastRayClosest( Phys_WorldId( clphys.world ), from, translation, filter );

	if( !hit.hit )
		return;

	const b3BodyId body = b3Shape_GetBody( hit.shapeId );
	if( b3Body_GetType( body ) != b3_dynamicBody )
		return;

	VectorNormalize( delta );
	const b3Vec3 dir = { delta[0], delta[1], delta[2] };
	const qboolean ragdoll = FBitSet( b3Shape_GetFilter( hit.shapeId ).categoryBits, PHYS_CAT_RAGDOLL );
	b3Body_ApplyLinearImpulse( body, b3MulSV( ragdoll ? CL_Ragdoll_BulletImpulse() : CL_PHYS_BULLET_IMPULSE, dir ), hit.point, true );
}

// phys_test [model|shell] [count]: debris thrown from in front of the view, for trying settings
static void CL_Physics_Test_f( void )
{
	const qboolean shell = Cmd_Argc() > 1 && !Q_stricmp( Cmd_Argv( 1 ), "shell" );
	const char *name = shell ? "models/shell.mdl" : Cmd_Argc() > 1 ? Cmd_Argv( 1 ) : "models/woodgibs.mdl";
	const int count = Cmd_Argc() > 2 ? Q_atoi( Cmd_Argv( 2 )) : 12;
	int index = 0;

	for( int i = 1; i <= cl.nummodels && !index; i++ )
	{
		if( cl.models[i] && !Q_stricmp( cl.models[i]->name, name ))
			index = i;
	}

	if( !index )
	{
		Con_Printf( "phys_test: %s isn't loaded on this map\n", name );
		return;
	}

	vec3_t forward, right, up, pos, dir;

	AngleVectors( cl.viewangles, forward, right, up );
	VectorMA( cl.simorg, 64.0f, forward, pos );
	pos[2] += cl.viewheight[2];
	VectorScale( forward, 150.0f, dir );
	dir[2] += 120.0f;

	if( shell )
	{
		for( int i = 0; i < count; i++ )
		{
			const vec3_t angles = { 0.0f, cl.viewangles[YAW], 0.0f };
			vec3_t v;

			VectorMA( dir, COM_RandomFloat( -60.0f, 60.0f ), right, v );
			R_TempModel( pos, v, angles, 10.0f, index, TE_BOUNCE_SHELL );
		}
	}
	else
	{
		const vec3_t size = { 24.0f, 24.0f, 24.0f };
		R_BreakModel( pos, size, dir, 80.0f, 10.0f, count, index, BREAK_WOOD );
	}
}

/*
==============================================================================

INIT

==============================================================================
*/
void CL_Physics_Init( void )
{
	Cvar_RegisterVariable( &cl_phys_debris );
	Cvar_RegisterVariable( &cl_phys_shells );
	Cvar_RegisterVariable( &cl_phys_max );
	Cvar_RegisterVariable( &cl_phys_lifetime );
	Cvar_RegisterVariable( &cl_phys_debug );
	Cmd_AddCommand( "phys_test", CL_Physics_Test_f, "throw debris (a model, default woodgibs) or shells (\"shell\") from in front of you" );
	clphys.pool = Mem_AllocPool( "Client Physics" );
	CL_Ragdoll_Init( clphys.pool );
}

void CL_Physics_Shutdown( void )
{
	CL_Physics_Clear();
	CL_Ragdoll_Shutdown();
	if( clphys.pool )
		Mem_FreePool( &clphys.pool );
	memset( &clphys, 0, sizeof( clphys ));
}

// for perf_log
void CL_Physics_Counts( int *bodies, int *awake )
{
	*bodies = clphys.num_bodies;
	*awake = clphys.world ? b3World_GetAwakeBodyCount( Phys_WorldId( clphys.world )) : 0;
}
