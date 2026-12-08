/*
cl_ragdoll.c - Box3D ragdolls for dying characters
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

/*
A studio entity playing a death sequence (any game's monsters and players, and CS's
client-side corpses) goes limp: the renderer hands its bones over while drawing it
(CL_StudioPose), and once it has two poses the ragdoll is built from them, a body for
each hitbox, joined at the bones. From then on the renderer draws the bodies' pose.

It's only seen: the game still has the entity where it was, and nothing it does is
changed. The ragdoll stays while the entity is there with its model and a death
sequence; one that loses its entity waits a while to be taken over by another with the
same model where it lies (the body queue of HL's multiplayer, CS's corpses), or a
corpse coming back into view.
*/

static CVAR_DEFINE_AUTO( cl_ragdolls, "1", FCVAR_ARCHIVE, "dying characters go limp and fall with Box3D physics" );
static CVAR_DEFINE_AUTO( cl_ragdoll_max, "16", FCVAR_ARCHIVE, "most ragdolls that can move at once; past it the oldest resting one freezes where it lies" );
static CVAR_DEFINE_AUTO( cl_ragdoll_delay, "0", FCVAR_ARCHIVE, "seconds of the death animation played before going limp" );
static CVAR_DEFINE_AUTO( cl_ragdoll_exclude, "nihilanth", FCVAR_ARCHIVE, "models that keep their death animation (bosses whose death is a show): names or parts of names, separated by spaces or commas" );
static CVAR_DEFINE_AUTO( cl_ragdoll_stiffness, "1", FCVAR_ARCHIVE, "how stiffly ragdolls' joints bend: 0 is limp, 1 the default, higher stiffer" );

#define RD_MAX_SLOTS      64
#define RD_MAX_BODIES     24
#define RD_ORPHAN_TIME    10.0  // seconds a ragdoll without its entity waits to be taken over
#define RD_ADOPT_DIST     96.0f // units between a ragdoll and a new corpse taking it over
#define RD_MAX_SPEED      400.0f // units/s, the most a body starts with from the animation
#define RD_MAX_SPIN       15.0f // rad/s
#define RD_SHIELD_GROUP   8     // CS: the shield's hitbox
#define RD_RECENT         16
#define RD_RECENT_TIME    0.5   // seconds a shot or blast still pushes a ragdoll made after it
#define RD_BULLET_IMPULSE 15.0f // N s
#define RD_WATER_DAMPING  3.0f
#define RD_JOINT_FRICTION 2.0f  // N m for each kg of limb, at cl_ragdoll_stiffness 1
#define RD_TOUCH_MARGIN   0.01f // m: limbs this close when it dies never collide (they'd fly apart)

// a body's shape as GJK takes it, for finding the limbs that overlap
typedef struct
{
	b3Vec3 points[8];
	int    count;
	float  radius;
} rd_proxy_t;

typedef enum
{
	RD_FREE = 0,
	RD_PENDING, // a death seen: gathering poses
	RD_FAILED,  // the model can't be one: don't try again
	RD_ACTIVE,  // simulated
	RD_FROZEN,  // past the limit: its last pose kept
} rd_state_t;

typedef struct
{
	rd_state_t   state;
	cl_entity_t *ent;     // NULL: lost its entity, waiting to be taken over
	qboolean     tent;    // the entity is a temp entity's
	qboolean     present; // a temp entity's: still in the active list
	model_t     *model;
	double       start;   // the death first seen
	double       born;
	double       lost;
	qboolean     in_water;

	int          numbones;
	matrix3x4    pose[MAXSTUDIOBONES]; // the last pose: the animation's while pending, the bodies' after
	matrix3x4    prev[MAXSTUDIOBONES];
	double       pose_time, prev_time;

	int          numbodies;
	b3BodyId     bodies[RD_MAX_BODIES];
	int          body_bone[RD_MAX_BODIES];
	int          bone_body[MAXSTUDIOBONES];    // the body each bone moves with
	b3Transform  bone_local[MAXSTUDIOBONES];   // and where it is on it
} cl_ragdoll_t;

typedef struct
{
	vec3_t start, dir;
	float  length;
	double time;
} rd_shot_t;

typedef struct
{
	vec3_t origin;
	float  radius;
	double time;
} rd_blast_t;

static struct
{
	cl_ragdoll_t *slots;
	TEMPENTITY   *tent_pool;
	int           max_tents;

	rd_shot_t     shots[RD_RECENT];
	int           next_shot;
	rd_blast_t    blasts[RD_RECENT];
	int           next_blast;
} clrd;

/*
==============================================================================

SLOTS

==============================================================================
*/
static void CL_Ragdoll_DestroyBodies( cl_ragdoll_t *r )
{
	if( CL_Physics_World( false ))
	{
		for( int i = 0; i < r->numbodies; i++ )
		{
			if( b3Body_IsValid( r->bodies[i] ))
				b3DestroyBody( r->bodies[i] ); // and its joints
		}
	}
	r->numbodies = 0;
}

static void CL_Ragdoll_Free( cl_ragdoll_t *r )
{
	CL_Ragdoll_DestroyBodies( r );
	r->state = RD_FREE;
	r->ent = NULL;
}

static void CL_Ragdoll_Freeze( cl_ragdoll_t *r )
{
	CL_Ragdoll_DestroyBodies( r );
	r->state = RD_FROZEN;
}

// its entity is gone or no longer dead: wait to be taken over
static void CL_Ragdoll_Detach( cl_ragdoll_t *r )
{
	if( r->state != RD_ACTIVE && r->state != RD_FROZEN )
	{
		CL_Ragdoll_Free( r );
		return;
	}

	r->ent = NULL;
	r->lost = cl.time;
	for( int i = 0; i < r->numbodies; i++ )
		b3Body_Disable( r->bodies[i] ); // not there to push anything around
}

void CL_Ragdoll_Clear( void )
{
	if( !clrd.slots )
		return;

	for( int i = 0; i < RD_MAX_SLOTS; i++ )
		CL_Ragdoll_Free( &clrd.slots[i] );
}

static cl_ragdoll_t *CL_Ragdoll_Find( const cl_entity_t *ent )
{
	if( !clrd.slots || !ent )
		return NULL;

	for( int i = 0; i < RD_MAX_SLOTS; i++ )
	{
		if( clrd.slots[i].state != RD_FREE && clrd.slots[i].ent == ent )
			return &clrd.slots[i];
	}

	return NULL;
}

qboolean CL_Ragdoll_Has( const cl_entity_t *ent )
{
	const cl_ragdoll_t *r = CL_Ragdoll_Find( ent );
	return r && ( r->state == RD_ACTIVE || r->state == RD_FROZEN || r->state == RD_PENDING );
}

static cl_ragdoll_t *CL_Ragdoll_Alloc( void )
{
	cl_ragdoll_t *oldest = NULL;

	for( int i = 0; i < RD_MAX_SLOTS; i++ )
	{
		cl_ragdoll_t *r = &clrd.slots[i];

		if( r->state == RD_FREE )
			return r;

		// the one lost longest, or failing that the oldest frozen one
		if( !r->ent && ( !oldest || oldest->ent || r->lost < oldest->lost ))
			oldest = r;
		else if( r->state == RD_FROZEN && ( !oldest || ( oldest->ent && r->born < oldest->born )))
			oldest = r;
	}

	if( oldest )
		CL_Ragdoll_Free( oldest );
	return oldest;
}

// past the limit, the oldest one at rest (or failing that the oldest) stops moving
static void CL_Ragdoll_MakeRoom( void )
{
	const int limit = Q_max( 1, (int)cl_ragdoll_max.value );

	while( 1 )
	{
		cl_ragdoll_t *oldest = NULL;
		qboolean oldest_awake = true;
		int active = 0;

		for( int i = 0; i < RD_MAX_SLOTS; i++ )
		{
			cl_ragdoll_t *r = &clrd.slots[i];

			if( r->state != RD_ACTIVE )
				continue;

			active++;
			const qboolean awake = r->numbodies && b3Body_IsAwake( r->bodies[0] );
			if( !oldest || ( oldest_awake && !awake ) || ( awake == oldest_awake && r->born < oldest->born ))
			{
				oldest = r;
				oldest_awake = awake;
			}
		}

		if( active < limit || !oldest )
			return;

		CL_Ragdoll_Freeze( oldest );
	}
}

/*
==============================================================================

BUILDING

==============================================================================
*/
// a model in cl_ragdoll_exclude
static qboolean CL_Ragdoll_Excluded( const model_t *model )
{
	const char *list = cl_ragdoll_exclude.string;
	char word[64];

	while( *list )
	{
		int len = 0;

		while( *list == ' ' || *list == ',' || *list == ';' )
			list++;
		while( *list && *list != ' ' && *list != ',' && *list != ';' && len < (int)sizeof( word ) - 1 )
			word[len++] = *list++;
		while( *list && *list != ' ' && *list != ',' && *list != ';' )
			list++; // too long: cut

		word[len] = '\0';
		if( len && Q_stristr( model->name, word ))
			return true;
	}

	return false;
}

static qboolean CL_Ragdoll_IsDeath( const cl_entity_t *ent, const studiohdr_t *hdr )
{
	const int seq = ent->curstate.sequence;

	if( seq < 0 || seq >= hdr->numseq )
		return false;

	const mstudioseqdesc_t *desc = (const mstudioseqdesc_t *)((const byte *)hdr + hdr->seqindex ) + seq;

	switch( desc->activity )
	{
	case 36: // ACT_DIESIMPLE
	case 37: // ACT_DIEBACKWARD
	case 38: // ACT_DIEFORWARD
	case 39: // ACT_DIEVIOLENT
	case 66: // ACT_DIE_HEADSHOT
	case 67: // ACT_DIE_CHESTSHOT
	case 68: // ACT_DIE_GUTSHOT
	case 69: // ACT_DIE_BACKSHOT
		return true;
	}

	return false;
}

static b3Transform CL_Ragdoll_Transform( const matrix3x4 m )
{
	vec3_t origin;

	Matrix3x4_OriginFromMatrix( m, origin );
	return (b3Transform){ Phys_Metres( origin ), Phys_QuatFromMatrix( m ) };
}

// how a bone moved from one pose to the next
static void CL_Ragdoll_Velocity( const matrix3x4 from, const matrix3x4 to, float dt, b3Vec3 *linear, b3Vec3 *angular )
{
	const b3Transform a = CL_Ragdoll_Transform( from ), b = CL_Ragdoll_Transform( to );
	b3Vec3 v = b3MulSV( 1.0f / dt, b3Sub( b.p, a.p ));
	const float max_speed = RD_MAX_SPEED * PHYS_SCALE;

	if( b3Length( v ) > max_speed )
		v = b3MulSV( max_speed, b3Normalize( v ));
	*linear = v;

	b3Quat dq = b3MulQuat( b.q, b3Conjugate( a.q ));
	if( dq.s < 0.0f )
		dq = b3NegateQuat( dq );

	const float sin_half = b3Length( dq.v );
	if( sin_half < 1e-5f )
	{
		*angular = b3Vec3_zero;
		return;
	}

	const float angle = Q_min( 2.0f * atan2f( sin_half, dq.s ) / dt, RD_MAX_SPIN );
	*angular = b3MulSV( angle / sin_half, dq.v );
}

static qboolean CL_Ragdoll_NameHas( const mstudiobone_t *bone, const char *part )
{
	return Q_stristr( bone->name, part ) != NULL;
}

// the direction a bone runs in, in its own space: toward its first child, or along its hitbox
static b3Vec3 CL_Ragdoll_BoneAxis( const studiohdr_t *hdr, int bone, const mstudiobbox_t *box )
{
	const mstudiobone_t *pbones = (const mstudiobone_t *)((const byte *)hdr + hdr->boneindex );

	for( int i = bone + 1; i < hdr->numbones; i++ )
	{
		if( pbones[i].parent != bone )
			continue;

		const b3Vec3 d = { pbones[i].value[0], pbones[i].value[1], pbones[i].value[2] };
		if( b3Length( d ) > 0.5f )
			return b3Normalize( d );
	}

	const b3Vec3 c = { ( box->bbmin[0] + box->bbmax[0] ) * 0.5f, ( box->bbmin[1] + box->bbmax[1] ) * 0.5f, ( box->bbmin[2] + box->bbmax[2] ) * 0.5f };
	if( b3Length( c ) > 0.5f )
		return b3Normalize( c );

	return (b3Vec3){ 1.0f, 0.0f, 0.0f };
}

static void CL_Ragdoll_Shape( b3BodyId body, const mstudiobbox_t *box, rd_proxy_t *proxy )
{
	vec3_t half, center;
	int axis = 0;

	for( int i = 0; i < 3; i++ )
	{
		half[i] = Q_max( 1.0f, ( box->bbmax[i] - box->bbmin[i] ) * 0.5f );
		center[i] = ( box->bbmax[i] + box->bbmin[i] ) * 0.5f;
		if( half[i] > half[axis] )
			axis = i;
	}

	const float other1 = half[( axis + 1 ) % 3], other2 = half[( axis + 2 ) % 3];
	b3ShapeDef def = Phys_ShapeDef( PHYS_CAT_RAGDOLL, 0.7f, 0.05f );

	def.baseMaterial.rollingResistance = 0.05f;

	// long limbs are capsules, which roll and slide well; the rest boxes
	if( half[axis] > Q_max( other1, other2 ) * 1.4f )
	{
		const float radius = ( other1 + other2 ) * 0.5f;
		vec3_t c1, c2;

		VectorCopy( center, c1 );
		VectorCopy( center, c2 );
		c1[axis] -= half[axis] - radius;
		c2[axis] += half[axis] - radius;

		const b3Capsule capsule = { Phys_Metres( c1 ), Phys_Metres( c2 ), radius * PHYS_SCALE };
		b3CreateCapsuleShape( body, &def, &capsule );

		proxy->points[0] = capsule.center1;
		proxy->points[1] = capsule.center2;
		proxy->count = 2;
		proxy->radius = capsule.radius;
	}
	else
	{
		const b3BoxHull hull = b3MakeOffsetBoxHull( half[0] * PHYS_SCALE, half[1] * PHYS_SCALE, half[2] * PHYS_SCALE, Phys_Metres( center ));
		b3CreateHullShape( body, &def, &hull.base );

		for( int i = 0; i < 8; i++ )
		{
			const vec3_t corner =
			{
				center[0] + (( i & 1 ) ? half[0] : -half[0] ),
				center[1] + (( i & 2 ) ? half[1] : -half[1] ),
				center[2] + (( i & 4 ) ? half[2] : -half[2] ),
			};
			proxy->points[i] = Phys_Metres( corner );
		}
		proxy->count = 8;
		proxy->radius = 0.0f;
	}
}

// joint limits by bone, for the Bip01 skeletons of HL and CS; anything else gets the default
static void CL_Ragdoll_Limits( const mstudiobone_t *bone, float *cone, float *twist )
{
	if( CL_Ragdoll_NameHas( bone, "Spine" ) || CL_Ragdoll_NameHas( bone, "Pelvis" ))
		*cone = 20.0f, *twist = 12.0f;
	else if( CL_Ragdoll_NameHas( bone, "Neck" ) || CL_Ragdoll_NameHas( bone, "Head" ))
		*cone = 35.0f, *twist = 30.0f;
	else if( CL_Ragdoll_NameHas( bone, "Clavicle" ))
		*cone = 15.0f, *twist = 8.0f;
	else if( CL_Ragdoll_NameHas( bone, "UpperArm" ))
		*cone = 75.0f, *twist = 40.0f;
	else if( CL_Ragdoll_NameHas( bone, "Thigh" ))
		*cone = 60.0f, *twist = 15.0f;
	else if( CL_Ragdoll_NameHas( bone, "Hand" ) || CL_Ragdoll_NameHas( bone, "Foot" ))
		*cone = 35.0f, *twist = 15.0f;
	else *cone = 40.0f, *twist = 20.0f;

	*cone = DEG2RAD( *cone );
	*twist = DEG2RAD( *twist );
}

/*
Knees and elbows only bend one way. In a Bip01 skeleton they hinge about the calf's and
forearm's own z axis; which way they bend is found from the rest pose: a knee bends the
foot back (models face +x), an elbow the hand forward.
*/
static float CL_Ragdoll_HingeSign( const studiohdr_t *hdr, int bone, matrix3x4 *rest, qboolean knee )
{
	const mstudiobone_t *pbones = (const mstudiobone_t *)((const byte *)hdr + hdr->boneindex );

	for( int i = bone + 1; i < hdr->numbones; i++ )
	{
		if( pbones[i].parent != bone )
			continue;

		const vec3_t p = { pbones[i].value[0], pbones[i].value[1], pbones[i].value[2] };
		// turning p a little about z moves it by (-p.y, p.x, 0) in the bone's space
		const vec3_t move = { -p[1], p[0], 0.0f };
		vec3_t world;

		Matrix3x4_VectorRotate( rest[bone], move, world );
		if( fabsf( world[0] ) > 0.01f )
			return ( knee ? -world[0] : world[0] ) > 0.0f ? 1.0f : -1.0f;
	}

	return 1.0f;
}

static void CL_Ragdoll_Joint( cl_ragdoll_t *r, const studiohdr_t *hdr, matrix3x4 *rest, int parent, int child, const mstudiobbox_t *box )
{
	const mstudiobone_t *pbones = (const mstudiobone_t *)((const byte *)hdr + hdr->boneindex );
	const mstudiobone_t *bone = &pbones[r->body_bone[child]];
	const b3BodyId a = r->bodies[parent], b = r->bodies[child];
	const b3Transform xa = CL_Ragdoll_Transform( r->pose[r->body_bone[parent]] );
	const b3Transform xb = CL_Ragdoll_Transform( r->pose[r->body_bone[child]] );
	const b3Quat rest_a = Phys_QuatFromMatrix( rest[r->body_bone[parent]] );
	const b3Quat rest_b = Phys_QuatFromMatrix( rest[r->body_bone[child]] );
	const b3Quat rest_rel = b3InvMulQuat( rest_a, rest_b ); // the child's turn from its parent, at rest
	const b3Vec3 anchor = b3InvRotateVector( xa.q, b3Sub( xb.p, xa.p ));
	// joint friction: limbs bend under their weight, but slowly, and hold where they come to rest
	const float friction = RD_JOINT_FRICTION * Q_max( 0.0f, cl_ragdoll_stiffness.value ) * b3Body_GetMass( b );

	const qboolean knee = CL_Ragdoll_NameHas( bone, "Calf" );
	if( knee || CL_Ragdoll_NameHas( bone, "Forearm" ))
	{
		const float sign = CL_Ragdoll_HingeSign( hdr, r->body_bone[child], rest, knee );
		b3RevoluteJointDef def = b3DefaultRevoluteJointDef();

		def.base.bodyIdA = a;
		def.base.bodyIdB = b;
		def.base.localFrameA = (b3Transform){ anchor, rest_rel };
		def.base.localFrameB = b3Transform_identity;
		def.enableLimit = true;
		def.lowerAngle = sign > 0.0f ? DEG2RAD( -3.0f ) : DEG2RAD( -130.0f );
		def.upperAngle = sign > 0.0f ? DEG2RAD( 130.0f ) : DEG2RAD( 3.0f );
		def.enableMotor = true;
		def.maxMotorTorque = friction;
		b3CreateRevoluteJoint( Phys_WorldId( CL_Physics_World( false )), &def );
		return;
	}

	// the cone opens around the bone's rest direction, the twist turns about the bone
	const b3Vec3 axis = CL_Ragdoll_BoneAxis( hdr, r->body_bone[child], box );
	const b3Quat to_axis = b3ComputeQuatBetweenUnitVectors( (b3Vec3){ 0.0f, 0.0f, 1.0f }, axis );
	b3SphericalJointDef def = b3DefaultSphericalJointDef();
	float cone, twist;

	CL_Ragdoll_Limits( bone, &cone, &twist );

	def.base.bodyIdA = a;
	def.base.bodyIdB = b;
	def.base.localFrameA = (b3Transform){ anchor, b3MulQuat( rest_rel, to_axis ) };
	def.base.localFrameB = (b3Transform){ b3Vec3_zero, to_axis };
	def.enableConeLimit = true;
	def.coneAngle = cone;
	def.enableTwistLimit = true;
	def.lowerTwistAngle = -twist;
	def.upperTwistAngle = twist;
	def.enableMotor = true;
	def.maxMotorTorque = friction;
	b3CreateSphericalJoint( Phys_WorldId( CL_Physics_World( false )), &def );
}

// limbs overlapping in the death pose would push each other apart hard: those pairs never
// collide (jointed neighbours don't anyway); the rest do, so legs and arms can't pass through
static void CL_Ragdoll_SelfCollision( cl_ragdoll_t *r, const rd_proxy_t *proxies, const int *body_parent )
{
	const b3WorldId world = Phys_WorldId( CL_Physics_World( false ));
	b3Transform xf[RD_MAX_BODIES];
	int filtered = 0;

	for( int i = 0; i < r->numbodies; i++ )
		xf[i] = CL_Ragdoll_Transform( r->pose[r->body_bone[i]] );

	for( int i = 0; i < r->numbodies; i++ )
	{
		for( int j = i + 1; j < r->numbodies; j++ )
		{
			if( body_parent[j] == i || body_parent[i] == j )
				continue;

			b3DistanceInput input = { 0 };
			b3SimplexCache cache = { 0 };

			input.proxyA = (b3ShapeProxy){ proxies[i].points, proxies[i].count, proxies[i].radius };
			input.proxyB = (b3ShapeProxy){ proxies[j].points, proxies[j].count, proxies[j].radius };
			input.transform = b3InvMulTransforms( xf[i], xf[j] );
			input.useRadii = true;

			const b3DistanceOutput out = b3ShapeDistance( &input, &cache, NULL, 0 );
			if( out.distance > RD_TOUCH_MARGIN )
				continue;

			b3FilterJointDef def = b3DefaultFilterJointDef();
			def.base.bodyIdA = r->bodies[i];
			def.base.bodyIdB = r->bodies[j];
			b3CreateFilterJoint( world, &def );
			filtered++;
		}
	}

	if( Cvar_VariableValue( "cl_phys_debug" ) >= 2 )
		Con_Printf( "ragdoll: %d limb pairs touching at death don't collide\n", filtered );
}

// shots and blasts from just before it died: they're what killed it
static void CL_Ragdoll_RecentPushes( cl_ragdoll_t *r )
{
	const b3WorldId world = Phys_WorldId( CL_Physics_World( false ));

	for( int i = 0; i < RD_RECENT; i++ )
	{
		const rd_shot_t *s = &clrd.shots[i];

		if( s->time <= 0.0 || cl.time - s->time > RD_RECENT_TIME )
			continue;

		vec3_t delta;
		VectorScale( s->dir, s->length + 32.0f, delta );

		b3QueryFilter filter = b3DefaultQueryFilter();
		filter.maskBits = PHYS_CAT_RAGDOLL;

		const b3RayResult hit = b3World_CastRayClosest( world, Phys_Metres( s->start ), Phys_Metres( delta ), filter );
		if( !hit.hit )
			continue;

		const b3BodyId body = b3Shape_GetBody( hit.shapeId );
		if( b3Body_GetUserData( body ) != r )
			continue;

		const b3Vec3 dir = { s->dir[0], s->dir[1], s->dir[2] };
		b3Body_ApplyLinearImpulse( body, b3MulSV( RD_BULLET_IMPULSE, dir ), hit.point, true );
	}

	for( int i = 0; i < RD_RECENT; i++ )
	{
		const rd_blast_t *e = &clrd.blasts[i];

		if( e->time <= 0.0 || cl.time - e->time > RD_RECENT_TIME )
			continue;

		for( int j = 0; j < r->numbodies; j++ )
		{
			vec3_t pos, d;

			Phys_Units( b3Body_GetPosition( r->bodies[j] ), pos );
			VectorSubtract( pos, e->origin, d );

			const float dist = VectorNormalizeLength( d );
			if( dist >= e->radius )
				continue;

			// thrown away and up, harder the nearer
			d[2] += 0.5f;
			VectorNormalize( d );

			const float speed = 8.0f * ( 1.0f - dist / e->radius ); // m/s
			const b3Vec3 dir = { d[0], d[1], d[2] };
			b3Body_ApplyLinearImpulseToCenter( r->bodies[j], b3MulSV( speed * b3Body_GetMass( r->bodies[j] ), dir ), true );
		}
	}
}

static qboolean CL_Ragdoll_Build( cl_ragdoll_t *r, const studiohdr_t *hdr )
{
	phys_world_t *pw = CL_Physics_World( true );
	if( !pw || hdr->numhitboxes <= 0 )
		return false;

	const mstudiobone_t *pbones = (const mstudiobone_t *)((const byte *)hdr + hdr->boneindex );
	const mstudiobbox_t *boxes = (const mstudiobbox_t *)((const byte *)hdr + hdr->hitboxindex );
	int bone_box[MAXSTUDIOBONES];
	int count = 0;

	for( int i = 0; i < r->numbones; i++ )
		bone_box[i] = -1;

	for( int i = 0; i < hdr->numhitboxes; i++ )
	{
		const int bone = boxes[i].bone;

		if( boxes[i].group == RD_SHIELD_GROUP || bone < 0 || bone >= r->numbones || bone_box[bone] >= 0 )
			continue;

		if( count >= RD_MAX_BODIES )
			break;

		bone_box[bone] = i;
		count++;
	}

	if( count < 2 )
		return false; // a box, not a body

	CL_Ragdoll_MakeRoom();

	matrix3x4 rest[MAXSTUDIOBONES];
	Phys_StudioRestBones( hdr, rest );

	const float dt = r->pose_time - r->prev_time;
	rd_proxy_t proxies[RD_MAX_BODIES];
	int body_parent[RD_MAX_BODIES];

	// a body for each hitbox, where its bone is
	r->numbodies = 0;
	for( int i = 0; i < r->numbones; i++ )
	{
		r->bone_body[i] = -1;

		if( bone_box[i] < 0 )
			continue;

		const b3Transform xf = CL_Ragdoll_Transform( r->pose[i] );
		b3BodyDef def = b3DefaultBodyDef();

		def.type = b3_dynamicBody;
		def.position = xf.p;
		def.rotation = xf.q;
		def.linearDamping = 0.05f;
		def.angularDamping = 0.6f;
		def.sleepThreshold = 0.08f;
		def.userData = r;
		CL_Ragdoll_Velocity( r->prev[i], r->pose[i], dt, &def.linearVelocity, &def.angularVelocity );

		const b3BodyId body = b3CreateBody( Phys_WorldId( pw ), &def );
		CL_Ragdoll_Shape( body, &boxes[bone_box[i]], &proxies[r->numbodies] );

		r->bone_body[i] = r->numbodies;
		r->body_bone[r->numbodies] = i;
		r->bodies[r->numbodies++] = body;
		r->bone_local[i] = b3Transform_identity;
	}

	// each joined to the nearest of its bone's ancestors with a body (or the first body)
	for( int n = 1; n < r->numbodies; n++ )
	{
		int parent = 0;

		for( int b = pbones[r->body_bone[n]].parent; b >= 0; b = pbones[b].parent )
		{
			if( r->bone_body[b] >= 0 )
			{
				parent = r->bone_body[b];
				break;
			}
		}

		body_parent[n] = parent;
		CL_Ragdoll_Joint( r, hdr, rest, parent, n, &boxes[bone_box[r->body_bone[n]]] );
	}

	// the limbs collide with each other, except the ones already touching as it dies
	body_parent[0] = -1;
	CL_Ragdoll_SelfCollision( r, proxies, body_parent );

	// the bones without a body (fingers, the root) ride along with their nearest ancestor's
	for( int i = 0; i < r->numbones; i++ )
	{
		if( r->bone_body[i] >= 0 )
			continue;

		int body = 0;
		for( int b = pbones[i].parent; b >= 0; b = pbones[b].parent )
		{
			if( r->bone_body[b] >= 0 )
			{
				body = r->bone_body[b];
				break;
			}
		}

		r->bone_body[i] = body;
		r->bone_local[i] = b3InvMulTransforms( CL_Ragdoll_Transform( r->pose[r->body_bone[body]] ), CL_Ragdoll_Transform( r->pose[i] ));
	}

	r->state = RD_ACTIVE;
	r->born = cl.time;
	r->in_water = false;

	CL_Ragdoll_RecentPushes( r );

	if( Cvar_VariableValue( "cl_phys_debug" ) >= 2 )
	{
		vec3_t origin;
		Matrix3x4_OriginFromMatrix( r->pose[0], origin );
		Con_Printf( "ragdoll: %s, %d bodies of %d bones at %.0f %.0f %.0f%s\n", r->model->name, r->numbodies, r->numbones,
			origin[0], origin[1], origin[2], r->tent ? " (temp entity)" : "" );
	}
	return true;
}

/*
==============================================================================

POSES

==============================================================================
*/
static void CL_Ragdoll_ReadBodies( cl_ragdoll_t *r )
{
	b3Transform xf[RD_MAX_BODIES];

	for( int i = 0; i < r->numbodies; i++ )
	{
		const b3WorldTransform t = b3Body_GetTransform( r->bodies[i] );
		xf[i] = (b3Transform){ t.p, t.q };
	}

	for( int i = 0; i < r->numbones; i++ )
	{
		const b3Transform t = b3MulTransforms( xf[r->bone_body[i]], r->bone_local[i] );
		Phys_MatrixFromTransform( t.p, t.q, r->pose[i] );
	}
}

// a ragdoll that lost its entity, taken over by a new corpse of the same model where it lies
static cl_ragdoll_t *CL_Ragdoll_Adopt( cl_entity_t *ent, const matrix3x4 *bones )
{
	cl_ragdoll_t *best = NULL;
	float best_dist = RD_ADOPT_DIST;
	vec3_t root;

	Matrix3x4_OriginFromMatrix( bones[0], root );

	for( int i = 0; i < RD_MAX_SLOTS; i++ )
	{
		cl_ragdoll_t *r = &clrd.slots[i];

		if( r->ent || r->model != ent->model || ( r->state != RD_ACTIVE && r->state != RD_FROZEN ))
			continue;

		vec3_t origin;
		Matrix3x4_OriginFromMatrix( r->pose[0], origin );

		const float dist = VectorDistance( origin, root );
		if( dist < best_dist )
		{
			best = r;
			best_dist = dist;
		}
	}

	if( best )
	{
		best->ent = ent;
		best->tent = clrd.tent_pool && (const byte *)ent >= (const byte *)clrd.tent_pool && (const byte *)ent < (const byte *)( clrd.tent_pool + clrd.max_tents );
		best->present = true;
		for( int i = 0; i < best->numbodies; i++ )
			b3Body_Enable( best->bodies[i] );
	}

	return best;
}

static void CL_Ragdoll_WritePose( const cl_ragdoll_t *r, matrix3x4 *bones, int numbones )
{
	memcpy( bones, r->pose, sizeof( matrix3x4 ) * Q_min( numbones, r->numbones ));
}

/*
=============
CL_Ragdoll_StudioPose

the renderer's call for each studio entity it draws, with its bones: a ragdoll's bones
replace them (true); with no bones, only whether it's a ragdoll
=============
*/
qboolean CL_Ragdoll_StudioPose( cl_entity_t *ent, const studiohdr_t *hdr, matrix3x4 *bones, int numbones )
{
	cl_ragdoll_t *r = CL_Ragdoll_Find( ent );

	if( !bones )
		return r && ( r->state == RD_ACTIVE || r->state == RD_FROZEN );

	if( !clrd.slots || !ent || !hdr || ent == &clgame.viewent || !ent->model || ent->model->type != mod_studio )
		return false;

	if( !cl_ragdolls.value )
	{
		if( r )
			CL_Ragdoll_Free( r );
		return false;
	}

	numbones = Q_min( numbones, MAXSTUDIOBONES );
	const qboolean dead = CL_Ragdoll_IsDeath( ent, hdr );

	// alive again, or another model in the slot
	if( r && ( !dead || r->model != ent->model || r->numbones != numbones ))
	{
		CL_Ragdoll_Detach( r );
		r = NULL;
	}

	if( !dead )
		return false;

	if( r && ( r->state == RD_ACTIVE || r->state == RD_FROZEN ))
	{
		CL_Ragdoll_WritePose( r, bones, numbones );
		return true;
	}

	if( r && r->state == RD_FAILED )
		return false;

	// a corpse the level designer posed (monster_*_dead) stays as posed: it never played the animation
	if( !r && ent->curstate.framerate == 0.0f && ent->curstate.frame == 0.0f )
		return false;

	// a boss whose death is its own show
	if( !r && CL_Ragdoll_Excluded( ent->model ))
		return false;

	if( !r )
	{
		r = CL_Ragdoll_Adopt( ent, bones );
		if( r )
		{
			CL_Ragdoll_WritePose( r, bones, numbones );
			return true;
		}

		r = CL_Ragdoll_Alloc();
		if( !r )
			return false;

		memset( r, 0, sizeof( *r ));
		r->state = RD_PENDING;
		r->ent = ent;
		r->model = ent->model;
		r->numbones = numbones;
		r->start = cl.time;
		r->present = true;
		r->tent = clrd.tent_pool && (const byte *)ent >= (const byte *)clrd.tent_pool && (const byte *)ent < (const byte *)( clrd.tent_pool + clrd.max_tents );
		if( Cvar_VariableValue( "cl_phys_debug" ) >= 2 )
			Con_Printf( "ragdoll: %s died (sequence %d)\n", ent->model->name, ent->curstate.sequence );
	}

	// pending: the last two poses, for how it was moving
	if( r->pose_time != cl.time )
	{
		memcpy( r->prev, r->pose, sizeof( matrix3x4 ) * numbones );
		r->prev_time = r->pose_time;
		memcpy( r->pose, bones, sizeof( matrix3x4 ) * numbones );
		r->pose_time = cl.time;
	}

	if( r->prev_time <= 0.0 || r->pose_time - r->prev_time < 0.001 || cl.time - r->start < cl_ragdoll_delay.value )
		return false;

	if( !CL_Ragdoll_Build( r, hdr ))
	{
		CL_Ragdoll_DestroyBodies( r );
		r->state = RD_FAILED;
		if( Cvar_VariableValue( "cl_phys_debug" ) >= 2 )
			Con_Printf( "ragdoll: %s can't be one (%d hitboxes)\n", r->model->name, hdr->numhitboxes );
		return false;
	}

	CL_Ragdoll_ReadBodies( r );
	CL_Ragdoll_WritePose( r, bones, numbones );
	return true;
}

/*
==============================================================================

FRAMES

==============================================================================
*/
static qboolean CL_Ragdoll_Present( const cl_ragdoll_t *r )
{
	const cl_entity_t *ent = r->ent;

	if( r->tent )
		return r->present;

	return ent->model == r->model && ent->curstate.messagenum == cl.parsecount && !FBitSet( ent->curstate.effects, EF_NODRAW );
}

// water slows what sinks in it
static void CL_Ragdoll_Water( cl_ragdoll_t *r )
{
	vec3_t origin;

	Phys_Units( b3Body_GetPosition( r->bodies[0] ), origin );

	const qboolean in_water = PM_CL_PointContents( origin, NULL ) <= CONTENTS_WATER;
	if( in_water == r->in_water )
		return;

	r->in_water = in_water;
	for( int i = 0; i < r->numbodies; i++ )
	{
		b3Body_SetLinearDamping( r->bodies[i], in_water ? RD_WATER_DAMPING : 0.05f );
		b3Body_SetAngularDamping( r->bodies[i], in_water ? RD_WATER_DAMPING : 0.6f );
	}
}

// after each step: the bodies' pose, and the ragdolls whose entities are gone
void CL_Ragdoll_Frame( void )
{
	if( !clrd.slots )
		return;

	for( int i = 0; i < RD_MAX_SLOTS; i++ )
	{
		cl_ragdoll_t *r = &clrd.slots[i];

		if( r->state == RD_FREE )
			continue;

		if( !r->ent )
		{
			if( cl.time - r->lost > RD_ORPHAN_TIME || cl.time < r->lost )
				CL_Ragdoll_Free( r );
			continue;
		}

		if( !CL_Ragdoll_Present( r ))
		{
			CL_Ragdoll_Detach( r );
			continue;
		}

		if( r->state != RD_ACTIVE )
			continue;

		CL_Ragdoll_ReadBodies( r );
		CL_Ragdoll_Water( r );

		if( Cvar_VariableValue( "cl_phys_debug" ) >= 3 && r->numbodies )
		{
			static double next;
			if( host.realtime >= next )
			{
				next = host.realtime + 0.5;
				for( int j = 0; j < r->numbodies; j++ )
				{
					vec3_t p;
					Phys_Units( b3Body_GetPosition( r->bodies[j] ), p );
					Con_Printf( "  ragdoll body %d (bone %d) at %.0f %.0f %.0f %s\n", j, r->body_bone[j], p[0], p[1], p[2], b3Body_IsAwake( r->bodies[j] ) ? "awake" : "asleep" );
				}
			}
		}

		// pushed out of the map
		vec3_t origin;
		Matrix3x4_OriginFromMatrix( r->pose[0], origin );
		if( cl.worldmodel && origin[2] < cl.worldmodel->mins[2] - 64.0f )
			CL_Ragdoll_Freeze( r );
	}
}

// the temp entities still in use: their corpses stay
void CL_Ragdoll_TempEnts( TEMPENTITY *active, TEMPENTITY *pool, int max_tents )
{
	if( !clrd.slots )
		return;

	clrd.tent_pool = pool;
	clrd.max_tents = max_tents;

	for( int i = 0; i < RD_MAX_SLOTS; i++ )
	{
		if( clrd.slots[i].tent )
			clrd.slots[i].present = false;
	}

	for( TEMPENTITY *p = active; p; p = p->next )
	{
		cl_ragdoll_t *r = CL_Ragdoll_Find( &p->entity );
		if( r && r->tent )
			r->present = true;
	}
}

// a temp entity slot made into something new
void CL_Ragdoll_TempEntFree( int index )
{
	if( !clrd.tent_pool || index < 0 || index >= clrd.max_tents )
		return;

	cl_ragdoll_t *r = CL_Ragdoll_Find( &clrd.tent_pool[index].entity );
	if( r )
		CL_Ragdoll_Detach( r );
}

int CL_Ragdoll_Count( int *active )
{
	int count = 0;

	*active = 0;
	if( !clrd.slots )
		return 0;

	for( int i = 0; i < RD_MAX_SLOTS; i++ )
	{
		const cl_ragdoll_t *r = &clrd.slots[i];

		if( r->state == RD_ACTIVE || r->state == RD_FROZEN )
		{
			count++;
			if( r->state == RD_ACTIVE && r->numbodies && b3Body_IsAwake( r->bodies[0] ))
				( *active )++;
		}
	}

	return count;
}

/*
==============================================================================

PUSHES

==============================================================================
*/
void CL_Ragdoll_RecordShot( const vec3_t start, const vec3_t end )
{
	rd_shot_t *s = &clrd.shots[clrd.next_shot++ % RD_RECENT];

	VectorCopy( start, s->start );
	VectorSubtract( end, start, s->dir );
	s->length = VectorNormalizeLength( s->dir );
	s->time = cl.time;
}

void CL_Ragdoll_RecordBlast( const vec3_t origin, float radius )
{
	rd_blast_t *e = &clrd.blasts[clrd.next_blast++ % RD_RECENT];

	VectorCopy( origin, e->origin );
	e->radius = radius;
	e->time = cl.time;
}

float CL_Ragdoll_BulletImpulse( void )
{
	return RD_BULLET_IMPULSE;
}

/*
==============================================================================

INIT

==============================================================================
*/
void CL_Ragdoll_Init( poolhandle_t pool )
{
	Cvar_RegisterVariable( &cl_ragdolls );
	Cvar_RegisterVariable( &cl_ragdoll_max );
	Cvar_RegisterVariable( &cl_ragdoll_delay );
	Cvar_RegisterVariable( &cl_ragdoll_stiffness );
	Cvar_RegisterVariable( &cl_ragdoll_exclude );
	clrd.slots = Mem_Calloc( pool, sizeof( *clrd.slots ) * RD_MAX_SLOTS );
}

void CL_Ragdoll_Shutdown( void )
{
	memset( &clrd, 0, sizeof( clrd ));
}
