/*
phys_world.c - Box3D worlds for the client and server physics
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
#include "mod_local.h"
#include "studio.h"
#include "phys_world.h"

/*
The map is one static triangle mesh. The game's moving solids are kinematic bodies that
follow it: brush entities as the convex solid regions of their BSP tree (Box3D only makes
mesh contacts against static bodies), players and monsters as capsules. Debris, gibs and
ragdolls are dynamic bodies the client and server modules add.
*/

#define PHYS_MAX_BRUSH_HULLS  128  // convex pieces of one brush model, past which it's a box
#define PHYS_MAX_REGION_PLANES 64
#define PHYS_MAX_STUDIO_POINTS 2048
#define PHYS_TELEPORT_DIST    64.0f // a collider moving further in a frame jumps there

typedef struct
{
	model_t     *mod;
	int          count;
	b3HullData **hulls;
} phys_brush_shape_t;

typedef struct
{
	model_t    *mod;
	int         body;
	b3HullData *hull; // NULL: the model has no usable shape
} phys_studio_shape_t;

typedef struct
{
	b3BodyId body;
	model_t *mod;          // brush model; NULL for a character
	vec3_t   mins, maxs;   // a character's size
	vec3_t   origin;
	int      frame;        // the last frame it was declared in
	float    still;        // seconds it hasn't moved, while kinematic
} phys_collider_t;

struct phys_world_s
{
	poolhandle_t pool;
	b3WorldId    id;
	b3MeshData  *mesh;
	int          frame;

	int              max_entities;
	phys_collider_t *colliders;

	phys_brush_shape_t *brushes;
	int                 num_brushes;
	int                 max_brushes;

	phys_studio_shape_t *studio;
	int                  num_studio;
	int                  max_studio;
};

/*
==============================================================================

CONVERSIONS

==============================================================================
*/
b3Quat Phys_QuatFromMatrix( const matrix3x4 m )
{
	b3Matrix3 r =
	{
		{ m[0][0], m[1][0], m[2][0] },
		{ m[0][1], m[1][1], m[2][1] },
		{ m[0][2], m[1][2], m[2][2] },
	};

	return b3MakeQuatFromMatrix( &r );
}

void Phys_MatrixFromTransform( b3Vec3 p, b3Quat q, matrix3x4 out )
{
	const vec4_t quat = { q.v.x, q.v.y, q.v.z, q.s };
	vec3_t origin;

	Phys_Units( p, origin );
	Matrix3x4_FromOriginQuat( out, quat, origin );
}

b3Quat Phys_QuatFromAngles( const vec3_t angles, qboolean studio )
{
	matrix3x4 m;
	vec3_t a;

	VectorCopy( angles, a );
	if( studio )
		a[PITCH] = -a[PITCH];
	Matrix3x4_CreateFromEntity( m, a, vec3_origin, 1.0f );
	return Phys_QuatFromMatrix( m );
}

void Phys_AnglesFromQuat( b3Quat q, vec3_t out, qboolean studio )
{
	matrix3x4 m;

	Phys_MatrixFromTransform( b3Vec3_zero, q, m );
	Matrix3x4_AnglesFromMatrix( m, out );
	if( studio )
		out[PITCH] = -out[PITCH];
}

void Phys_StudioRestBones( const studiohdr_t *hdr, matrix3x4 *bones )
{
	const mstudiobone_t *pbones = (const mstudiobone_t *)((const byte *)hdr + hdr->boneindex );

	for( int i = 0; i < hdr->numbones && i < MAXSTUDIOBONES; i++ )
	{
		const vec3_t angles = { pbones[i].value[3], pbones[i].value[4], pbones[i].value[5] };
		const vec3_t pos = { pbones[i].value[0], pbones[i].value[1], pbones[i].value[2] };
		matrix3x4 local;
		vec4_t q;

		AngleQuaternion( angles, q, true );
		Matrix3x4_FromOriginQuat( local, q, pos );

		if( pbones[i].parent < 0 || pbones[i].parent >= i )
			Matrix3x4_Copy( bones[i], local );
		else Matrix3x4_ConcatTransforms( bones[i], bones[pbones[i].parent], local );
	}
}

b3ShapeDef Phys_ShapeDef( uint64_t category, float friction, float restitution )
{
	b3ShapeDef def = b3DefaultShapeDef();

	def.density = 1000.0f;
	def.baseMaterial.friction = friction;
	def.baseMaterial.restitution = restitution;
	def.baseMaterial.rollingResistance = 0.02f;
	def.filter.categoryBits = category;
	def.filter.maskBits = PHYS_CAT_SOLID|PHYS_CAT_CHARACTER|PHYS_CAT_DYNAMIC;
	def.enableHitEvents = true;
	return def;
}

/*
==============================================================================

SHAPES

==============================================================================
*/
static b3HullData *Phys_BoxHull( const vec3_t mins, const vec3_t maxs, float min_half )
{
	vec3_t center, half;

	VectorAverage( mins, maxs, center );
	VectorSubtract( maxs, mins, half );
	VectorScale( half, 0.5f, half );
	for( int i = 0; i < 3; i++ )
		half[i] = Q_max( half[i], min_half );

	b3BoxHull box = b3MakeOffsetBoxHull( half[0] * PHYS_SCALE, half[1] * PHYS_SCALE, half[2] * PHYS_SCALE, Phys_Metres( center ));
	return b3CloneHull( &box.base );
}

// the corners of the convex region inside every plane (normal . x <= dist)
static b3HullData *Phys_RegionHull( const vec4_t *planes, int count )
{
	b3Vec3 points[B3_MAX_HULL_VERTICES];
	int num_points = 0;

	for( int i = 0; i < count; i++ )
	{
		for( int j = i + 1; j < count; j++ )
		{
			vec3_t ij;

			CrossProduct( planes[i], planes[j], ij );
			if( DotProduct( ij, ij ) < 1e-8f )
				continue;

			for( int k = j + 1; k < count && num_points < B3_MAX_HULL_VERTICES; k++ )
			{
				vec3_t jk, ki, p;
				const float det = DotProduct( planes[k], ij );

				if( fabsf( det ) < 1e-6f )
					continue;

				CrossProduct( planes[j], planes[k], jk );
				CrossProduct( planes[k], planes[i], ki );
				for( int a = 0; a < 3; a++ )
					p[a] = ( planes[i][3] * jk[a] + planes[j][3] * ki[a] + planes[k][3] * ij[a] ) / det;

				qboolean inside = true;
				for( int m = 0; m < count && inside; m++ )
					inside = DotProduct( planes[m], p ) <= planes[m][3] + 0.05f;

				if( inside )
					points[num_points++] = Phys_Metres( p );
			}
		}
	}

	return num_points >= 4 ? b3CreateHull( points, num_points, 32 ) : NULL;
}

static void Phys_SolidRegions_r( const model_t *mod, const mnode_t *node, vec4_t *planes, int count, phys_brush_shape_t *shape )
{
	if( shape->count >= PHYS_MAX_BRUSH_HULLS )
		return;

	if( node->contents < 0 )
	{
		if( node->contents == CONTENTS_SOLID )
		{
			b3HullData *hull = Phys_RegionHull( (const vec4_t *)planes, count );
			if( hull )
				shape->hulls[shape->count++] = hull;
		}
		return;
	}

	if( count >= PHYS_MAX_REGION_PLANES )
		return;

	const mplane_t *plane = node->plane;

	// front: normal . x >= dist, kept as -normal . x <= -dist
	VectorNegate( plane->normal, planes[count] );
	planes[count][3] = -plane->dist;
	Phys_SolidRegions_r( mod, node_child( node, 0, mod ), planes, count + 1, shape );

	VectorCopy( plane->normal, planes[count] );
	planes[count][3] = plane->dist;
	Phys_SolidRegions_r( mod, node_child( node, 1, mod ), planes, count + 1, shape );
}

static const phys_brush_shape_t *Phys_BrushShape( phys_world_t *pw, model_t *mod )
{
	for( int i = 0; i < pw->num_brushes; i++ )
	{
		if( pw->brushes[i].mod == mod )
			return &pw->brushes[i];
	}

	if( pw->num_brushes == pw->max_brushes )
	{
		pw->max_brushes = Q_max( 32, pw->max_brushes * 2 );
		pw->brushes = Mem_Realloc( pw->pool, pw->brushes, sizeof( *pw->brushes ) * pw->max_brushes );
	}

	phys_brush_shape_t *shape = &pw->brushes[pw->num_brushes++];
	vec4_t planes[PHYS_MAX_REGION_PLANES + 6];

	shape->mod = mod;
	shape->count = 0;
	shape->hulls = Mem_Calloc( pw->pool, sizeof( *shape->hulls ) * PHYS_MAX_BRUSH_HULLS );

	// bounded by the model's box, so regions reaching out of the tree stay finite
	for( int i = 0; i < 3; i++ )
	{
		VectorClear( planes[i * 2] );
		planes[i * 2][i] = 1.0f;
		planes[i * 2][3] = mod->maxs[i] + 1.0f;
		VectorClear( planes[i * 2 + 1] );
		planes[i * 2 + 1][i] = -1.0f;
		planes[i * 2 + 1][3] = -( mod->mins[i] - 1.0f );
	}

	const int headnode = mod->hulls[0].firstclipnode;
	if( mod->nodes && headnode >= 0 && headnode < mod->numnodes )
		Phys_SolidRegions_r( mod, &mod->nodes[headnode], planes, 6, shape );

	if( !shape->count )
		shape->hulls[shape->count++] = Phys_BoxHull( mod->mins, mod->maxs, 0.5f );

	return shape;
}

const b3HullData *Phys_StudioHull( phys_world_t *pw, model_t *mod, int body )
{
	for( int i = 0; i < pw->num_studio; i++ )
	{
		if( pw->studio[i].mod == mod && pw->studio[i].body == body )
			return pw->studio[i].hull;
	}

	if( pw->num_studio == pw->max_studio )
	{
		pw->max_studio = Q_max( 32, pw->max_studio * 2 );
		pw->studio = Mem_Realloc( pw->pool, pw->studio, sizeof( *pw->studio ) * pw->max_studio );
	}

	phys_studio_shape_t *shape = &pw->studio[pw->num_studio++];
	const studiohdr_t *hdr = Mod_StudioExtradata( mod );

	shape->mod = mod;
	shape->body = body;
	shape->hull = NULL;

	if( !hdr || hdr->numbodyparts <= 0 || hdr->numbones <= 0 )
		return NULL;

	matrix3x4 bones[MAXSTUDIOBONES];
	b3Vec3 *points = Mem_Malloc( pw->pool, sizeof( *points ) * PHYS_MAX_STUDIO_POINTS );
	vec3_t mins, maxs;
	int num_points = 0;

	Phys_StudioRestBones( hdr, bones );
	ClearBounds( mins, maxs );

	const mstudiobodyparts_t *parts = (const mstudiobodyparts_t *)((const byte *)hdr + hdr->bodypartindex );
	for( int i = 0; i < hdr->numbodyparts; i++ )
	{
		if( parts[i].nummodels <= 0 )
			continue;

		const int base = parts[i].base > 0 ? parts[i].base : 1;
		const int index = ( body / base ) % parts[i].nummodels;
		const mstudiomodel_t *sub = (const mstudiomodel_t *)((const byte *)hdr + parts[i].modelindex ) + index;
		const vec3_t *verts = (const vec3_t *)((const byte *)hdr + sub->vertindex );
		const byte *vertbone = (const byte *)hdr + sub->vertinfoindex;

		for( int j = 0; j < sub->numverts; j++ )
		{
			vec3_t p;

			Matrix3x4_VectorTransform( bones[vertbone[j] < hdr->numbones ? vertbone[j] : 0], verts[j], p );
			AddPointToBounds( p, mins, maxs );
			if( num_points < PHYS_MAX_STUDIO_POINTS )
				points[num_points++] = Phys_Metres( p );
		}
	}

	if( num_points >= 4 )
		shape->hull = b3CreateHull( points, num_points, 32 );

	// flat (a glass shard) or degenerate: a thin box
	if( !shape->hull && num_points > 0 )
		shape->hull = Phys_BoxHull( mins, maxs, 0.3f );

	Mem_Free( points );
	return shape->hull;
}

/*
==============================================================================

WORLD

==============================================================================
*/
static b3MeshData *Phys_WorldMesh( poolhandle_t pool, const model_t *mod )
{
	const msurface_t *surfaces = mod->surfaces + mod->firstmodelsurface;
	int num_vertices = 0, num_triangles = 0;

	for( int i = 0; i < mod->nummodelsurfaces; i++ )
	{
		// water stays open; sky faces are the map's outer walls
		if( FBitSet( surfaces[i].flags, SURF_DRAWTURB ) || surfaces[i].numedges < 3 )
			continue;
		num_vertices += surfaces[i].numedges;
		num_triangles += surfaces[i].numedges - 2;
	}

	if( !num_triangles )
		return NULL;

	b3Vec3 *vertices = Mem_Malloc( pool, sizeof( *vertices ) * num_vertices );
	int32_t *indices = Mem_Malloc( pool, sizeof( *indices ) * num_triangles * 3 );
	int v = 0, t = 0;

	for( int i = 0; i < mod->nummodelsurfaces; i++ )
	{
		const msurface_t *surf = &surfaces[i];

		if( FBitSet( surf->flags, SURF_DRAWTURB ) || surf->numedges < 3 )
			continue;

		const int first = v;

		for( int j = 0; j < surf->numedges; j++ )
		{
			vec3_t pos;

			Mod_SurfaceVertex( mod, surf, j, pos );
			vertices[v++] = Phys_Metres( pos );
		}

		for( int j = 1; j < surf->numedges - 1; j++ )
		{
			indices[t++] = first;
			indices[t++] = first + j;
			indices[t++] = first + j + 1;
		}
	}

	b3MeshDef def = { 0 };
	def.vertices = vertices;
	def.stride = sizeof( *vertices );
	def.indices = indices;
	def.vertexCount = num_vertices;
	def.triangleCount = num_triangles;
	def.weldVertices = true;
	def.weldTolerance = 0.01f * PHYS_SCALE;
	def.identifyEdges = true;
	def.clockWiseWinding = true; // Quake's faces wind clockwise seen from the front

	b3MeshData *mesh = b3CreateMesh( &def, NULL, 0 );

	Mem_Free( vertices );
	Mem_Free( indices );
	return mesh;
}

phys_world_t *Phys_CreateWorld( model_t *worldmodel, int max_entities, poolhandle_t pool )
{
	if( !worldmodel || worldmodel->type != mod_brush )
		return NULL;

	phys_world_t *pw = Mem_Calloc( pool, sizeof( *pw ));
	b3WorldDef def = b3DefaultWorldDef();

	pw->pool = pool;
	pw->max_entities = max_entities;
	pw->colliders = Mem_Calloc( pool, sizeof( *pw->colliders ) * max_entities );

	def.gravity = (b3Vec3){ 0.0f, 0.0f, -800.0f * PHYS_SCALE };
	def.workerCount = 1;
	def.enableSleep = true;
	def.enableContinuous = true;
	pw->id = b3CreateWorld( &def );

	pw->mesh = Phys_WorldMesh( pool, worldmodel );
	if( pw->mesh )
	{
		b3BodyDef body = b3DefaultBodyDef();
		b3ShapeDef shape = b3DefaultShapeDef();

		body.type = b3_staticBody;
		shape.baseMaterial.friction = 0.7f;
		shape.filter.categoryBits = PHYS_CAT_WORLD;
		shape.filter.maskBits = PHYS_CAT_DYNAMIC;
		b3CreateMeshShape( b3CreateBody( pw->id, &body ), &shape, pw->mesh, b3Vec3_one );
	}

	return pw;
}

void Phys_DestroyWorld( phys_world_t *pw )
{
	if( !pw )
		return;

	b3DestroyWorld( pw->id );

	if( pw->mesh )
		b3DestroyMesh( pw->mesh );

	for( int i = 0; i < pw->num_brushes; i++ )
	{
		for( int j = 0; j < pw->brushes[i].count; j++ )
			b3DestroyHull( pw->brushes[i].hulls[j] );
		Mem_Free( pw->brushes[i].hulls );
	}

	for( int i = 0; i < pw->num_studio; i++ )
	{
		if( pw->studio[i].hull )
			b3DestroyHull( pw->studio[i].hull );
	}

	if( pw->brushes )
		Mem_Free( pw->brushes );
	if( pw->studio )
		Mem_Free( pw->studio );
	Mem_Free( pw->colliders );
	Mem_Free( pw );
}

b3WorldId Phys_WorldId( const phys_world_t *pw )
{
	return pw->id;
}

void Phys_Step( phys_world_t *pw, float dt, float gravity )
{
	b3World_SetGravity( pw->id, (b3Vec3){ 0.0f, 0.0f, -gravity * PHYS_SCALE });
	b3World_Step( pw->id, dt, 4 );
}

/*
==============================================================================

COLLIDERS

==============================================================================
*/
void Phys_BeginColliders( phys_world_t *pw )
{
	pw->frame++;
}

static void Phys_FreeCollider( phys_collider_t *c )
{
	if( b3Body_IsValid( c->body ))
		b3DestroyBody( c->body );
	memset( c, 0, sizeof( *c ));
}

// follow the game: a smooth move pushes what it meets, a jump (teleport, reset) is a jump
static void Phys_MoveCollider( phys_collider_t *c, const vec3_t origin, b3Quat q, float dt )
{
	const b3Vec3 p = Phys_Metres( origin );

	if( VectorDistance( origin, c->origin ) > PHYS_TELEPORT_DIST || dt <= 0.0f )
		b3Body_SetTransform( c->body, p, q );
	else
	{
		const b3WorldTransform target = { p, q };
		const b3WorldTransform now = b3Body_GetTransform( c->body );
		const float slop = 0.05f * PHYS_SCALE; // jitter below this isn't a move
		const qboolean moved = b3DistanceSquared( now.p, p ) > slop * slop || fabsf( b3DotQuat( now.q, q )) < 0.99999f;

		// Colliders are static while still and kinematic only while they move: Box3D keeps
		// a kinematic body in the islands of what touches it, so debris resting on a crate
		// that's kinematic could never sleep
		if( moved )
		{
			if( b3Body_GetType( c->body ) != b3_kinematicBody )
				b3Body_SetType( c->body, b3_kinematicBody );
			b3Body_SetTargetTransform( c->body, target, dt, true );
			c->still = 0.0f;
		}
		else if( b3Body_GetType( c->body ) == b3_kinematicBody )
		{
			b3Body_SetLinearVelocity( c->body, b3Vec3_zero );
			b3Body_SetAngularVelocity( c->body, b3Vec3_zero );

			c->still += dt;
			if( c->still > 0.5f )
				b3Body_SetType( c->body, b3_staticBody );
		}
	}

	VectorCopy( origin, c->origin );
}

// a collider starts out static; it turns kinematic when it moves
static b3BodyId Phys_ColliderBody( phys_world_t *pw, int num, const vec3_t origin, b3Quat q )
{
	b3BodyDef def = b3DefaultBodyDef();

	def.type = b3_staticBody;
	def.userData = (void *)(intptr_t)num;
	def.position = Phys_Metres( origin );
	def.rotation = q;
	return b3CreateBody( pw->id, &def );
}

int Phys_ColliderEntity( b3BodyId body )
{
	if( !b3Body_IsValid( body ) || b3Body_GetType( body ) == b3_dynamicBody )
		return 0;

	return (int)(intptr_t)b3Body_GetUserData( body );
}

void Phys_BrushCollider( phys_world_t *pw, int num, model_t *mod, const vec3_t origin, const vec3_t angles, float dt )
{
	if( num <= 0 || num >= pw->max_entities || !mod || mod->type != mod_brush )
		return;

	phys_collider_t *c = &pw->colliders[num];
	const b3Quat q = Phys_QuatFromAngles( angles, false );

	if( c->mod != mod || !b3Body_IsValid( c->body ))
	{
		Phys_FreeCollider( c );

		const phys_brush_shape_t *shape = Phys_BrushShape( pw, mod );
		b3ShapeDef def = b3DefaultShapeDef();

		c->body = Phys_ColliderBody( pw, num, origin, q );
		c->mod = mod;
		VectorCopy( origin, c->origin );

		def.baseMaterial.friction = 0.7f;
		def.filter.categoryBits = PHYS_CAT_BRUSH;
		def.filter.maskBits = PHYS_CAT_DYNAMIC;
		for( int i = 0; i < shape->count; i++ )
			b3CreateHullShape( c->body, &def, shape->hulls[i] );
	}
	else Phys_MoveCollider( c, origin, q, dt );

	c->frame = pw->frame;
}

void Phys_CharacterCollider( phys_world_t *pw, int num, const vec3_t origin, const vec3_t mins, const vec3_t maxs, float dt )
{
	if( num <= 0 || num >= pw->max_entities )
		return;

	phys_collider_t *c = &pw->colliders[num];

	if( c->mod || !b3Body_IsValid( c->body ) || !VectorCompare( c->mins, mins ) || !VectorCompare( c->maxs, maxs ))
	{
		Phys_FreeCollider( c );

		const float radius = Q_max( 2.0f, Q_min( maxs[0] - mins[0], maxs[1] - mins[1] ) * 0.5f );
		const float cx = ( mins[0] + maxs[0] ) * 0.5f, cy = ( mins[1] + maxs[1] ) * 0.5f;
		const vec3_t bottom = { cx, cy, Q_min( mins[2] + radius, ( mins[2] + maxs[2] ) * 0.5f ) };
		const vec3_t top = { cx, cy, Q_max( maxs[2] - radius, ( mins[2] + maxs[2] ) * 0.5f ) };
		const b3Capsule capsule = { Phys_Metres( bottom ), Phys_Metres( top ), radius * PHYS_SCALE };
		b3ShapeDef def = b3DefaultShapeDef();

		c->body = Phys_ColliderBody( pw, num, origin, b3Quat_identity );
		VectorCopy( mins, c->mins );
		VectorCopy( maxs, c->maxs );
		VectorCopy( origin, c->origin );

		def.baseMaterial.friction = 0.4f;
		def.filter.categoryBits = PHYS_CAT_CHARACTER;
		def.filter.maskBits = PHYS_CAT_DYNAMIC;
		b3CreateCapsuleShape( c->body, &def, &capsule );
	}
	else Phys_MoveCollider( c, origin, b3Quat_identity, dt );

	c->frame = pw->frame;
}

void Phys_PrintAwakeColliders( const phys_world_t *pw )
{
	for( int i = 0; i < pw->max_entities; i++ )
	{
		const phys_collider_t *c = &pw->colliders[i];

		if( b3Body_IsValid( c->body ) && b3Body_IsAwake( c->body ))
		{
			const b3Vec3 v = b3Body_GetLinearVelocity( c->body );
			Con_Printf( "  collider %d (%s) awake, v %.4f m/s\n", i, c->mod ? c->mod->name : "character", b3Length( v ));
		}
	}
}

void Phys_EndColliders( phys_world_t *pw )
{
	for( int i = 0; i < pw->max_entities; i++ )
	{
		phys_collider_t *c = &pw->colliders[i];

		if( c->frame != pw->frame && b3Body_IsValid( c->body ))
			Phys_FreeCollider( c );
	}
}
