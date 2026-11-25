/*
 * r_bake.c - The map's static scene for renderers that bake it (Forward+)
 *
 * Forward+ bakes lightmaps and irradiance probes from an explicitly published static scene
 * (remixapi_SetBakeSceneEXT): the world as a retained scene instance (r_bsp.c) and the lights
 * that never change. Without it, it lights the map with live lights alone. Light-styled lights
 * (switches, flickers) are recreated when their style changes, so they stay live; the path
 * tracer ignores the published scene
 */

#include "r_local.h"
#include "r_remix.h"
#include "r_bake.h"
#include "r_bsp.h"
#include "r_lights.h"
#include "r_xashrt.h"
#include "remix/remix_bake_ext.h"

#define MAX_BAKE_LIGHTS 4096

static PFN_remixapi_SetBakeSceneEXT      s_setBakeScene;
static PFN_remixapi_GetBakeStatisticsEXT s_getBakeStatistics;
static qboolean                          s_published;
static uint32_t                          s_lastState = ~0u;
static double                            s_nextPoll;
// A refused scene is published again a few times: lights made in a batch at map load may not be
// known to the runtime in the same frame
static const model_t                    *s_retryWorld;
static int                               s_retries;

void R_Bake_Init( void )
{
	s_setBakeScene      = (PFN_remixapi_SetBakeSceneEXT)R_Remix_GetSymbol( "remixapi_SetBakeSceneEXT" );
	s_getBakeStatistics = (PFN_remixapi_GetBakeStatisticsEXT)R_Remix_GetSymbol( "remixapi_GetBakeStatisticsEXT" );
}

// The map is about to change: the previous scene is invalid until the new one is published
void R_Bake_Loading( void )
{
	if( !s_setBakeScene || !s_published )
		return;

	remixapi_BakeSceneInfoEXT info;
	memset( &info, 0, sizeof( info ));
	info.structSize = sizeof( info );
	info.version    = REMIXAPI_BAKE_SCENE_VERSION_EXT;
	info.sceneId    = 1;
	info.sceneScale = 0.0254f;
	info.state      = REMIXAPI_BAKE_SCENE_LOADING_EXT;
	s_setBakeScene( &info );
	s_published = false;
	s_lastState = ~0u;
	s_retryWorld = NULL;
}

static uint64_t R_Bake_Hash( const char *s )
{
	uint64_t h = 14695981039346656037ULL;
	while( s && *s )
		h = ( h ^ (uint8_t)*s++ ) * 1099511628211ULL;
	return h ? h : 1ULL;
}

void R_Bake_Publish( const model_t *worldmodel )
{
	if( !s_setBakeScene || !worldmodel )
		return;

	const uint64_t world = R_BSP_GetWorldSceneInstance();
	if( !world )
		return; // the world is not a retained instance (an older runtime)

	static remixapi_LightHandle lights[MAX_BAKE_LIGHTS];
	uint32_t numLights = R_Lights_GetStaticHandles( lights, MAX_BAKE_LIGHTS );
	numLights += R_XRT_GetStaticLights( lights + numLights, MAX_BAKE_LIGHTS - numLights );

	remixapi_BakeSceneBoundsInfoEXT info;
	memset( &info, 0, sizeof( info ));
	info.scene.structSize    = sizeof( info );
	info.scene.version       = REMIXAPI_BAKE_SCENE_BOUNDS_VERSION_EXT;
	info.scene.sceneId       = R_Bake_Hash( worldmodel->name );
	info.scene.revision      = 1;
	info.scene.sceneScale    = 0.0254f; // metres per unit
	info.scene.state         = REMIXAPI_BAKE_SCENE_READY_EXT;
	info.scene.instanceCount = 1;
	info.scene.instances     = &world;
	info.scene.lightCount    = numLights;
	info.scene.lights        = lights;
	// Probes where the map is (its bounds), not out to the skybox
	VectorCopy( worldmodel->mins, info.minimum );
	VectorCopy( worldmodel->maxs, info.maximum );

	remixapi_ErrorCode err = s_setBakeScene( &info.scene );
	if( err != REMIXAPI_ERROR_CODE_SUCCESS )
	{
		if( s_retryWorld != worldmodel )
		{
			s_retryWorld = worldmodel;
			s_retries = 5;
		}
		if( --s_retries <= 0 )
		{
			gEngfuncs.Con_Printf( S_WARN "ref_openremix: bake scene refused: %s\n", R_Remix_GetErrorString( err ));
			s_retryWorld = NULL;
		}
		return;
	}
	s_retryWorld = NULL;
	s_published = true;
	gEngfuncs.Con_Reportf( "ref_openremix: bake scene published: the world and %u static lights\n", numLights );
}

// Reports the bake's progress in the console when its state changes
void R_Bake_Frame( void )
{
	if( tr.realtime < s_nextPoll )
		return;
	s_nextPoll = tr.realtime + 1.0;

	if( s_retryWorld && s_retryWorld == tr.worldmodel )
		R_Bake_Publish( s_retryWorld );
	if( !s_getBakeStatistics || !s_published )
		return;

	remixapi_BakeStatisticsEXT stats;
	memset( &stats, 0, sizeof( stats ));
	stats.structSize = sizeof( stats );
	if( s_getBakeStatistics( &stats ) != REMIXAPI_ERROR_CODE_SUCCESS || stats.state == s_lastState )
		return;
	s_lastState = stats.state;

	static const char *states[] = { "waiting", "preparing", "tracing", "ready", "failed", "unsupported", "disabled" };
	gEngfuncs.Con_Printf( "ref_openremix: map bake %s (%u/%u probes) %s\n",
	                      stats.state < ARRAYSIZE( states ) ? states[stats.state] : "?", stats.completed, stats.probes, stats.status );
}
