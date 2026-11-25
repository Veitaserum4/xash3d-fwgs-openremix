/*
 * r_shafts.c - Light shafts as glowing air
 *
 * Maps fake god rays with additive brushes (sheets or boxes under windows and lamps). Drawn as
 * sheets they glow the same edge-on as through their length and end in hard lines where they
 * cut walls. OpenRemix draws a shaft as a volume instead (remixapi_DrawVolumeShaftsEXT): a
 * tapered box from a near cap to a far one. Its shape comes from the brush: its vertices' main
 * direction is the axis, the cross-sections at its two ends the caps
 */

#include "r_local.h"
#include "r_remix.h"
#include "r_shafts.h"
#include "r_textures.h"

#define MAX_SHAFT_MODELS 64
#define MAX_FRAME_SHAFTS 32

// One shaft of a brush: a spinning lamp's brush holds two, one each way from the lamp
typedef struct
{
	vec3_t origin; // the near cap's centre, model space
	vec3_t axis;   // to the far cap's centre
	vec3_t halfU, halfV;
	float  farScaleU, farScaleV;
	float  width;  // mean width across at the near cap (units)
} shaft_part_t;

typedef struct
{
	const model_t *model;
	int            numParts;
	shaft_part_t   parts[2];
} shaft_shape_t;

static shaft_shape_t           s_shapes[MAX_SHAFT_MODELS];
static int                     s_numShapes;
static remixapi_VolumeShaftEXT s_frame[MAX_FRAME_SHAFTS];
static int                     s_numFrame;
static qboolean                s_submitted; // shafts went out last frame: clear them once none are left

static cvar_t *rt_light_shafts;
static cvar_t *rt_light_shaft_brightness;
static cvar_t *rt_light_shaft_shadows;
static cvar_t *rt_light_shaft_fade;

void R_Shafts_Init( void )
{
	rt_light_shafts           = gEngfuncs.Cvar_Get( "rt_light_shafts", "1", FCVAR_ARCHIVE, "Fake light shafts (additive beams under windows and lamps) drawn as glowing air instead of sheets" );
	rt_light_shaft_brightness = gEngfuncs.Cvar_Get( "rt_light_shaft_brightness", "1", FCVAR_ARCHIVE, "Glow of light shafts drawn as volumes" );
	rt_light_shaft_shadows    = gEngfuncs.Cvar_Get( "rt_light_shaft_shadows", "1", FCVAR_ARCHIVE, "What stands in a light shaft casts a shadow down it" );
	rt_light_shaft_fade       = gEngfuncs.Cvar_Get( "rt_light_shaft_fade", "0.4", FCVAR_ARCHIVE, "A light shaft's glow at its far end, relative to its source" );
}

void R_Shafts_NewMap( void )
{
	memset( s_shapes, 0, sizeof( s_shapes ));
	s_numShapes = 0;
	s_numFrame = 0;
}

qboolean R_Shafts_Available( void )
{
	return g_remixExt.DrawVolumeShafts && rt_light_shafts && rt_light_shafts->value > 0.0f;
}

static void R_Shafts_SurfaceVertex( const model_t *mod, const msurface_t *surf, int i, vec3_t out )
{
	const int lindex = mod->surfedges[surf->firstedge + i];
	int vert;

	if( mod->flags & MODEL_QBSP2 )
		vert = lindex > 0 ? mod->edges32[lindex].v[0] : mod->edges32[-lindex].v[1];
	else
		vert = lindex > 0 ? mod->edges16[lindex].v[0] : mod->edges16[-lindex].v[1];

	VectorCopy( mod->vertexes[vert].position, out );
}

// The dominant direction of a symmetric 3x3 matrix (power iteration)
static void R_Shafts_PrincipalAxis( const float m[3][3], const vec3_t start, vec3_t out )
{
	vec3_t v, w;
	VectorCopy( start, v );
	for( int it = 0; it < 48; it++ )
	{
		for( int r = 0; r < 3; r++ )
			w[r] = m[r][0] * v[0] + m[r][1] * v[1] + m[r][2] * v[2];
		if( VectorNormalizeLength( w ) < 1e-6f )
			break;
		VectorCopy( w, v );
	}
	VectorCopy( v, out );
}

// The cross-section of the points between t0 and t1 along the axis: its centre and half extents
static void R_Shafts_Section( const vec3_t *pts, int n, const vec3_t mean, const vec3_t axis, const vec3_t u, const vec3_t v,
                              float t0, float t1, float *cu, float *cv, float *hu, float *hv )
{
	float umin = 1e30f, umax = -1e30f, vmin = 1e30f, vmax = -1e30f;
	for( int i = 0; i < n; i++ )
	{
		vec3_t d;
		VectorSubtract( pts[i], mean, d );
		const float t = DotProduct( d, axis );
		if( t < t0 || t > t1 )
			continue;
		const float pu = DotProduct( d, u ), pv = DotProduct( d, v );
		umin = Q_min( umin, pu ); umax = Q_max( umax, pu );
		vmin = Q_min( vmin, pv ); vmax = Q_max( vmax, pv );
	}
	if( umin > umax )
	{
		*cu = *cv = *hu = *hv = 0.0f; // no point there: a point-like end (a cone's apex)
		return;
	}
	*cu = ( umin + umax ) * 0.5f; *hu = ( umax - umin ) * 0.5f;
	*cv = ( vmin + vmax ) * 0.5f; *hv = ( vmax - vmin ) * 0.5f;
}

static void R_Shafts_Measure( const model_t *mod, shaft_shape_t *shape )
{
	// The brush's vertices (a corner is listed once per face: the shape only needs its spread)
	int count = 0;
	for( int s = 0; s < mod->nummodelsurfaces; s++ )
		count += mod->surfaces[mod->firstmodelsurface + s].numedges;
	if( count < 3 )
		return;

	vec3_t *pts = Mem_Calloc( r_temppool, count * sizeof( vec3_t ));
	int n = 0;
	vec3_t mean = { 0.0f, 0.0f, 0.0f };
	for( int s = 0; s < mod->nummodelsurfaces; s++ )
	{
		const msurface_t *surf = &mod->surfaces[mod->firstmodelsurface + s];
		for( int e = 0; e < surf->numedges; e++, n++ )
		{
			R_Shafts_SurfaceVertex( mod, surf, e, pts[n] );
			VectorAdd( mean, pts[n], mean );
		}
	}
	VectorScale( mean, 1.0f / n, mean );

	float cov[3][3] = { { 0 } };
	for( int i = 0; i < n; i++ )
	{
		vec3_t d;
		VectorSubtract( pts[i], mean, d );
		for( int r = 0; r < 3; r++ )
			for( int c = 0; c < 3; c++ )
				cov[r][c] += d[r] * d[c];
	}

	// The axis: the direction the brush spreads along the most
	vec3_t axis, u, v;
	const vec3_t start = { 0.3f, 0.5f, 0.8f };
	R_Shafts_PrincipalAxis( cov, start, axis );

	// Across it: the second direction (the matrix with the first taken out), then the third
	float lambda = 0.0f;
	for( int r = 0; r < 3; r++ )
		lambda += axis[r] * ( cov[r][0] * axis[0] + cov[r][1] * axis[1] + cov[r][2] * axis[2] );
	float defl[3][3];
	for( int r = 0; r < 3; r++ )
		for( int c = 0; c < 3; c++ )
			defl[r][c] = cov[r][c] - lambda * axis[r] * axis[c];
	vec3_t perp;
	const vec3_t ref = { fabsf( axis[2] ) < 0.9f ? 0.0f : 1.0f, 0.0f, fabsf( axis[2] ) < 0.9f ? 1.0f : 0.0f };
	CrossProduct( axis, ref, perp );
	VectorNormalize( perp );
	R_Shafts_PrincipalAxis( defl, perp, u );
	// Keep it exactly across the axis
	VectorMA( u, -DotProduct( u, axis ), axis, u );
	if( VectorNormalizeLength( u ) < 1e-6f )
		VectorCopy( perp, u );
	CrossProduct( axis, u, v );

	// Its extent along the axis
	float tmin = 1e30f, tmax = -1e30f;
	for( int i = 0; i < n; i++ )
	{
		vec3_t d;
		VectorSubtract( pts[i], mean, d );
		const float t = DotProduct( d, axis );
		tmin = Q_min( tmin, t );
		tmax = Q_max( tmax, t );
	}
	const float length = tmax - tmin;
	if( length < 1.0f )
	{
		Mem_Free( pts );
		return;
	}

	// Where the light comes from. A brush that turns about its own origin (a spinning lamp's
	// beam) starts at that origin: one beam from an end, or two from the middle. Any other
	// starts at its upper end (a window, a skylight), or for a level shaft its narrower one
	vec3_t toOrigin;
	VectorNegate( mean, toOrigin );
	const float tOrigin = DotProduct( toOrigin, axis );
	const qboolean turns = FBitSet( mod->flags, MODEL_HAS_ORIGIN ) != 0;

	float cu, cv, hu, hv;
	float tNear[2], tFar[2];
	int numParts = 1;
	if( turns && tOrigin > tmin + length * 0.3f && tOrigin < tmax - length * 0.3f )
	{
		numParts = 2;
		tNear[0] = tNear[1] = tOrigin;
		tFar[0] = tmin;
		tFar[1] = tmax;
	}
	else if( turns && tOrigin <= tmin + length * 0.3f && tOrigin >= tmin - length * 0.5f )
	{
		tNear[0] = tmin; tFar[0] = tmax;
	}
	else if( turns && tOrigin >= tmax - length * 0.3f && tOrigin <= tmax + length * 0.5f )
	{
		tNear[0] = tmax; tFar[0] = tmin;
	}
	else if( fabsf( axis[2] ) > 0.2f )
	{
		tNear[0] = axis[2] > 0.0f ? tmax : tmin;
		tFar[0] = axis[2] > 0.0f ? tmin : tmax;
	}
	else
	{
		float hu0, hv0, hu1, hv1;
		R_Shafts_Section( pts, n, mean, axis, u, v, tmin, tmin + length * 0.15f, &cu, &cv, &hu0, &hv0 );
		R_Shafts_Section( pts, n, mean, axis, u, v, tmax - length * 0.15f, tmax, &cu, &cv, &hu1, &hv1 );
		const qboolean minNear = hu0 + hv0 <= hu1 + hv1;
		tNear[0] = minNear ? tmin : tmax;
		tFar[0] = minNear ? tmax : tmin;
	}

	for( int p = 0; p < numParts; p++ )
	{
		shaft_part_t *part = &shape->parts[p];
		const float band = length * ( numParts == 2 ? 0.1f : 0.15f );
		float ncu, ncv, nhu, nhv, fcu, fcv, fhu, fhv;
		R_Shafts_Section( pts, n, mean, axis, u, v, tNear[p] - band, tNear[p] + band, &ncu, &ncv, &nhu, &nhv );
		R_Shafts_Section( pts, n, mean, axis, u, v, tFar[p] - band, tFar[p] + band, &fcu, &fcv, &fhu, &fhv );

		// A flat sheet (one sheet faking the whole shaft): as deep as it is wide
		nhu = Q_max( nhu, 1.0f );
		fhu = Q_max( fhu, 1.0f );
		if( nhv < nhu * 0.2f ) nhv = nhu;
		if( fhv < fhu * 0.2f ) fhv = fhu;

		vec3_t nearC, farC;
		VectorMA( mean, tNear[p], axis, nearC );
		VectorMA( nearC, ncu, u, nearC );
		VectorMA( nearC, ncv, v, nearC );
		VectorMA( mean, tFar[p], axis, farC );
		VectorMA( farC, fcu, u, farC );
		VectorMA( farC, fcv, v, farC );

		VectorCopy( nearC, part->origin );
		VectorSubtract( farC, nearC, part->axis );
		VectorScale( u, nhu, part->halfU );
		VectorScale( v, nhv, part->halfV );
		part->farScaleU = fhu / nhu;
		part->farScaleV = fhv / nhv;
		part->width = nhu + nhv;
	}
	shape->numParts = numParts;
	Mem_Free( pts );
}

static const shaft_shape_t *R_Shafts_Shape( const model_t *mod )
{
	for( int i = 0; i < s_numShapes; i++ )
		if( s_shapes[i].model == mod )
			return s_shapes[i].numParts ? &s_shapes[i] : NULL;

	if( s_numShapes == MAX_SHAFT_MODELS )
		return NULL;

	shaft_shape_t *shape = &s_shapes[s_numShapes++];
	memset( shape, 0, sizeof( *shape ));
	shape->model = mod;
	R_Shafts_Measure( mod, shape );
	if( !shape->numParts )
		gEngfuncs.Con_Reportf( "ref_openremix: light shaft %s: no shape (drawn as before)\n", mod->name );

	for( int p = 0; p < shape->numParts; p++ )
	{
		const shaft_part_t *part = &shape->parts[p];
		gEngfuncs.Con_Reportf( "ref_openremix: light shaft %s: %.0f units long, %.0f x %.0f at its source, %.2f x %.2f at its end\n",
		                       mod->name, VectorLength( part->axis ), VectorLength( part->halfU ) * 2.0f,
		                       VectorLength( part->halfV ) * 2.0f, part->farScaleU, part->farScaleV );
	}
	return shape->numParts ? shape : NULL;
}

qboolean R_Shafts_Add( cl_entity_t *ent, unsigned int texnum, int amt )
{
	if( !R_Shafts_Available() || !ent || !ent->model )
		return false;

	const shaft_shape_t *shape = R_Shafts_Shape( ent->model );
	if( !shape )
		return false;
	// Model space to world (a spinning lamp's beam turns with its brush)
	matrix4x4 m;
	Matrix4x4_CreateFromEntity( m, ent->angles, ent->origin, 1.0f );

	float color[3] = { 1.0f, 1.0f, 1.0f };
	R_Textures_GetAverageColor( texnum, color );
	cvar_t *fxEmis = gEngfuncs.pfnGetCvarPointer( "rt_fx_emis" );
	const float strength = ( amt / 255.0f ) * ( fxEmis ? fxEmis->value : 4.0f ) *
	                       ( rt_light_shaft_brightness ? rt_light_shaft_brightness->value : 1.0f );

	for( int p = 0; p < shape->numParts && s_numFrame < MAX_FRAME_SHAFTS; p++ )
	{
		const shaft_part_t *part = &shape->parts[p];
		vec3_t origin, axis, hu, hv;
		Matrix4x4_VectorTransform( m, part->origin, origin );
		Matrix4x4_VectorRotate( m, part->axis, axis );
		Matrix4x4_VectorRotate( m, part->halfU, hu );
		Matrix4x4_VectorRotate( m, part->halfV, hv );

		// The sheet added its colour times renderamt wherever it was crossed: spread that over
		// the width a view crosses
		const float glow = strength / Q_max( part->width, 1.0f );

		remixapi_VolumeShaftEXT *s = &s_frame[s_numFrame++];
		memset( s, 0, sizeof( *s ));
		s->sType     = REMIXAPI_STRUCT_TYPE_VOLUME_SHAFT_EXT;
		s->origin    = (remixapi_Float3D){ origin[0], origin[1], origin[2] };
		s->axis      = (remixapi_Float3D){ axis[0], axis[1], axis[2] };
		s->halfU     = (remixapi_Float3D){ hu[0], hu[1], hu[2] };
		s->halfV     = (remixapi_Float3D){ hv[0], hv[1], hv[2] };
		s->farScaleU = part->farScaleU;
		s->farScaleV = part->farScaleV;
		s->radiance  = (remixapi_Float3D){ color[0] * glow, color[1] * glow, color[2] * glow };
		s->farFade   = rt_light_shaft_fade ? bound( 0.0f, rt_light_shaft_fade->value, 1.0f ) : 0.4f;
		s->softness  = 0.5f;
		s->shape     = REMIXAPI_VOLUME_SHAFT_BOX_EXT;
		s->flags     = rt_light_shaft_shadows && rt_light_shaft_shadows->value > 0.0f ? REMIXAPI_VOLUME_SHAFT_SHADOWED_EXT : 0u;
	}
	return true; // drawn as a volume, or not at all past the runtime's 32
}

void R_Shafts_Submit( void )
{
	if( !g_remixExt.DrawVolumeShafts )
		return;

	if( s_numFrame > 0 || s_submitted )
	{
		remixapi_ErrorCode err = g_remixExt.DrawVolumeShafts( s_numFrame ? s_frame : NULL, (uint32_t)s_numFrame );
		if( err != REMIXAPI_ERROR_CODE_SUCCESS )
		{
			static int s_errors;
			if( ++s_errors <= 3 )
				gEngfuncs.Con_Printf( S_ERROR "ref_openremix: DrawVolumeShaftsEXT failed: %s\n", R_Remix_GetErrorString( err ));
		}
		s_submitted = s_numFrame > 0;
	}
	s_numFrame = 0;
}
