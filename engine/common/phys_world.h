/*
phys_world.h - Box3D worlds for the client and server physics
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

#ifndef PHYS_WORLD_H
#define PHYS_WORLD_H

#include "box3d/box3d.h"

// Box3D works in metres; a GoldSrc unit is an inch, as Steam Audio and OpenRemix take it
#define PHYS_SCALE    0.0254f
#define PHYS_INVSCALE ( 1.0f / PHYS_SCALE )

// what a shape is, for collision filtering
#define PHYS_CAT_WORLD     BIT( 0 ) // the map
#define PHYS_CAT_BRUSH     BIT( 1 ) // doors, platforms, func_walls: moved by the game
#define PHYS_CAT_CHARACTER BIT( 2 ) // players and monsters: moved by the game
#define PHYS_CAT_DEBRIS    BIT( 3 ) // breakable chunks, shells
#define PHYS_CAT_RAGDOLL   BIT( 4 )
#define PHYS_CAT_GIB       BIT( 5 )

#define PHYS_CAT_SOLID   ( PHYS_CAT_WORLD|PHYS_CAT_BRUSH )
#define PHYS_CAT_DYNAMIC ( PHYS_CAT_DEBRIS|PHYS_CAT_RAGDOLL|PHYS_CAT_GIB )

typedef struct phys_world_s phys_world_t;

// a world with the map's geometry as one static mesh; max_entities sizes the colliders
phys_world_t *Phys_CreateWorld( model_t *worldmodel, int max_entities, poolhandle_t pool );
void Phys_DestroyWorld( phys_world_t *pw );
b3WorldId Phys_WorldId( const phys_world_t *pw );
void Phys_Step( phys_world_t *pw, float dt, float gravity );

// the game's moving solids, for the frame about to be stepped: whatever isn't
// declared between Begin and End is taken out of the world
void Phys_BeginColliders( phys_world_t *pw );
void Phys_BrushCollider( phys_world_t *pw, int num, model_t *mod, const vec3_t origin, const vec3_t angles, float dt );
void Phys_CharacterCollider( phys_world_t *pw, int num, const vec3_t origin, const vec3_t mins, const vec3_t maxs, float dt );
void Phys_EndColliders( phys_world_t *pw );
int Phys_ColliderEntity( b3BodyId body ); // the entity a world or collider body stands for: 0 for the world
void Phys_PrintAwakeColliders( const phys_world_t *pw );

// a convex hull of a studio model's submodels for this body, in its rest pose, in metres;
// cached by the world, NULL when the model has no usable shape
const b3HullData *Phys_StudioHull( phys_world_t *pw, model_t *mod, int body );

// a shape definition for a dynamic object of this category
b3ShapeDef Phys_ShapeDef( uint64_t category, float friction, float restitution );

// conversions
static inline b3Vec3 Phys_Metres( const vec3_t v )
{
	return (b3Vec3){ v[0] * PHYS_SCALE, v[1] * PHYS_SCALE, v[2] * PHYS_SCALE };
}

static inline void Phys_Units( b3Vec3 v, vec3_t out )
{
	out[0] = v.x * PHYS_INVSCALE;
	out[1] = v.y * PHYS_INVSCALE;
	out[2] = v.z * PHYS_INVSCALE;
}

// studio: entity angles of a studio model, whose pitch the renderers negate
b3Quat Phys_QuatFromAngles( const vec3_t angles, qboolean studio );
void Phys_AnglesFromQuat( b3Quat q, vec3_t out, qboolean studio );
b3Quat Phys_QuatFromMatrix( const matrix3x4 m );
void Phys_MatrixFromTransform( b3Vec3 p, b3Quat q, matrix3x4 out ); // p in metres, out in units

// the bones of a studio model in its rest pose, in model space
void Phys_StudioRestBones( const studiohdr_t *hdr, matrix3x4 *bones );

#endif // PHYS_WORLD_H
