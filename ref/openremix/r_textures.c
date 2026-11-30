/*
 * ref_openremix - Native OpenRemix Renderer Backend for Xash3D FWGS
 * r_textures.c - Master texture and PBR material pipeline implementation
 */

#include "r_local.h"
#include "r_remix.h"
#include "r_textures.h"
#include "r_xashrt.h"
#include "r_autopbr.h"
#include "r_ui.h"

remix_texture_t g_remixTextures[MAX_REMIX_TEXTURES];
static int      s_nextTexNum = 1;
static remixapi_MaterialHandle s_defaultMaterial = NULL;
static remixapi_TextureHandle  s_defaultTexture  = NULL;

#define MAX_GLASS_TEXTURES 256
static char s_glassTextures[MAX_GLASS_TEXTURES][32];
static int  s_numGlassTextures = 0;

static cvar_t *rt_emis         = NULL;
static cvar_t *rt_glass        = NULL;
static cvar_t *rt_fx_emis      = NULL;
static cvar_t *rt_model_fx_emis = NULL;
static cvar_t *rt_glass_texture = NULL;
static cvar_t *rt_chrome        = NULL;
static cvar_t *rt_liquid_emis   = NULL;
static cvar_t *rt_texture_nearest = NULL;
static cvar_t *rt_fx_lights = NULL;

// Set while R_Textures_CheckSettings remakes the material of this texture slot (0: none)
static int s_rebuildTexnum = 0;

static void R_Textures_FreePixels( remix_texture_t *entry )
{
	if( entry->pixels )
		Mem_Free( entry->pixels );
	if( entry->pixelsName )
		Mem_Free( entry->pixelsName );
	entry->pixels     = NULL;
	entry->pixelsName = NULL;
}

// Game textures' sampling: linear, or nearest (rt_texture_nearest) for the original's crisp texels
static int R_Textures_FilterMode( void )
{
	return rt_texture_nearest && rt_texture_nearest->value > 0.0f ? 0 : 1;
}
static cvar_t *rt_chrome_roughness = NULL;
static cvar_t *rt_chrome_reflectance = NULL;
static cvar_t *rt_water         = NULL;
static cvar_t *rt_water_dist    = NULL;
static cvar_t *rt_water_ior     = NULL;

// Absorption of the last water body created (the underwater camera medium)
static qboolean s_hasWaterMedium = false;
static float    s_waterColor[3]  = { 0.6f, 0.8f, 0.85f };
static float    s_waterDist      = 300.0f;
static float    s_waterFogEnd    = 0.0f; // where the map's water fog covers all (0: none, absorbed instead)
static cvar_t  *rt_water_fog     = NULL;

// The fog parameters of the image being uploaded (rgbdata_t fogParams: GoldSrc water keeps
// its fog colour and density in the palette), NULL when it has none
static const byte *s_uploadFog = NULL;

static void R_Textures_DestroyFx( remix_texture_t *entry );
static cvar_t *rt_refr_glass   = NULL;
static cvar_t *rt_glass_dist   = NULL;
static cvar_t *rt_glass_thin   = NULL;
static cvar_t *rt_glass_tint_r = NULL;
static cvar_t *rt_glass_tint_g = NULL;
static cvar_t *rt_glass_tint_b = NULL;

static void R_Textures_GetBaseName( const char *src, char *dst, size_t dstSize );

// 64-bit FNV-1a Hash
static inline uint64_t R_HashString64( const char *str )
{
	uint64_t hash = 14695981039346656037ULL;
	if( !str ) return hash;
	while( *str )
	{
		hash ^= (uint64_t)(unsigned char)(*str++);
		hash *= 1099511628211ULL;
	}
	return hash ? hash : 1ULL;
}

/*
 * Create fallback 16x16 white texture and diffuse material
 */
static void R_Textures_CreateDefaultMaterial( void )
{
	if( s_defaultMaterial || !g_remix.CreateTexture || !g_remix.CreateMaterial )
		return;

	const uint32_t w = 16, h = 16;
	uint32_t whitePixels[16 * 16];
	for( int i = 0; i < 16 * 16; i++ )
		whitePixels[i] = 0xFFFFFFFF; // Opaque white

	uint64_t texHash = R_HashString64( "__openremix_default_white__" );
	remixapi_TextureInfoGenerateMipsEXT mipsExt;
	memset( &mipsExt, 0, sizeof( mipsExt ) );
	mipsExt.sType    = REMIXAPI_STRUCT_TYPE_TEXTURE_GENERATE_MIPS_EXT;
	mipsExt.generate = 1;

	remixapi_TextureInfo texInfo;
	memset( &texInfo, 0, sizeof( texInfo ) );
	texInfo.sType     = REMIXAPI_STRUCT_TYPE_TEXTURE_INFO;
	texInfo.pNext     = &mipsExt;
	texInfo.hash      = texHash;
	texInfo.width     = w;
	texInfo.height    = h;
	texInfo.depth     = 1;
	texInfo.mipLevels = 1;
	texInfo.format    = REMIXAPI_FORMAT_R8G8B8A8_UNORM;
	texInfo.data      = whitePixels;
	texInfo.dataSize  = sizeof( whitePixels );

	remixapi_ErrorCode tErr = g_remix.CreateTexture( &texInfo, &s_defaultTexture );
	if( tErr != REMIXAPI_ERROR_CODE_SUCCESS )
	{
		gEngfuncs.Con_Reportf( S_ERROR "ref_openremix: Default CreateTexture failed: %u\n", (unsigned)tErr );
	}

	rpathchar_t hashStr[32];
	R_PathPrintf( hashStr, sizeof( hashStr ) / sizeof( rpathchar_t ), RPATH( "0x%llx" ), (unsigned long long)texHash );

	remixapi_MaterialInfoOpaqueEXT opaqueExt;
	memset( &opaqueExt, 0, sizeof( opaqueExt ) );
	opaqueExt.sType             = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
	opaqueExt.roughnessConstant = 0.85f;
	opaqueExt.metallicConstant  = 0.0f;
	opaqueExt.opacityConstant   = 1.0f;
	opaqueExt.useDrawCallAlphaState = 1;
	opaqueExt.alphaTestType     = 7; // ALWAYS (0 = NEVER would discard every texel)
	opaqueExt.albedoConstant.x  = 1.0f;
	opaqueExt.albedoConstant.y  = 1.0f;
	opaqueExt.albedoConstant.z  = 1.0f;

	uint64_t matHash = texHash ^ 0x9E3779B97F4A7C15ULL;
	remixapi_MaterialInfo matInfo;
	memset( &matInfo, 0, sizeof( matInfo ) );
	matInfo.sType         = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;
	matInfo.pNext         = &opaqueExt;
	matInfo.hash          = matHash;
	matInfo.albedoTexture = hashStr;
	matInfo.filterMode    = 1;
	matInfo.wrapModeU     = 1;
	matInfo.wrapModeV     = 1;

	remixapi_ErrorCode mErr = g_remix.CreateMaterial( &matInfo, &s_defaultMaterial );
	if( mErr != REMIXAPI_ERROR_CODE_SUCCESS )
	{
		gEngfuncs.Con_Reportf( S_ERROR "ref_openremix: Default CreateMaterial failed: %u\n", (unsigned)mErr );
	}
}

static remixapi_MaterialHandle s_glassMaterial = NULL;

/*
 * R_Textures_GlassTextured - Glass shows its texture (opaque-PBR coverage blend) instead of
 * being clear refractive transmission
 */
/*
 * R_Textures_GetWaterMedium - Absorption of the map's water, for the underwater camera
 */
qboolean R_Textures_GetWaterMedium( float color[3], float *distance )
{
	if( !s_hasWaterMedium )
		return false;
	VectorCopy( s_waterColor, color );
	*distance = s_waterDist;
	return true;
}

float R_Textures_GetWaterFogEnd( void )
{
	return s_hasWaterMedium ? s_waterFogEnd : 0.0f;
}

qboolean R_Textures_GlassTextured( void )
{
	return rt_glass_texture && rt_glass_texture->value > 0.0f;
}

float R_Textures_GlassOpacity( void )
{
	return R_Textures_GlassTextured() ? bound( 0.01f, rt_glass_texture->value, 1.0f ) : 1.0f;
}

remixapi_MaterialHandle R_Textures_GetGlassMaterial( void )
{
	if( s_glassMaterial )
		return s_glassMaterial;

	if( !g_remix.CreateMaterial )
		return NULL;

	remixapi_MaterialInfoTranslucentEXT transExt;
	memset( &transExt, 0, sizeof( transExt ) );
	transExt.sType                   = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_TRANSLUCENT_EXT;
	transExt.pNext                   = NULL;
	transExt.transmittanceTexture    = NULL;
	transExt.refractiveIndex         = ( rt_refr_glass ? rt_refr_glass->value : 1.52f );
	if( transExt.refractiveIndex < 1.0f ) transExt.refractiveIndex = 1.52f;

	float tintR = ( rt_glass_tint_r ? rt_glass_tint_r->value : 0.98f );
	float tintG = ( rt_glass_tint_g ? rt_glass_tint_g->value : 0.99f );
	float tintB = ( rt_glass_tint_b ? rt_glass_tint_b->value : 1.0f );
	transExt.transmittanceColor.x    = tintR;
	transExt.transmittanceColor.y    = tintG;
	transExt.transmittanceColor.z    = tintB;

	float dist = ( rt_glass_dist ? rt_glass_dist->value : 2000.0f );
	if( dist <= 0.0f ) dist = 2000.0f;
	transExt.transmittanceMeasurementDistance = dist;

	if( rt_glass_thin && rt_glass_thin->value > 0.0f )
	{
		transExt.thinWallThickness_hasvalue = 1;
		transExt.thinWallThickness_value    = 0.005f;
	}
	else
	{
		transExt.thinWallThickness_hasvalue = 0;
	}
	transExt.useDiffuseLayer         = 0;

	uint64_t matHash = R_HashString64( "__openremix_shared_glass_material__" );
	remixapi_MaterialInfo matInfo;
	memset( &matInfo, 0, sizeof( matInfo ) );
	matInfo.sType         = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;
	matInfo.pNext         = &transExt;
	matInfo.hash          = matHash;
	matInfo.albedoTexture = NULL;
	matInfo.filterMode    = 1;
	matInfo.wrapModeU     = 1;
	matInfo.wrapModeV     = 1;

	remixapi_ErrorCode err = g_remix.CreateMaterial( &matInfo, &s_glassMaterial );
	if( err != REMIXAPI_ERROR_CODE_SUCCESS )
	{
		gEngfuncs.Con_Reportf( S_ERROR "ref_openremix: CreateMaterial for shared glass failed: %u\n", (unsigned)err );
		s_glassMaterial = NULL;
	}
	else
	{
		gEngfuncs.Con_Reportf( "^2ref_openremix: Created shared ray-traced glass material (handle %p)^7\n", (void *)s_glassMaterial );
	}

	return s_glassMaterial;
}

static void R_Textures_LoadMaterialsTxt( void )
{
	s_numGlassTextures = 0;
	R_AutoPBR_ClearTypes();

	// Populate built-in standard Half-Life glass textures first
	static const char *s_builtinGlass[] = {
		"GLASS_BRIGHT",
		"GLASS_DARK",
		"GLASS_MED",
		"GLASSBLUE1",
		"GLASSBLUE2",
		"GLASSGREEEN",
		"GLASSGREEN",
		// Not C1A1_WINDOW: a painted view of pipes behind a pane, opaque
		"LAB1_GLSS1",
		"0GLASSBRICK",
		"1GLASSBRICK",
		"2GLASSBRICK",
		"3GLASSBRICK",
		"4GLASSBRICK"
	};
	for( size_t i = 0; i < sizeof( s_builtinGlass ) / sizeof( s_builtinGlass[0] ); i++ )
	{
		if( s_numGlassTextures < MAX_GLASS_TEXTURES )
		{
			Q_strncpy( s_glassTextures[s_numGlassTextures++], s_builtinGlass[i], 32 );
		}
	}

	// Try loading sound/materials.txt through engine filesystem or direct file
	fs_offset_t fileSize = 0;
	byte *fileBuf = NULL;

	if( gEngfuncs.fsapi && gEngfuncs.fsapi->LoadFileMalloc )
	{
		fileBuf = gEngfuncs.fsapi->LoadFileMalloc( "sound/materials.txt", &fileSize, false );
	}

	if( !fileBuf || fileSize <= 0 )
	{
		FILE *f = fopen( "valve/sound/materials.txt", "rb" );
		if( !f ) f = fopen( "sound/materials.txt", "rb" );
		if( f )
		{
			fseek( f, 0, SEEK_END );
			long sz = ftell( f );
			fseek( f, 0, SEEK_SET );
			if( sz > 0 )
			{
				fileBuf = (byte *)malloc( sz + 1 );
				if( fileBuf )
				{
					fread( fileBuf, 1, sz, f );
					fileBuf[sz] = '\0';
					fileSize = sz;
				}
			}
			fclose( f );
		}
	}

	if( fileBuf && fileSize > 0 )
	{
		const char *pos = (const char *)fileBuf;
		const char *end = pos + fileSize;

		while( pos < end )
		{
			// Skip whitespace
			while( pos < end && ( *pos == ' ' || *pos == '\t' || *pos == '\r' || *pos == '\n' ) )
				pos++;
			if( pos >= end ) break;

			// Skip comments
			if( pos + 1 < end && pos[0] == '/' && pos[1] == '/' )
			{
				while( pos < end && *pos != '\n' ) pos++;
				continue;
			}

			char matType = *pos++;
			while( pos < end && ( *pos == ' ' || *pos == '\t' ) ) pos++;

			char texName[64];
			int nameLen = 0;
			while( pos < end && *pos != ' ' && *pos != '\t' && *pos != '\r' && *pos != '\n' && nameLen < (int)sizeof( texName ) - 1 )
			{
				texName[nameLen++] = *pos++;
			}
			texName[nameLen] = '\0';
			R_AutoPBR_AddType( matType, texName );

			if( ( matType == 'Y' || matType == 'y' ) && nameLen > 0 )
			{
				// Check if already in list
				qboolean exists = false;
				for( int k = 0; k < s_numGlassTextures; k++ )
				{
					if( !Q_stricmp( s_glassTextures[k], texName ) )
					{
						exists = true;
						break;
					}
				}
				if( !exists && s_numGlassTextures < MAX_GLASS_TEXTURES )
				{
					Q_strncpy( s_glassTextures[s_numGlassTextures++], texName, 32 );
				}
			}

			// Advance to end of line
			while( pos < end && *pos != '\n' ) pos++;
		}

		free( fileBuf );
	}

	gEngfuncs.Con_Reportf( "^2ref_openremix: Loaded %d glass textures from materials.txt & database^7\n",
	                      s_numGlassTextures );
}

qboolean R_Textures_IsGlass( const char *name )
{
	if( !name || !*name )
		return false;

	if( rt_glass && rt_glass->value <= 0.0f )
		return false;

	char baseName[64];
	R_Textures_GetBaseName( name, baseName, sizeof( baseName ) );

	// Strip leading '{' if any (e.g. {glass)
	const char *cleanName = baseName;
	if( cleanName[0] == '{' )
		cleanName++;

	// 1. Check sound/materials.txt glass texture list ('Y')
	for( int i = 0; i < s_numGlassTextures; i++ )
	{
		if( !Q_strnicmp( cleanName, s_glassTextures[i], 12 ) )
			return true;
	}

	// 2. Case-insensitive heuristic check for glass / window keywords
	char lower[64];
	Q_strncpy( lower, cleanName, sizeof( lower ) );
	for( char *p = lower; *p; p++ )
	{
		if( *p >= 'A' && *p <= 'Z' )
			*p += ( 'a' - 'A' );
	}

	// Not "window": GoldSrc's window textures are mostly painted views through one, opaque
	// (c1a1_window, pipes behind a pane); its glass is named glass_* or listed above
	if( strstr( lower, "glass" ) || strstr( lower, "_gls" ) || strstr( lower, "glss" ) )
	{
		return true;
	}

	return false;
}

void R_Textures_Init( void )
{
	memset( g_remixTextures, 0, sizeof( g_remixTextures ) );
	s_nextTexNum = 1;
	s_defaultMaterial = NULL;
	s_defaultTexture  = NULL;

	if( gEngfuncs.Cvar_Get )
	{
		rt_emis         = gEngfuncs.Cvar_Get( "rt_emis", "1.0", FCVAR_ARCHIVE, "Texture light emission multiplier" );
		rt_glass        = gEngfuncs.Cvar_Get( "rt_glass", "1", FCVAR_ARCHIVE, "Enable OpenRemix ray-traced glass translucency" );
		rt_water        = gEngfuncs.Cvar_Get( "rt_water", "1", FCVAR_ARCHIVE, "Ray-traced water bodies (refraction, absorption, Snell's window); applies on map load" );
		rt_water_dist   = gEngfuncs.Cvar_Get( "rt_water_dist", "300", FCVAR_ARCHIVE, "Water clarity: distance in units over which the water colour is absorbed once" );
		rt_water_ior    = gEngfuncs.Cvar_Get( "rt_water_ior", "1.333", FCVAR_ARCHIVE, "Water index of refraction" );
		rt_glass_texture = gEngfuncs.Cvar_Get( "rt_glass_texture", "0.9", FCVAR_ARCHIVE, "Glass texture opacity: 0 = clear refractive glass, >0 = textured glass with reflections (applies on map load)" );
		rt_water_fog    = gEngfuncs.Cvar_Get( "rt_water_fog", "1", FCVAR_ARCHIVE, "Underwater fog density, relative to Half-Life's (0 = clear water); applies on map load" );
		rt_liquid_emis  = gEngfuncs.Cvar_Get( "rt_liquid_emis", "1", FCVAR_ARCHIVE, "Glow of glowing liquids such as toxic waste; applies on map load" );
		rt_chrome       = gEngfuncs.Cvar_Get( "rt_chrome", "1", FCVAR_ARCHIVE, "Model chrome as path-traced metal (0 = Half-Life's fake environment map); applies on model load" );
		rt_chrome_roughness = gEngfuncs.Cvar_Get( "rt_chrome_roughness", "0.3", FCVAR_ARCHIVE, "Roughness of path-traced model chrome; applies on model load" );
		rt_chrome_reflectance = gEngfuncs.Cvar_Get( "rt_chrome_reflectance", "0.6", FCVAR_ARCHIVE, "Reflectance of path-traced model chrome (steel ~0.6, polished silver ~0.95); applies on model load" );
		rt_fx_emis      = gEngfuncs.Cvar_Get( "rt_fx_emis", "4.0", FCVAR_ARCHIVE, "Emission intensity of path-traced additive effects (beams, glow sprites); applies on texture load" );
		rt_model_fx_emis = gEngfuncs.Cvar_Get( "rt_model_fx_emis", "4", FCVAR_ARCHIVE, "Glow of additive model parts (fire, muzzle flashes), relative to other additive effects (rt_fx_emis)" );
		rt_refr_glass   = gEngfuncs.Cvar_Get( "rt_refr_glass", "1.52", FCVAR_ARCHIVE, "Glass index of refraction (matching xash-rt)" );
		rt_glass_dist   = gEngfuncs.Cvar_Get( "rt_glass_dist", "2000.0", FCVAR_ARCHIVE, "Glass transmittance measurement distance" );
		rt_glass_thin   = gEngfuncs.Cvar_Get( "rt_glass_thin", "0", FCVAR_ARCHIVE, "Force thin-wall glass sheet mode without refraction" );
		rt_glass_tint_r = gEngfuncs.Cvar_Get( "rt_glass_tint_r", "0.98", FCVAR_ARCHIVE, "Glass transmittance color Red" );
		rt_glass_tint_g = gEngfuncs.Cvar_Get( "rt_glass_tint_g", "0.99", FCVAR_ARCHIVE, "Glass transmittance color Green" );
		rt_glass_tint_b = gEngfuncs.Cvar_Get( "rt_glass_tint_b", "1.00", FCVAR_ARCHIVE, "Glass transmittance color Blue" );
		rt_texture_nearest = gEngfuncs.Cvar_Get( "rt_texture_nearest", "0", FCVAR_ARCHIVE, "Nearest-neighbour texture filtering (crisp texels, as Half-Life without filtering)" );
		rt_fx_lights = gEngfuncs.Cvar_Get( "rt_fx_lights", "0", FCVAR_ARCHIVE, "Beams, sprites and sparks light their surroundings as emitters (very slow with many effects); applies on texture load" );
		R_AutoPBR_Init();
	}

	R_Textures_LoadMaterialsTxt();
	R_XRT_Init();
	R_Textures_CreateDefaultMaterial();
	R_Textures_GetGlassMaterial();
}


void R_Textures_ClearMap( void )
{
	for( int i = 1; i < MAX_REMIX_TEXTURES; i++ )
	{
		remix_texture_t *entry = &g_remixTextures[i];
		if( !entry->registered )
			continue;

		if( entry->matHandle && g_remix.DestroyMaterial )
		{
			g_remix.DestroyMaterial( entry->matHandle );
			entry->matHandle = NULL;
		}

		if( entry->texHandle && g_remix.DestroyTexture )
		{
			g_remix.DestroyTexture( entry->texHandle );
			entry->texHandle = NULL;
		}

		R_Textures_DestroyFx( entry );
		R_Textures_FreePixels( entry );
		entry->registered = false;
	}

	s_nextTexNum = 1;
	tr.particleTexture = 0;
	R_Textures_CreateDefaultMaterial();
	R_Textures_GetGlassMaterial();
}

void R_Textures_Shutdown( void )
{
	R_XRT_Shutdown();
	R_Textures_ClearMap();

	if( s_defaultMaterial && g_remix.DestroyMaterial )
	{
		g_remix.DestroyMaterial( s_defaultMaterial );
		s_defaultMaterial = NULL;
	}
	if( s_glassMaterial && g_remix.DestroyMaterial )
	{
		g_remix.DestroyMaterial( s_glassMaterial );
		s_glassMaterial = NULL;
	}
	if( s_defaultTexture && g_remix.DestroyTexture )
	{
		g_remix.DestroyTexture( s_defaultTexture );
		s_defaultTexture = NULL;
	}
}

static void R_Textures_GetBaseName( const char *src, char *dst, size_t dstSize )
{
	if( !src || !*src )
	{
		dst[0] = '\0';
		return;
	}

	const char *colon = strrchr( src, ':' );
	const char *slash = strrchr( src, '/' );
	const char *backslash = strrchr( src, '\\' );

	const char *start = src;
	if( colon && colon + 1 > start ) start = colon + 1;
	if( slash && slash + 1 > start ) start = slash + 1;
	if( backslash && backslash + 1 > start ) start = backslash + 1;

	Q_strncpy( dst, start, dstSize );

	char *dot = strrchr( dst, '.' );
	if( dot )
		*dot = '\0';
}

/*
 * R_Textures_FindExact - Full-name lookup only. Used for upload de-duplication, where the
 * base-name fallback would alias unrelated textures (e.g. every "#HUD/x(one:00).spr" frame)
 */
static int R_Textures_FindExact( const char *name )
{
	if( !name || !*name )
		return 0;

	for( int i = 1; i < MAX_REMIX_TEXTURES; i++ )
	{
		if( g_remixTextures[i].registered && !Q_stricmp( g_remixTextures[i].name, name ) )
			return i;
	}

	return 0;
}

int R_Textures_Find( const char *name )
{
	if( !name || !*name )
		return 0;

	// 1. Exact match
	int exact = R_Textures_FindExact( name );
	if( exact )
		return exact;

	// Engine-generated names (sprite frames, "#maps/..." miptex, "*particle") must match exactly
	if( name[0] == '#' || name[0] == '*' )
		return 0;

	// 2. Base name match (e.g. matching "c2a4e_w1b" against "#maps/c1a0.bsp:c2a4e_w1b.mip")
	char baseSearch[64];
	R_Textures_GetBaseName( name, baseSearch, sizeof( baseSearch ) );

	if( baseSearch[0] != '\0' )
	{
		for( int i = 1; i < MAX_REMIX_TEXTURES; i++ )
		{
			if( !g_remixTextures[i].registered )
				continue;

			char baseReg[64];
			R_Textures_GetBaseName( g_remixTextures[i].name, baseReg, sizeof( baseReg ) );

			if( !Q_stricmp( baseReg, baseSearch ) )
				return i;
		}
	}

	return 0;
}

const char *R_Textures_GetName( unsigned int texnum )
{
	if( texnum > 0 && texnum < MAX_REMIX_TEXTURES && g_remixTextures[texnum].registered )
		return g_remixTextures[texnum].name;
	return NULL;
}

/*
 * R_Textures_DestroyFx - Release a texture's additive FX variant
 */
static void R_Textures_DestroyFx( remix_texture_t *entry )
{
	if( entry->fxMatHandle && g_remix.DestroyMaterial )
		g_remix.DestroyMaterial( entry->fxMatHandle );
	if( entry->fxBrightMatHandle && g_remix.DestroyMaterial )
		g_remix.DestroyMaterial( entry->fxBrightMatHandle );
	entry->fxBrightMatHandle = NULL;
	if( entry->fxClampMatHandle && g_remix.DestroyMaterial )
		g_remix.DestroyMaterial( entry->fxClampMatHandle );
	entry->fxClampMatHandle = NULL;
	if( entry->fxTexHandle && g_remix.DestroyTexture )
		g_remix.DestroyTexture( entry->fxTexHandle );
	if( entry->emisMatHandle && g_remix.DestroyMaterial )
		g_remix.DestroyMaterial( entry->emisMatHandle );
	if( entry->lumaTexHandle && g_remix.DestroyTexture )
		g_remix.DestroyTexture( entry->lumaTexHandle );
	entry->lumaTexHandle = NULL;
	if( entry->normalTexHandle && g_remix.DestroyTexture )
		g_remix.DestroyTexture( entry->normalTexHandle );
	entry->normalTexHandle = NULL;
	entry->fxMatHandle   = NULL;
	entry->fxTexHandle   = NULL;
	entry->emisMatHandle = NULL;
	if( entry->paintMatHandle && g_remix.DestroyMaterial )
		g_remix.DestroyMaterial( entry->paintMatHandle );
	if( entry->paintTexHandle && g_remix.DestroyTexture )
		g_remix.DestroyTexture( entry->paintTexHandle );
	entry->paintMatHandle = NULL;
	entry->paintTexHandle = NULL;
}

static cvar_t *rt_wet_blood;

/*
 * R_Textures_CreatePaint - A blood decal as wet paint. Drawn alpha over, a decal of colour c and
 * alpha a leaves its surface's colour times (1 - a) plus c a; as paint it multiplies the surface
 * by 1 - a (1 - c), the same darkening into red, and the surface beneath takes the paint's
 * roughness where it covers: a wet film
 */
static void R_Textures_CreatePaint( remix_texture_t *entry, uint32_t width, uint32_t height, const byte *rgba )
{
	if( !rt_wet_blood )
		rt_wet_blood = gEngfuncs.Cvar_Get( "rt_wet_blood", "1", FCVAR_ARCHIVE, "Blood decals are wet: they darken the surface and make it glossy (applies on level load)" );
	if( rt_wet_blood->value <= 0.0f || !g_remix.CreateTexture || !g_remix.CreateMaterial )
		return;

	const size_t numPixels = (size_t)width * height;
	byte *paint = (byte *)Mem_Malloc( r_temppool, numPixels * 4 );
	for( size_t i = 0; i < numPixels; i++ )
	{
		const float a = rgba[i * 4 + 3] / 255.0f;
		for( int c = 0; c < 3; c++ )
			paint[i * 4 + c] = (byte)( 255.0f * ( 1.0f - a * ( 1.0f - rgba[i * 4 + c] / 255.0f )) + 0.5f );
		paint[i * 4 + 3] = rgba[i * 4 + 3]; // where it is paint: its coverage for the finish
	}

	const uint64_t hash = entry->texHash ^ 0x5041494E54000000ULL; // "PAINT"
	remixapi_TextureInfo info;
	memset( &info, 0, sizeof( info ));
	info.sType     = REMIXAPI_STRUCT_TYPE_TEXTURE_INFO;
	info.hash      = hash;
	info.width     = width;
	info.height    = height;
	info.depth     = 1;
	info.mipLevels = 1;
	info.format    = REMIXAPI_FORMAT_R8G8B8A8_UNORM;
	info.data      = paint;
	info.dataSize  = (uint64_t)numPixels * 4;
	const qboolean ok = g_remix.CreateTexture( &info, &entry->paintTexHandle ) == REMIXAPI_ERROR_CODE_SUCCESS;
	Mem_Free( paint );
	if( !ok )
	{
		entry->paintTexHandle = NULL;
		return;
	}

	rpathchar_t path[32];
	R_PathPrintf( path, ARRAYSIZE( path ), RPATH( "0x%llx" ), (unsigned long long)hash );

	remixapi_MaterialInfoPaintFinishEXT finish;
	memset( &finish, 0, sizeof( finish ));
	finish.sType   = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_PAINT_FINISH_EXT;
	finish.enabled = 1;

	remixapi_MaterialInfoOpaqueEXT opaque;
	memset( &opaque, 0, sizeof( opaque ));
	opaque.sType                 = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
	opaque.pNext                 = &finish;
	opaque.roughnessConstant     = 0.03f; // wet: a pool's near-mirror sheen
	opaque.metallicConstant      = 0.5f; // its reflections take the blood's red rather than staying white
	opaque.opacityConstant       = 1.0f;
	opaque.albedoConstant.x      = opaque.albedoConstant.y = opaque.albedoConstant.z = 1.0f;
	opaque.useDrawCallAlphaState = 1;
	opaque.alphaTestType         = 7; // ALWAYS; the draw call's test decides (R_Decals_Draw)

	remixapi_MaterialInfo mat;
	memset( &mat, 0, sizeof( mat ));
	mat.sType         = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;
	mat.pNext         = &opaque;
	mat.hash          = hash ^ 0x9E3779B97F4A7C15ULL;
	mat.albedoTexture = path;
	mat.filterMode    = R_Textures_FilterMode();
	mat.wrapModeU     = 1;
	mat.wrapModeV     = 1;
	if( g_remix.CreateMaterial( &mat, &entry->paintMatHandle ) != REMIXAPI_ERROR_CODE_SUCCESS )
		entry->paintMatHandle = NULL;
}

remixapi_MaterialHandle R_Textures_GetPaintMaterial( unsigned int texnum )
{
	if( texnum == 0 || texnum >= MAX_REMIX_TEXTURES || !g_remixTextures[texnum].registered )
		return NULL;
	return g_remixTextures[texnum].paintMatHandle;
}

// Effects (beams, sprites, sparks) glow without lighting their surroundings as emitters: their
// meshes change every frame, and every triangle that has ever been one stays a retired light slot
// in OpenRemix's light tree, rebuilt and uploaded each frame (the Resonance Cascade: 487,000 slots,
// 167 ms a frame). rt_fx_lights 1 lets them light the scene
static void R_Textures_FxEmission( remixapi_MaterialInfoEmissionEXT *emission, remixapi_MaterialInfoSelfIlluminationEXT *self )
{
	memset( emission, 0, sizeof( *emission ) );
	emission->sType                   = REMIXAPI_STRUCT_TYPE_MATERIAL_EMISSION_EXT;
	emission->suppressLightGeneration = rt_fx_lights && rt_fx_lights->value > 0.0f ? 0 : 1;
	self->pNext                       = emission;
}

/*
 * R_Textures_CreateFx - Build the path-traced stand-in for an additive sprite frame.
 * The path tracer only blends by coverage, so alpha becomes the texel's brightness
 * (black = fully transparent) and RGB is normalized; coverage blending then gives
 * c + dst * (1 - max(c)), close to additive. The material is self-illuminated so the
 * effect glows with its texture * vertex colour and lights the scene.
 */
static void R_Textures_CreateFx( remix_texture_t *entry, const char *name, uint32_t width, uint32_t height, const byte *rgbaData )
{
	if( !g_remix.CreateTexture || !g_remix.CreateMaterial )
		return;

	uint32_t numPixels = width * height;
	byte *fx = (byte *)Mem_Malloc( r_temppool, numPixels * 4 );
	if( !fx )
		return;

	for( uint32_t i = 0; i < numPixels; i++ )
	{
		const byte *src = &rgbaData[i * 4];
		byte m = Q_max( src[0], Q_max( src[1], src[2] ) );
		// Respect texels the sprite itself marks transparent
		m = (byte)( ( (uint32_t)m * src[3] ) / 255 );
		// Its brightness is gamma encoded, the coverage linear: a ray's faint tail (64 of 255) is
		// 0.05 of the core's light, not a quarter. As a quarter, at the effects' strength, the
		// ricochet's rays reached the edges of its quad at full brightness, a glowing square
		m = (byte)( powf( m / 255.0f, 2.2f ) * 255.0f + 0.5f );
		if( m == 0 )
		{
			fx[i * 4 + 0] = fx[i * 4 + 1] = fx[i * 4 + 2] = fx[i * 4 + 3] = 0;
			continue;
		}

		if( m == 0 )
		{
			fx[i * 4 + 0] = fx[i * 4 + 1] = fx[i * 4 + 2] = fx[i * 4 + 3] = 0;
			continue;
		}

		for( int c = 0; c < 3; c++ )
			fx[i * 4 + c] = (byte)Q_min( 255, ( (uint32_t)src[c] * 255 ) / Q_max( 1, Q_max( src[0], Q_max( src[1], src[2] ) ) ) );
		fx[i * 4 + 3] = m;
	}

	uint64_t fxHash = entry->texHash ^ 0xF00DFACE0BEA0000ULL;

	remixapi_TextureInfoGenerateMipsEXT mipsExt;
	memset( &mipsExt, 0, sizeof( mipsExt ) );
	mipsExt.sType    = REMIXAPI_STRUCT_TYPE_TEXTURE_GENERATE_MIPS_EXT;
	mipsExt.generate = 1;

	remixapi_TextureInfo texInfo;
	memset( &texInfo, 0, sizeof( texInfo ) );
	texInfo.sType     = REMIXAPI_STRUCT_TYPE_TEXTURE_INFO;
	texInfo.pNext     = &mipsExt;
	texInfo.hash      = fxHash;
	texInfo.width     = width;
	texInfo.height    = height;
	texInfo.depth     = 1;
	texInfo.mipLevels = 1;
	texInfo.format    = REMIXAPI_FORMAT_R8G8B8A8_UNORM;
	texInfo.data      = fx;
	texInfo.dataSize  = (uint64_t)numPixels * 4;

	remixapi_ErrorCode err = g_remix.CreateTexture( &texInfo, &entry->fxTexHandle );
	Mem_Free( fx );
	if( err != REMIXAPI_ERROR_CODE_SUCCESS )
	{
		gEngfuncs.Con_Reportf( S_WARN "ref_openremix: CreateTexture (fx) failed for %s (code %u)\n", name, (unsigned)err );
		entry->fxTexHandle = NULL;
		return;
	}

	rpathchar_t hashStr[32];
	R_PathPrintf( hashStr, sizeof( hashStr ) / sizeof( rpathchar_t ), RPATH( "0x%llx" ), (unsigned long long)fxHash );

	remixapi_MaterialInfoSelfIlluminationEXT selfExt;
	memset( &selfExt, 0, sizeof( selfExt ) );
	selfExt.sType     = REMIXAPI_STRUCT_TYPE_MATERIAL_SELF_ILLUMINATION_EXT;
	selfExt.mask      = REMIXAPI_SELF_ILLUMINATION_MASK_NONE_EXT;
	selfExt.maskScale = 1.0f;
	remixapi_MaterialInfoEmissionEXT fxEmission;
	R_Textures_FxEmission( &fxEmission, &selfExt );

	remixapi_MaterialInfoOpaqueEXT opaqueExt;
	memset( &opaqueExt, 0, sizeof( opaqueExt ) );
	opaqueExt.sType                 = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
	opaqueExt.pNext                 = &selfExt;
	opaqueExt.albedoConstant.x      = 1.0f;
	opaqueExt.albedoConstant.y      = 1.0f;
	opaqueExt.albedoConstant.z      = 1.0f;
	opaqueExt.opacityConstant       = 1.0f;
	opaqueExt.useDrawCallAlphaState = 1;
	opaqueExt.alphaTestType         = 7; // ALWAYS

	float intensity = rt_fx_emis ? rt_fx_emis->value : 4.0f;
	if( intensity <= 0.0f )
		intensity = 0.001f;

	remixapi_MaterialInfo matInfo;
	memset( &matInfo, 0, sizeof( matInfo ) );
	matInfo.sType                   = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;
	matInfo.pNext                   = &opaqueExt;
	matInfo.hash                    = fxHash ^ 0x9E3779B97F4A7C15ULL;
	matInfo.albedoTexture           = hashStr;
	matInfo.emissiveIntensity       = intensity;
	matInfo.emissiveColorConstant.x = 1.0f;
	matInfo.emissiveColorConstant.y = 1.0f;
	matInfo.emissiveColorConstant.z = 1.0f;
	matInfo.filterMode              = R_Textures_FilterMode();
	matInfo.wrapModeU               = 1;
	matInfo.wrapModeV               = 1;

	err = g_remix.CreateMaterial( &matInfo, &entry->fxMatHandle );
	if( err != REMIXAPI_ERROR_CODE_SUCCESS )
	{
		gEngfuncs.Con_Reportf( S_WARN "ref_openremix: CreateMaterial (fx) failed for %s (code %u)\n", name, (unsigned)err );
		entry->fxMatHandle = NULL;
	}

	matInfo.hash      ^= 0x434C414D50000000ULL; // "CLAMP"
	matInfo.wrapModeU  = 0; // Clamp to edge (Remix encoding: 3 clamps to a transparent black border)
	matInfo.wrapModeV  = 0;
	if( g_remix.CreateMaterial( &matInfo, &entry->fxClampMatHandle ) != REMIXAPI_ERROR_CODE_SUCCESS )
		entry->fxClampMatHandle = NULL;
}

/*
 * R_Textures_CreateSkyMaterial - A skybox face's material: the sky layer shows texture * albedo
 * constant, so the constant is the sky's brightness against the lit world. Skybox faces are
 * clamped at the edges so they do not bleed into each other; scrolling cloud layers repeat.
 * The caller destroys it.
 */
remixapi_MaterialHandle R_Textures_CreateSkyMaterial( unsigned int texnum, float brightness, qboolean repeat )
{
	if( texnum == 0 || texnum >= MAX_REMIX_TEXTURES || !g_remixTextures[texnum].registered ||
	    !g_remixTextures[texnum].texHandle || !g_remix.CreateMaterial )
		return NULL;

	const remix_texture_t *entry = &g_remixTextures[texnum];
	rpathchar_t hashStr[32];
	R_PathPrintf( hashStr, sizeof( hashStr ) / sizeof( rpathchar_t ), RPATH( "0x%llx" ), (unsigned long long)entry->texHash );

	remixapi_MaterialInfoOpaqueEXT opaqueExt;
	memset( &opaqueExt, 0, sizeof( opaqueExt ) );
	opaqueExt.sType            = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
	opaqueExt.albedoConstant.x = brightness;
	opaqueExt.albedoConstant.y = brightness;
	opaqueExt.albedoConstant.z = brightness;
	opaqueExt.opacityConstant  = 1.0f;
	opaqueExt.alphaTestType    = 7; // ALWAYS

	remixapi_MaterialInfo matInfo;
	memset( &matInfo, 0, sizeof( matInfo ) );
	matInfo.sType         = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;
	matInfo.pNext         = &opaqueExt;
	matInfo.hash          = entry->texHash ^ 0x5C1B0F0E5C1B0F0EULL ^ (uint64_t)( brightness * 1000.0f ) ^ ( repeat ? 0x8000000000000000ULL : 0 );
	matInfo.albedoTexture = hashStr;
	matInfo.filterMode    = 1; // Linear
	matInfo.wrapModeU     = repeat ? 1 : 0; // Wrap or clamp to edge (3, clamp to border, drew the box's edges dark)
	matInfo.wrapModeV     = repeat ? 1 : 0;

	remixapi_MaterialHandle handle = NULL;
	if( g_remix.CreateMaterial( &matInfo, &handle ) != REMIXAPI_ERROR_CODE_SUCCESS )
		return NULL;
	return handle;
}

/*
 * R_Textures_GetAverageColor - The texture's mean linear colour
 */
qboolean R_Textures_GetAverageColor( unsigned int texnum, float color[3] )
{
	if( texnum == 0 || texnum >= MAX_REMIX_TEXTURES || !g_remixTextures[texnum].registered )
		return false;
	VectorCopy( g_remixTextures[texnum].avgColor, color );
	return true;
}

/*
 * R_Textures_GetFxMaterialScaled - The additive variant glowing `scale` times as bright (sparks and
 * tracers outshine glows and beams), made on first use; the plain variant at scale 1
 */
remixapi_MaterialHandle R_Textures_GetFxMaterialScaled( unsigned int texnum, float scale )
{
	if( texnum == 0 || texnum >= MAX_REMIX_TEXTURES || !g_remixTextures[texnum].registered )
		return NULL;
	remix_texture_t *entry = &g_remixTextures[texnum];
	if( scale == 1.0f || !entry->fxTexHandle || !g_remix.CreateMaterial )
		return entry->fxMatHandle;
	if( entry->fxBrightMatHandle && entry->fxBrightScale == scale )
		return entry->fxBrightMatHandle;

	if( entry->fxBrightMatHandle && g_remix.DestroyMaterial )
		g_remix.DestroyMaterial( entry->fxBrightMatHandle );
	entry->fxBrightMatHandle = NULL;

	// The same texture as the plain variant (R_Textures_CreateFx)
	const uint64_t fxHash = entry->texHash ^ 0xF00DFACE0BEA0000ULL;
	rpathchar_t hashStr[32];
	R_PathPrintf( hashStr, sizeof( hashStr ) / sizeof( rpathchar_t ), RPATH( "0x%llx" ), (unsigned long long)fxHash );

	remixapi_MaterialInfoSelfIlluminationEXT selfExt;
	memset( &selfExt, 0, sizeof( selfExt ) );
	selfExt.sType     = REMIXAPI_STRUCT_TYPE_MATERIAL_SELF_ILLUMINATION_EXT;
	selfExt.mask      = REMIXAPI_SELF_ILLUMINATION_MASK_NONE_EXT;
	selfExt.maskScale = 1.0f;
	remixapi_MaterialInfoEmissionEXT fxEmission;
	R_Textures_FxEmission( &fxEmission, &selfExt );

	remixapi_MaterialInfoOpaqueEXT opaqueExt;
	memset( &opaqueExt, 0, sizeof( opaqueExt ) );
	opaqueExt.sType                 = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
	opaqueExt.pNext                 = &selfExt;
	opaqueExt.albedoConstant.x      = 1.0f;
	opaqueExt.albedoConstant.y      = 1.0f;
	opaqueExt.albedoConstant.z      = 1.0f;
	opaqueExt.opacityConstant       = 1.0f;
	opaqueExt.useDrawCallAlphaState = 1;
	opaqueExt.alphaTestType         = 7; // ALWAYS

	const float base = rt_fx_emis && rt_fx_emis->value > 0.0f ? rt_fx_emis->value : 0.001f;

	remixapi_MaterialInfo matInfo;
	memset( &matInfo, 0, sizeof( matInfo ) );
	matInfo.sType                   = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;
	matInfo.pNext                   = &opaqueExt;
	matInfo.hash                    = fxHash ^ 0x9E3779B97F4A7C15ULL ^ 0x0B51A4E5CA1ED000ULL;
	matInfo.albedoTexture           = hashStr;
	matInfo.emissiveIntensity       = base * scale;
	matInfo.emissiveColorConstant.x = 1.0f;
	matInfo.emissiveColorConstant.y = 1.0f;
	matInfo.emissiveColorConstant.z = 1.0f;
	matInfo.filterMode              = R_Textures_FilterMode();
	matInfo.wrapModeU               = 1;
	matInfo.wrapModeV               = 1;

	if( g_remix.CreateMaterial( &matInfo, &entry->fxBrightMatHandle ) != REMIXAPI_ERROR_CODE_SUCCESS )
		entry->fxBrightMatHandle = NULL;
	entry->fxBrightScale = scale;
	return entry->fxBrightMatHandle ? entry->fxBrightMatHandle : entry->fxMatHandle;
}

/*
 * R_Textures_GetFxMaterial - Self-illuminated additive variant, or NULL if the texture has none
 */
remixapi_MaterialHandle R_Textures_GetFxMaterial( unsigned int texnum )
{
	if( texnum > 0 && texnum < MAX_REMIX_TEXTURES && g_remixTextures[texnum].registered )
		return g_remixTextures[texnum].fxMatHandle;
	return NULL;
}

// For a sprite quad: clamped at its edges (the repeating one where there is none)
remixapi_MaterialHandle R_Textures_GetFxSpriteMaterial( unsigned int texnum )
{
	if( texnum > 0 && texnum < MAX_REMIX_TEXTURES && g_remixTextures[texnum].registered )
		return g_remixTextures[texnum].fxClampMatHandle ? g_remixTextures[texnum].fxClampMatHandle : g_remixTextures[texnum].fxMatHandle;
	return NULL;
}

/*
 * R_Textures_GetFxStudioMaterial - The additive variant of a model texture (STUDIO_NF_ADDITIVE, or
 * a model drawn in additive render mode: flames, muzzle flashes), made from its kept pixels the
 * first time it is drawn so
 */
remixapi_MaterialHandle R_Textures_GetFxStudioMaterial( unsigned int texnum )
{
	if( texnum == 0 || texnum >= MAX_REMIX_TEXTURES || !g_remixTextures[texnum].registered )
		return NULL;
	remix_texture_t *entry = &g_remixTextures[texnum];
	if( !entry->fxMatHandle && entry->pixels && entry->pixelsName )
		R_Textures_CreateFx( entry, entry->pixelsName, entry->width, entry->height, entry->pixels );
	if( !entry->fxMatHandle )
		return NULL;
	return R_Textures_GetFxMaterialScaled( texnum, rt_model_fx_emis && rt_model_fx_emis->value > 0.0f ? rt_model_fx_emis->value : 1.0f );
}

qboolean R_Textures_IsShaftTexture( unsigned int texnum )
{
	if( texnum == 0 || texnum >= MAX_REMIX_TEXTURES || !g_remixTextures[texnum].registered )
		return false;

	// Half-Life's additive light beams: the tram ride's sun shafts, the spinning warning lamps'
	// beams (c1a3yellow), the rotating searchlights' (fade2)
	static const char *beams[] = { "c0a0yellow", "c1a3yellow", "fade2" };
	char baseName[64];
	R_Textures_GetBaseName( g_remixTextures[texnum].name, baseName, sizeof( baseName ));
	for( size_t i = 0; i < ARRAYSIZE( beams ); i++ )
		if( !Q_stricmp( baseName, beams[i] ))
			return true;

	// XashRT's emissiveMult 0.01 (x rt_xrt_emis = 1): lamps are 0.1 and up
	xrt_material_t xrtMat;
	return R_XRT_GetMaterial( g_remixTextures[texnum].name, &xrtMat ) && xrtMat.emissive >= 0.0f && xrtMat.emissive < 2.0f;
}

qboolean R_Textures_IsFakeLightShaft( unsigned int texnum )
{
	cvar_t *fog = gEngfuncs.pfnGetCvarPointer( "rt_fog" );
	return fog && fog->value > 0.0f && R_Textures_IsShaftTexture( texnum );
}

/*
 * R_Textures_GetEmissiveMaterial - Self-illuminated material sampling the texture as uploaded.
 * Used for additive brush entities: coverage comes from the draw's texture factor (renderamt)
 */
remixapi_MaterialHandle R_Textures_GetEmissiveMaterial( unsigned int texnum )
{
	if( texnum == 0 || texnum >= MAX_REMIX_TEXTURES || !g_remixTextures[texnum].registered )
		return NULL;

	remix_texture_t *entry = &g_remixTextures[texnum];
	if( entry->emisMatHandle || !entry->texHandle || !g_remix.CreateMaterial )
		return entry->emisMatHandle;

	rpathchar_t hashStr[32];
	R_PathPrintf( hashStr, sizeof( hashStr ) / sizeof( rpathchar_t ), RPATH( "0x%llx" ), (unsigned long long)entry->texHash );

	remixapi_MaterialInfoSelfIlluminationEXT selfExt;
	memset( &selfExt, 0, sizeof( selfExt ) );
	selfExt.sType     = REMIXAPI_STRUCT_TYPE_MATERIAL_SELF_ILLUMINATION_EXT;
	selfExt.mask      = REMIXAPI_SELF_ILLUMINATION_MASK_NONE_EXT;
	selfExt.maskScale = 1.0f;

	remixapi_MaterialInfoOpaqueEXT opaqueExt;
	memset( &opaqueExt, 0, sizeof( opaqueExt ) );
	opaqueExt.sType                 = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
	opaqueExt.pNext                 = &selfExt;
	opaqueExt.albedoConstant.x      = 1.0f;
	opaqueExt.albedoConstant.y      = 1.0f;
	opaqueExt.albedoConstant.z      = 1.0f;
	opaqueExt.opacityConstant       = 1.0f;
	opaqueExt.useDrawCallAlphaState = 1;
	opaqueExt.alphaTestType         = 7; // ALWAYS

	float intensity = rt_fx_emis ? rt_fx_emis->value : 4.0f;
	if( intensity <= 0.0f )
		intensity = 0.001f;

	remixapi_MaterialInfo matInfo;
	memset( &matInfo, 0, sizeof( matInfo ) );
	matInfo.sType                   = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;
	matInfo.pNext                   = &opaqueExt;
	matInfo.hash                    = entry->texHash ^ 0xE3155E1F00000000ULL;
	matInfo.albedoTexture           = hashStr;
	matInfo.emissiveIntensity       = intensity;
	matInfo.emissiveColorConstant.x = 1.0f;
	matInfo.emissiveColorConstant.y = 1.0f;
	matInfo.emissiveColorConstant.z = 1.0f;
	matInfo.filterMode              = R_Textures_FilterMode();
	matInfo.wrapModeU               = 1;
	matInfo.wrapModeV               = 1;

	if( g_remix.CreateMaterial( &matInfo, &entry->emisMatHandle ) != REMIXAPI_ERROR_CODE_SUCCESS )
	{
		gEngfuncs.Con_Reportf( S_WARN "ref_openremix: CreateMaterial (emissive) failed for %s\n", entry->name );
		entry->emisMatHandle = NULL;
	}

	return entry->emisMatHandle;
}

remixapi_MaterialHandle R_Textures_GetMaterial( unsigned int texnum )
{
	if( texnum > 0 && texnum < MAX_REMIX_TEXTURES && g_remixTextures[texnum].registered )
	{
		if( g_remixTextures[texnum].matHandle )
			return g_remixTextures[texnum].matHandle;
	}
	return s_defaultMaterial;
}

/*
 * Texture lights

GoldSrc's maps were lit partly by their light textures: the compiler gave the textures listed
in lights.rad a brightness, and their faces lit the level. The list is not in the game files, so
the textures are recognised by themselves, for any game or mod: Valve's, Gearbox's and most
mappers' light textures are named "~..." (the emitting copy of a texture; the copy without the
tilde, "light2a", is the same lamp switched off or broken). The runtime makes lights of glowing
surfaces itself, in the path tracer and the Forward+ bake alike: a light texture only has to glow.
*/
typedef enum
{
	TEXLIGHT_NONE,
	TEXLIGHT_SCREEN,  // computer screens, panels, indicators: a faint glow
	TEXLIGHT_FIXTURE, // lamps: they light the room
} texlight_kind_t;

static qboolean R_Textures_NameIsLight( const char *name )
{
	if( strstr( name, "light" ) || strstr( name, "lght" ) || strstr( name, "lgt" ) || strstr( name, "lite" ) ||
	    strstr( name, "lamp" ) || strstr( name, "spot" ))
		return true;
	// Tram and train lights: trn_lt1, ba_trn_lt1
	for( const char *p = strstr( name, "_lt" ); p; p = strstr( p + 1, "_lt" ))
		if( p[3] >= '0' && p[3] <= '9' )
			return true;
	return false;
}

// A tilde texture with no lamp in its name is one when much of it is bright: either very bright
// (white ceiling panels, ~generic65) or far brighter than the rest (domes in a dark frame,
// ~generic86r). Panels and screens are lit in a small part (indicators, screen content) or evenly
// grey (wall panels, ~c2a4_w2)
static qboolean R_Textures_LooksLikeLamp( const byte *rgba, uint32_t width, uint32_t height, qboolean named )
{
	const size_t numPixels = (size_t)width * height;
	if( !rgba || !numPixels )
		return false;

	float maxLum = 0.0f, sum = 0.0f;
	for( size_t i = 0; i < numPixels; i++ )
	{
		const float lum = 0.2126f * rgba[i * 4 + 0] + 0.7152f * rgba[i * 4 + 1] + 0.0722f * rgba[i * 4 + 2];
		maxLum = Q_max( maxLum, lum );
		sum += lum;
	}
	float brightSum = 0.0f;
	size_t bright = 0;
	for( size_t i = 0; i < numPixels; i++ )
	{
		const float lum = 0.2126f * rgba[i * 4 + 0] + 0.7152f * rgba[i * 4 + 1] + 0.0722f * rgba[i * 4 + 2];
		if( lum > 0.55f * maxLum )
		{
			brightSum += lum;
			bright++;
		}
	}
	if( !bright )
		return false;

	const float coverage = (float)bright / numPixels;
	const float brightMean = brightSum / bright, mean = sum / numPixels;
	if( coverage < 0.25f )
		return false;
	// A lamp by name too (light_green, c3a2_light): half of it fairly bright is enough
	if( named && coverage >= 0.5f && brightMean >= 150.0f )
		return true;
	return brightMean >= 165.0f || ( coverage >= 0.28f && brightMean >= 110.0f && brightMean >= 1.9f * mean );
}

static texlight_kind_t R_Textures_LightKind( const char *baseName, const byte *rgba, uint32_t width, uint32_t height )
{
	// Without an animation frame ("+0", "+a", "-1") or render-mode prefix ("{", "!"), lowercase
	char name[64];
	const char *s = baseName;
	// "+a".."+j": a toggled texture's other state, for lamps the switched off one (darker)
	const qboolean altFrame = s[0] == '+' && (( s[1] >= 'a' && s[1] <= 'j' ) || ( s[1] >= 'A' && s[1] <= 'J' ));
	if(( s[0] == '+' || s[0] == '-' ) && s[1] )
		s += 2;
	while( *s == '{' || *s == '!' )
		s++;
	Q_strncpy( name, s, sizeof( name ));
	for( char *p = name; *p; p++ )
		if( *p >= 'A' && *p <= 'Z' )
			*p += 'a' - 'A';

	if( name[0] == '~' )
	{
		// A lamp's other state is lit only if it looks it (an alarm's second colour, not "off")
		if(( R_Textures_NameIsLight( name + 1 ) && !altFrame ) || R_Textures_LooksLikeLamp( rgba, width, height, false ))
			return TEXLIGHT_FIXTURE;
		return TEXLIGHT_SCREEN;
	}

	if( R_Textures_NameIsLight( name ))
	{
		// The unlit copies of the tilde lamps (light2a, gymlight) and dead ones
		if( !Q_strncmp( name, "light", 5 ) && name[5] >= '0' && name[5] <= '9' )
			return TEXLIGHT_NONE;
		if( !Q_strcmp( name, "gymlight" ) || strstr( name, "dead" ) || strstr( name, "broke" ) || strstr( name, "_off" ))
			return TEXLIGHT_NONE;
		// Without the tilde a lamp's name is not enough: tnnl_lgtbrd2 is the metal board under
		// tunnel lights, skkylightdim and flatbed_lite2 unlit copies. Lamps look like one
		// (skkylite, litepanel1, tech_lite1, emerglight)
		return R_Textures_LooksLikeLamp( rgba, width, height, true ) ? TEXLIGHT_FIXTURE : TEXLIGHT_NONE;
	}

	// Panels without the tilde (lab1_comp10b, drkmtl_scrn) are the copies that do not glow
	return TEXLIGHT_NONE;
}

/*
 * R_Textures_CreateBrightMask - Emission mask for emissive textures with no authored mask:
 * the texture's own colour where it is near its brightest (lamp panels, lit screen
 * content), fading to black below (fixture frames, bezels, the surrounding wall)
 */
static qboolean R_Textures_CreateBrightMask( remix_texture_t *entry, const byte *rgba, uint32_t width, uint32_t height,
                                             float strength, uint64_t hash, rpathchar_t *out, size_t outLen )
{
	if( !g_remix.CreateTexture || !rgba )
		return false;

	const size_t numPixels = (size_t)width * height;
	float maxLum = 0.0f;
	for( size_t i = 0; i < numPixels; i++ )
	{
		float lum = 0.2126f * rgba[i * 4 + 0] + 0.7152f * rgba[i * 4 + 1] + 0.0722f * rgba[i * 4 + 2];
		maxLum = Q_max( maxLum, lum );
	}
	if( maxLum < 16.0f )
		return false;

	byte *mask = (byte *)Mem_Malloc( r_temppool, numPixels * 4 );
	if( !mask )
		return false;

	// Everything else keeps a faint base glow of about its normally lit brightness
	// (1 / strength), so a lamp's dimmer surround doesn't turn into a black ring. Not a faint
	// glow's (a screen's): there that base is the whole panel glowing at its own colour
	const float base = strength >= 12.0f ? bound( 0.0f, 1.0f / strength, 0.25f ) : 0.0f;
	const float lo = 0.55f * maxLum, hi = 0.85f * maxLum;
	for( size_t i = 0; i < numPixels; i++ )
	{
		float lum = 0.2126f * rgba[i * 4 + 0] + 0.7152f * rgba[i * 4 + 1] + 0.0722f * rgba[i * 4 + 2];
		float t = bound( 0.0f, ( lum - lo ) / ( hi - lo ), 1.0f );
		t = t * t * ( 3.0f - 2.0f * t ); // smoothstep
		t = base + ( 1.0f - base ) * t;
		for( int c = 0; c < 3; c++ )
			mask[i * 4 + c] = (byte)( rgba[i * 4 + c] * t );
		mask[i * 4 + 3] = 255;
	}

	remixapi_TextureInfo info;
	memset( &info, 0, sizeof( info ) );
	info.sType     = REMIXAPI_STRUCT_TYPE_TEXTURE_INFO;
	info.hash      = hash;
	info.width     = width;
	info.height    = height;
	info.depth     = 1;
	info.mipLevels = 1;
	info.format    = REMIXAPI_FORMAT_R8G8B8A8_UNORM;
	info.data      = mask;
	info.dataSize  = (uint64_t)numPixels * 4;

	if( entry->lumaTexHandle && g_remix.DestroyTexture )
		g_remix.DestroyTexture( entry->lumaTexHandle );
	entry->lumaTexHandle = NULL;

	qboolean ok = g_remix.CreateTexture( &info, &entry->lumaTexHandle ) == REMIXAPI_ERROR_CODE_SUCCESS;
	Mem_Free( mask );
	if( ok )
		R_PathPrintf( out, outLen, RPATH( "0x%llx" ), (unsigned long long)hash );
	return ok;
}

/*
 * R_Textures_CreateToggleMask - Emission mask of a toggled texture ("+0~name" with "+a~name"):
 * what this state lights that the other does not. A lit sign's letters (+0~fifties_cau: red
 * letters, dark in +a, on a white plate) are not its brightest texels; the plate is.
 * Returns 1 with the mask made, -1 when this state lights nothing (the off one), 0 when the
 * texture has no other state to compare with
 */
// A toggled tilde texture's other state: "+0~name" for "+a~name" and back (map textures are named
// "#maps/<map>.bsp:+0~name.mip"). False when the name is not one
static qboolean R_Textures_ToggleSibling( const char *name, char *out, size_t outLen )
{
	Q_strncpy( out, name, outLen );
	char *frame = NULL;
	for( char *p = out; p[0] && p[1] && p[2]; p++ )
		if( p[0] == '+' && p[2] == '~' )
			frame = p + 1;
	if( !frame )
		return false;
	if( *frame >= '0' && *frame <= '9' )
		*frame = 'a' + ( *frame - '0' );
	else if( *frame >= 'a' && *frame <= 'j' )
		*frame = '0' + ( *frame - 'a' );
	else if( *frame >= 'A' && *frame <= 'J' )
		*frame = '0' + ( *frame - 'A' );
	else
		return false;
	return true;
}

// The loaded texture of that name that kept its pixels (map and model textures), or 0
static int R_Textures_FindWithPixels( const char *name )
{
	for( int i = 1; i < MAX_REMIX_TEXTURES; i++ )
	{
		const remix_texture_t *e = &g_remixTextures[i];
		if( e->registered && e->pixels && e->pixelsName && !Q_stricmp( e->pixelsName, name ))
			return i;
	}
	return 0;
}

static int R_Textures_CreateToggleMask( remix_texture_t *entry, const char *name, const byte *rgba, uint32_t width, uint32_t height,
                                        uint64_t hash, rpathchar_t *out, size_t outLen )
{
	char sibling[256];
	if( !g_remix.CreateTexture || !rgba || !R_Textures_ToggleSibling( name, sibling, sizeof( sibling )))
		return 0;

	// The other state as the map loaded it: only a state the map uses (a WAD may hold one for a
	// texture the map animates through +0..+3 instead, whose frames would then glow unlike each
	// other). Whichever state loads first is remade when the other one does (R_Textures_UploadRGBA)
	const int loaded = R_Textures_FindWithPixels( sibling );
	if( loaded <= 0 || g_remixTextures[loaded].width != width || g_remixTextures[loaded].height != height )
		return 0;
	const byte *other = g_remixTextures[loaded].pixels;

	const size_t numPixels = (size_t)width * height;
	float maxDiff = 0.0f;
	for( size_t i = 0; i < numPixels; i++ )
	{
		float d = 0.2126f * ( rgba[i * 4 + 0] - other[i * 4 + 0] ) + 0.7152f * ( rgba[i * 4 + 1] - other[i * 4 + 1] ) +
		          0.0722f * ( rgba[i * 4 + 2] - other[i * 4 + 2] );
		maxDiff = Q_max( maxDiff, d );
	}

	int result = -1;
	byte *mask = maxDiff >= 24.0f ? (byte *)Mem_Malloc( r_temppool, numPixels * 4 ) : NULL;
	if( mask )
	{
		const float lo = 0.15f * maxDiff, hi = 0.45f * maxDiff;
		for( size_t i = 0; i < numPixels; i++ )
		{
			float d = 0.2126f * ( rgba[i * 4 + 0] - other[i * 4 + 0] ) + 0.7152f * ( rgba[i * 4 + 1] - other[i * 4 + 1] ) +
			          0.0722f * ( rgba[i * 4 + 2] - other[i * 4 + 2] );
			float t = bound( 0.0f, ( d - lo ) / ( hi - lo ), 1.0f );
			t = t * t * ( 3.0f - 2.0f * t );
			for( int c = 0; c < 3; c++ )
				mask[i * 4 + c] = (byte)( rgba[i * 4 + c] * t );
			mask[i * 4 + 3] = 255;
		}

		remixapi_TextureInfo info;
		memset( &info, 0, sizeof( info ) );
		info.sType     = REMIXAPI_STRUCT_TYPE_TEXTURE_INFO;
		info.hash      = hash;
		info.width     = width;
		info.height    = height;
		info.depth     = 1;
		info.mipLevels = 1;
		info.format    = REMIXAPI_FORMAT_R8G8B8A8_UNORM;
		info.data      = mask;
		info.dataSize  = (uint64_t)numPixels * 4;

		if( entry->lumaTexHandle && g_remix.DestroyTexture )
			g_remix.DestroyTexture( entry->lumaTexHandle );
		entry->lumaTexHandle = NULL;

		result = 0;
		if( g_remix.CreateTexture( &info, &entry->lumaTexHandle ) == REMIXAPI_ERROR_CODE_SUCCESS )
		{
			R_PathPrintf( out, outLen, RPATH( "0x%llx" ), (unsigned long long)hash );
			result = 1;
		}
		Mem_Free( mask );
	}

	return result;
}

/*
 * Upload RGBA pixel data to OpenRemix and construct Material
 */
// A free texture slot, or 0 when every one is in use. Slots are reused once freed: a counter
// that wrapped around overwrote textures still in use (the menu's, the view models') after
// enough levels in one session
static int R_Textures_AllocSlot( void )
{
	for( int tries = 1; tries < MAX_REMIX_TEXTURES; tries++ )
	{
		const int texnum = s_nextTexNum++;
		if( s_nextTexNum >= MAX_REMIX_TEXTURES )
			s_nextTexNum = 1;
		if( !g_remixTextures[texnum].registered )
			return texnum;
	}

	gEngfuncs.Con_Printf( S_ERROR "ref_openremix: out of texture slots (%d)\n", MAX_REMIX_TEXTURES );
	return 0;
}

static int R_Textures_UploadRGBA( const char *name, uint32_t width, uint32_t height, const byte *rgbaData, uint32_t flags )
{
	if( !name || width == 0 || height == 0 || !rgbaData )
		return 0;

	// Check if already registered (a rebuild names its slot: entry names are truncated)
	const qboolean rebuild = s_rebuildTexnum > 0;
	int existing = rebuild ? s_rebuildTexnum : R_Textures_FindExact( name );
	if( existing > 0 && g_remixTextures[existing].matHandle && !rebuild )
		return existing;

	int texnum = existing > 0 ? existing : R_Textures_AllocSlot();
	if( !texnum )
		return 0;

	char baseName[64];
	R_Textures_GetBaseName( name, baseName, sizeof( baseName ) );

	remix_texture_t *entry = &g_remixTextures[texnum];
	Q_strncpy( entry->name, name, sizeof( entry->name ) );
	entry->width         = width;
	entry->height        = height;
	entry->flags         = flags;
	// Decals are named with a '{' too, but their alpha is a gradient (scorch marks, blood edges)
	entry->isCutout      = ( baseName[0] == '{' ) && !FBitSet( flags, TF_DECAL );
	// Map textures ("...name.mip") only: the engine's built-in textures are named with a '*' too
	// ("*particle", "*white"), and as water they lost their image
	const size_t nameLength = Q_strlen( name );
	entry->isWater       = ( baseName[0] == '!' || baseName[0] == '*' ) && nameLength > 4 && !Q_stricmp( name + nameLength - 4, ".mip" );
	entry->isSky         = ( !Q_strnicmp( baseName, "sky", 3 ) || !Q_strnicmp( baseName, "scrollsky", 9 ) );
	entry->isGlass       = R_Textures_IsGlass( baseName );

	// Mean linear colour, over at most about 4096 sampled texels
	{
		const uint32_t numPixels = width * height;
		const uint32_t step = Q_max( 1u, numPixels / 4096u );
		double sum[3] = { 0.0, 0.0, 0.0 };
		uint32_t samples = 0;
		for( uint32_t i = 0; i < numPixels; i += step, samples++ )
			for( int c = 0; c < 3; c++ )
				sum[c] += pow( rgbaData[i * 4 + c] / 255.0, 2.2 );
		for( int c = 0; c < 3; c++ )
			entry->avgColor[c] = samples ? (float)( sum[c] / samples ) : 0.0f;
	}

	// XashRT content (rt/): material overrides and replacement textures
	xrt_material_t xrtMat;
	qboolean hasXrt = R_XRT_GetMaterial( name, &xrtMat );
	if( hasXrt && xrtMat.glass )
		entry->isGlass = true;
	entry->registered    = true;

	// 1. Create OpenRemix 3D Texture
	uint64_t texHash = R_HashString64( name );
	entry->texHash   = texHash;

	remixapi_TextureInfoGenerateMipsEXT mipsExt;
	memset( &mipsExt, 0, sizeof( mipsExt ) );
	mipsExt.sType    = REMIXAPI_STRUCT_TYPE_TEXTURE_GENERATE_MIPS_EXT;
	mipsExt.generate = 1;

	const byte *uploadData = rgbaData;
	byte *sanitizedBuffer = NULL;
	if( entry->isCutout && rgbaData && width > 0 && height > 0 )
	{
		uint32_t numPixels = width * height;
		sanitizedBuffer = (byte *)Mem_Malloc( r_temppool, numPixels * 4 );
		if( sanitizedBuffer )
		{
			memcpy( sanitizedBuffer, rgbaData, numPixels * 4 );
			for( uint32_t i = 0; i < numPixels; i++ )
			{
				byte r = sanitizedBuffer[i * 4 + 0];
				byte g = sanitizedBuffer[i * 4 + 1];
				byte b = sanitizedBuffer[i * 4 + 2];
				byte a = sanitizedBuffer[i * 4 + 3];

				// Half-Life 1-bit alpha test: blue palette index 255 (0, 0, 255) or 0 alpha is transparent
				if( a == 0 || ( r == 0 && g == 0 && b == 255 ) )
					sanitizedBuffer[i * 4 + 3] = 0;
				else
					sanitizedBuffer[i * 4 + 3] = 255;
			}
			uploadData = sanitizedBuffer;
		}
	}

	remixapi_TextureInfo texInfo;
	memset( &texInfo, 0, sizeof( texInfo ) );
	texInfo.sType     = REMIXAPI_STRUCT_TYPE_TEXTURE_INFO;
	texInfo.pNext     = &mipsExt;
	texInfo.hash      = texHash;
	texInfo.width     = width;
	texInfo.height    = height;
	texInfo.depth     = 1;
	texInfo.mipLevels = 1;
	texInfo.format    = REMIXAPI_FORMAT_R8G8B8A8_UNORM;
	texInfo.data      = uploadData;
	texInfo.dataSize  = (uint64_t)width * height * 4;

	// A rebuild remakes the material alone: the texture stays
	if( g_remix.CreateTexture && !rebuild )
	{
		remixapi_ErrorCode err = g_remix.CreateTexture( &texInfo, &entry->texHandle );
		if( err != REMIXAPI_ERROR_CODE_SUCCESS )
		{
			gEngfuncs.Con_Reportf( S_WARN "ref_openremix: CreateTexture failed for %s (code %u)\n", name, (unsigned)err );
		}
	}

	if( sanitizedBuffer )
	{
		Mem_Free( sanitizedBuffer );
		sanitizedBuffer = NULL;
	}

	rpathchar_t hashStr[32];
	R_PathPrintf( hashStr, sizeof( hashStr ) / sizeof( rpathchar_t ), RPATH( "0x%llx" ), (unsigned long long)texHash );

	uint64_t matHash = texHash ^ 0x9E3779B97F4A7C15ULL;
	entry->matHash   = matHash;

	float emisMultiplier = ( rt_emis ? rt_emis->value : 1.0f );
	if( emisMultiplier < 0.0f ) emisMultiplier = 0.0f;

	// 2. Create OpenRemix Material
	remixapi_MaterialInfoTranslucentEXT transExt;
	remixapi_MaterialInfoOpaqueEXT opaqueExt;

	// Clear glass: refractive transmission with no texture. Textured glass: the texture at
	// rt_glass_texture opacity, smooth so it reflects (GoldSrc-style, no refraction).
	qboolean clearGlass = entry->isGlass && !R_Textures_GlassTextured();

	// Water ("!" / "*" textures, XashRT isWater): a refractive body that absorbs with depth;
	// seen from below it shows Snell's window and total internal reflection
	qboolean waterBody = ( entry->isWater || ( hasXrt && xrtMat.water ) ) && !( hasXrt && xrtMat.opaque ) && !entry->isSky && !clearGlass &&
	                     rt_water && rt_water->value > 0.0f;
	remixapi_MaterialInfoTranslucentEXT waterExt;
	remixapi_MaterialTranslucentFogEXT waterFog;
	remixapi_MaterialNormalEncodingEXT waterNormalEnc;
	remixapi_MaterialNormalScrollEXT waterScroll;
	rpathchar_t waterNormal[32];
	qboolean hasWaterNormal = false;

	if( waterBody )
	{
		// Absorption colour: the texture's average, normalised so the brightest channel passes
		// 90% per measurement distance (HL water textures are dark; their hue is what matters)
		double sum[3] = { 0, 0, 0 };
		const size_t numPixels = (size_t)width * height;
		for( size_t i = 0; i < numPixels; i++ )
			for( int c = 0; c < 3; c++ )
				sum[c] += rgbaData[i * 4 + c];
		float avg[3], peak = 1e-3f;
		for( int c = 0; c < 3; c++ )
		{
			avg[c] = (float)( sum[c] / ( numPixels * 255.0 ) );
			peak = Q_max( peak, avg[c] );
		}

		memset( &waterExt, 0, sizeof( waterExt ) );
		waterExt.sType           = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_TRANSLUCENT_EXT;
		waterExt.refractiveIndex = ( rt_water_ior && rt_water_ior->value >= 1.0f ) ? rt_water_ior->value : 1.333f;
		waterExt.transmittanceColor.x = bound( 0.05f, avg[0] / peak * 0.9f, 0.98f );
		waterExt.transmittanceColor.y = bound( 0.05f, avg[1] / peak * 0.9f, 0.98f );
		waterExt.transmittanceColor.z = bound( 0.05f, avg[2] / peak * 0.9f, 0.98f );
		waterExt.transmittanceMeasurementDistance = ( rt_water_dist && rt_water_dist->value > 1.0f ) ? rt_water_dist->value : 300.0f;

		s_hasWaterMedium = true;
		s_waterColor[0] = waterExt.transmittanceColor.x;
		s_waterColor[1] = waterExt.transmittanceColor.y;
		s_waterColor[2] = waterExt.transmittanceColor.z;
		s_waterDist     = waterExt.transmittanceMeasurementDistance;

		// Under water: Half-Life's fog (GL_EXP, density fogParams[3] * 0.000025 per unit), its
		// colour the medium's. Colour^(d / D) falls like exp(-density d) for the colour's mean
		// when D = -ln(mean) / density
		s_waterFogEnd = 0.0f; // this water's own, or none
		const float fogScale = rt_water_fog ? rt_water_fog->value : 1.0f;
		if( s_uploadFog && s_uploadFog[3] > 0 && ( s_uploadFog[0] || s_uploadFog[1] || s_uploadFog[2] ) && fogScale > 0.0f )
		{
			float mean = 0.0f;
			for( int c = 0; c < 3; c++ )
			{
				s_waterColor[c] = bound( 0.02f, s_uploadFog[c] / 255.0f, 0.98f );
				mean += s_waterColor[c] / 3.0f;
			}
			const float density = s_uploadFog[3] * 0.000025f * fogScale;
			s_waterDist = -logf( mean ) / density;
			// Faded as Source fades water (linearly into the fog colour), to where the
			// game's exponential fog covers 95%
			s_waterFogEnd = 3.0f / density;
		}

		// Waves: XashRT's water normal map, scrolled in three layers like Source's water
		hasWaterNormal = R_XRT_GetFileTexture( "rt/WaterNormal_n.ktx2", waterNormal, ARRAYSIZE( waterNormal ) );
		if( hasWaterNormal )
		{
			memset( &waterScroll, 0, sizeof( waterScroll ) );
			waterScroll.sType     = REMIXAPI_STRUCT_TYPE_MATERIAL_NORMAL_SCROLL_EXT;
			waterScroll.layers    = 3;
			waterScroll.base[0]   = 0.02f;  waterScroll.base[1]   = 0.01f;
			waterScroll.layer1[0] = -0.015f; waterScroll.layer1[1] = 0.02f;
			waterScroll.layer2[0] = 0.01f;  waterScroll.layer2[1] = -0.025f;

			memset( &waterNormalEnc, 0, sizeof( waterNormalEnc ) );
			waterNormalEnc.sType    = REMIXAPI_STRUCT_TYPE_MATERIAL_NORMAL_ENCODING_EXT;
			waterNormalEnc.pNext    = &waterScroll;
			waterNormalEnc.encoding = 5; // Source water: scrolled tangent-space map
			waterExt.pNext = &waterNormalEnc;
		}

		// What lies behind the surface fades into the fog colour, the body's own colour
		if( s_waterFogEnd > 0.0f )
		{
			memset( &waterFog, 0, sizeof( waterFog ));
			waterFog.sType         = REMIXAPI_STRUCT_TYPE_MATERIAL_TRANSLUCENT_FOG_EXT;
			waterFog.pNext         = waterExt.pNext;
			waterFog.fogEnd        = s_waterFogEnd;
			waterFog.fogStart      = 0.0f;
			waterFog.refractTint   = (remixapi_Float3D){ 1.0f, 1.0f, 1.0f };
			waterExt.pNext         = &waterFog;
			waterExt.transmittanceColor.x = s_waterColor[0];
			waterExt.transmittanceColor.y = s_waterColor[1];
			waterExt.transmittanceColor.z = s_waterColor[2];
		}
	}

	// XashRT PBR maps: _orm packs roughness in green and metallic in blue (RayTracedGL1's
	// NULL_ROUGHNESS_METALLIC swizzle); _n is a tangent-space (OpenGL convention) normal map
	rpathchar_t xrtOrm[32], xrtNormal[32];
	qboolean hasOrm    = !clearGlass && !waterBody && R_XRT_GetReplacementTexture( name, "_orm", xrtOrm, ARRAYSIZE( xrtOrm ) );
	// Clear glass takes XashRT's normal map too: its bumps focus light into caustics
	qboolean hasNormal = !waterBody && R_XRT_GetReplacementTexture( name, "_n", xrtNormal, ARRAYSIZE( xrtNormal ) );

	// XashRT's replacement image for the texture
	rpathchar_t xrtAlbedo[32];
	const qboolean hasXrtAlbedo = R_XRT_GetReplacementTexture( name, "", xrtAlbedo, ARRAYSIZE( xrtAlbedo ) );

	// Studio textures (#<model>/<texture>.mdl) carry the model's texture flags; others carry TF_*.
	// Chrome is our fallback: XashRT's material for the texture, when it has one, comes first
	const size_t nameLen = Q_strlen( name );
	const qboolean studioTexture = nameLen > 4 && !Q_stricmp( name + nameLen - 4, ".mdl" );
	const qboolean chrome = rt_chrome && rt_chrome->value > 0.0f && !clearGlass && !waterBody &&
	                        FBitSet( flags, STUDIO_NF_CHROME ) && studioTexture &&
	                        !hasXrt && !hasOrm && !hasNormal && !hasXrtAlbedo;

	// Auto PBR (r_autopbr.c) for map and model textures with nothing authored: XashRT's values
	// and maps win channel by channel, and none of it touches a texture XashRT replaces (the
	// generated maps would not fit its image). USD mods replace the whole material by its hash
	float autoMetallic = 0.0f, autoRoughness = 0.85f;
	qboolean autoBumps = false, autoMaterial = false;
	rpathchar_t autoNormal[32];
	qboolean hasAutoNormal = false;
	const qboolean autoPbr = R_AutoPBR_Enabled() && ( studioTexture || ( nameLen > 4 && !Q_stricmp( name + nameLen - 4, ".mip" ))) &&
	                         !clearGlass && !waterBody && !entry->isGlass && !entry->isSky && !entry->isWater && !chrome && !hasXrtAlbedo;
	if( entry->normalTexHandle && g_remix.DestroyTexture )
		g_remix.DestroyTexture( entry->normalTexHandle );
	entry->normalTexHandle = NULL;
	if( autoPbr )
	{
		autoMaterial = !hasOrm && R_AutoPBR_Classify( baseName, studioTexture, &autoMetallic, &autoRoughness, &autoBumps );
		if( !autoMaterial )
			autoBumps = true;
		// Not over cutouts' see-through texels, whose colour is no surface
		if( autoBumps && !hasNormal && !entry->isCutout )
			hasAutoNormal = R_AutoPBR_CreateNormalMap( rgbaData, width, height, texHash ^ 0x4E4F524D414C4D50ULL, &entry->normalTexHandle,
			                                           autoNormal, ARRAYSIZE( autoNormal ));
	}
	remixapi_MaterialPbrRemapEXT pbrRemap;
	remixapi_MaterialNormalEncodingEXT normalEnc;
	memset( &pbrRemap, 0, sizeof( pbrRemap ) );
	pbrRemap.sType = REMIXAPI_STRUCT_TYPE_MATERIAL_PBR_REMAP_EXT;
	pbrRemap.roughness.channel  = 1;
	pbrRemap.roughness.exponent = 1.0f;
	pbrRemap.roughness.scale    = 1.0f;
	pbrRemap.metallic.channel   = 2;
	pbrRemap.metallic.exponent  = 1.0f;
	pbrRemap.metallic.scale     = 1.0f;
	memset( &normalEnc, 0, sizeof( normalEnc ) );
	normalEnc.sType    = REMIXAPI_STRUCT_TYPE_MATERIAL_NORMAL_ENCODING_EXT;
	normalEnc.encoding = 3; // tangent GL

	if( clearGlass )
	{
		memset( &transExt, 0, sizeof( transExt ) );
		transExt.sType                   = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_TRANSLUCENT_EXT;
		transExt.pNext                   = hasNormal ? (void *)&normalEnc : NULL;
		// For pure ray-traced refractive glass, transmittanceTexture must be NULL so Beer-Lambert
		// does not absorb all background light based on dark legacy diffuse pixel colors.
		transExt.transmittanceTexture    = NULL;
		transExt.refractiveIndex         = ( rt_refr_glass ? rt_refr_glass->value : 1.52f );
		if( transExt.refractiveIndex < 1.0f ) transExt.refractiveIndex = 1.52f;

		float tintR = ( rt_glass_tint_r ? rt_glass_tint_r->value : 0.98f );
		float tintG = ( rt_glass_tint_g ? rt_glass_tint_g->value : 0.99f );
		float tintB = ( rt_glass_tint_b ? rt_glass_tint_b->value : 1.0f );
		transExt.transmittanceColor.x    = tintR;
		transExt.transmittanceColor.y    = tintG;
		transExt.transmittanceColor.z    = tintB;

		float dist = ( rt_glass_dist ? rt_glass_dist->value : 2000.0f );
		if( dist <= 0.0f ) dist = 2000.0f;
		transExt.transmittanceMeasurementDistance = dist;

		if( rt_glass_thin && rt_glass_thin->value > 0.0f )
		{
			transExt.thinWallThickness_hasvalue = 1;
			transExt.thinWallThickness_value    = 0.005f;
		}
		else
		{
			transExt.thinWallThickness_hasvalue = 0;
		}
		transExt.useDiffuseLayer         = 0;
	}
	else
	{
		memset( &opaqueExt, 0, sizeof( opaqueExt ) );
		opaqueExt.sType             = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
		opaqueExt.roughnessConstant = 0.85f;
		opaqueExt.metallicConstant  = 0.0f;
		opaqueExt.opacityConstant   = 1.0f;
		opaqueExt.useDrawCallAlphaState = 1;
		opaqueExt.alphaTestType     = 7; // ALWAYS (0 = NEVER would discard every texel)
		opaqueExt.albedoConstant.x  = 1.0f;
		opaqueExt.albedoConstant.y  = 1.0f;
		opaqueExt.albedoConstant.z  = 1.0f;

		if( entry->isCutout )
		{
			opaqueExt.alphaTestType       = 4; // GREATER
			opaqueExt.alphaReferenceValue = 127;
		}

		if( entry->isGlass )
		{
			opaqueExt.opacityConstant   = R_Textures_GlassOpacity();
			opaqueExt.roughnessConstant = 0.05f;
		}

		if( autoMaterial )
		{
			opaqueExt.metallicConstant  = autoMetallic;
			opaqueExt.roughnessConstant = autoRoughness;
		}

		if( hasXrt && xrtMat.metallic >= 0.0f )
			opaqueExt.metallicConstant = xrtMat.metallic;
		if( hasXrt && xrtMat.roughness >= 0.0f )
			opaqueExt.roughnessConstant = xrtMat.roughness;

		// Model chrome (STUDIO_NF_CHROME) faked reflections with view-dependent texture coordinates;
		// the path tracer reflects the scene, so it becomes metal tinted by the texture's mean colour
		// at rt_chrome_reflectance (only where XashRT has no material for it, see above)
		if( chrome )
		{
			const float reflectance = rt_chrome_reflectance ? bound( 0.0f, rt_chrome_reflectance->value, 1.0f ) : 0.6f;
			const float peak = Q_max( entry->avgColor[0], Q_max( entry->avgColor[1], entry->avgColor[2] ));
			const float scale = peak > 0.001f ? reflectance / peak : 0.0f;
			opaqueExt.albedoConstant.x  = peak > 0.001f ? entry->avgColor[0] * scale : reflectance;
			opaqueExt.albedoConstant.y  = peak > 0.001f ? entry->avgColor[1] * scale : reflectance;
			opaqueExt.albedoConstant.z  = peak > 0.001f ? entry->avgColor[2] * scale : reflectance;
			opaqueExt.metallicConstant  = 1.0f;
			opaqueExt.roughnessConstant = rt_chrome_roughness ? bound( 0.0f, rt_chrome_roughness->value, 1.0f ) : 0.3f;
		}

		if( hasOrm )
		{
			opaqueExt.roughnessTexture = xrtOrm;
			opaqueExt.metallicTexture  = xrtOrm;
			pbrRemap.pNext   = hasNormal ? (void *)&normalEnc : NULL;
			opaqueExt.pNext  = &pbrRemap;
		}
		else if( hasNormal || hasAutoNormal )
		{
			opaqueExt.pNext = &normalEnc;
		}
	}

	rpathchar_t maskHashStr[32];

	rpathchar_t xrtEmissive[32];
	const rpathchar_t *albedoPath = hasXrtAlbedo ? xrtAlbedo : hashStr;

	// A screen's glow that lights nothing (below)
	remixapi_MaterialInfoEmissionEXT screenEmission;
	memset( &screenEmission, 0, sizeof( screenEmission ));
	screenEmission.sType                   = REMIXAPI_STRUCT_TYPE_MATERIAL_EMISSION_EXT;
	screenEmission.suppressLightGeneration = 1;

	remixapi_MaterialInfo matInfo;
	memset( &matInfo, 0, sizeof( matInfo ) );
	matInfo.sType         = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;
	matInfo.pNext         = clearGlass ? (void *)&transExt : waterBody ? (void *)&waterExt : (void *)&opaqueExt;
	matInfo.hash          = matHash;
	matInfo.albedoTexture = ( clearGlass || waterBody || chrome ) ? NULL : albedoPath;
	if( waterBody && hasWaterNormal )
		matInfo.normalTexture = waterNormal;
	else if( hasNormal )
		matInfo.normalTexture = xrtNormal;
	else if( hasAutoNormal )
		matInfo.normalTexture = autoNormal;
	matInfo.filterMode    = R_Textures_FilterMode();
	matInfo.wrapModeU     = 1; // Repeat
	matInfo.wrapModeV     = 1; // Repeat

	// XashRT's material list covers Half-Life's textures: its entries decide. Other textures (Blue
	// Shift's and Opposing Force's, mods') are recognised as below, as without XashRT
	if( !entry->isGlass && !waterBody && R_XRT_Active() && ( hasXrt || R_XRT_GetReplacementTexture( name, "_e", xrtEmissive, ARRAYSIZE( xrtEmissive ))))
	{
		// XashRT: emissiveMult / texture lights, masked by the _e map when one exists
		qboolean hasEmissiveMap = R_XRT_GetReplacementTexture( name, "_e", xrtEmissive, ARRAYSIZE( xrtEmissive ) );
		float strength = ( hasXrt && xrtMat.emissive > 0.0f ) ? xrtMat.emissive : hasEmissiveMap ? 10.0f : 0.0f;
		if( strength > 0.0f && emisMultiplier > 0.0f )
		{
			matInfo.emissiveColorConstant.x = 1.0f;
			matInfo.emissiveColorConstant.y = 1.0f;
			matInfo.emissiveColorConstant.z = 1.0f;
			matInfo.emissiveIntensity       = strength * emisMultiplier;
			// XashRT's _e map, else the texture's brightest areas (lamp panels, screen content).
			// GoldSrc's fullbright palette range is no guide: some lights are entirely
			// fullbright (frame included), others have none. Glowing liquids (toxic waste) are
			// GoldSrc's fullbright turbulent surfaces: the whole texture, at about its own
			// brightness rather than a lamp's
			if( entry->isWater )
			{
				matInfo.emissiveIntensity = ( rt_liquid_emis ? Q_max( rt_liquid_emis->value, 0.0f ) : 1.0f ) * emisMultiplier;
				matInfo.emissiveTexture   = albedoPath;
			}
			else if( hasEmissiveMap )
				matInfo.emissiveTexture = xrtEmissive;
			else if( R_Textures_CreateBrightMask( entry, rgbaData, width, height, strength * emisMultiplier, texHash ^ 0x4252494748544D4BULL, maskHashStr, ARRAYSIZE( maskHashStr ) ) )
				matInfo.emissiveTexture = maskHashStr;
			else
				matInfo.emissiveTexture = albedoPath;
		}
	}
	else if( !entry->isGlass && !waterBody )
	{
		// Light textures (see R_Textures_LightKind): lamps light the room, screens glow faintly
		const texlight_kind_t kind = R_Textures_LightKind( baseName, rgbaData, width, height );
		// A toggled texture ("+0~name" and "+a~name") lights what its other state does not: nothing
		// in the off state, and a sign's letters rather than its plate (+0~fifties_cau, the white
		// plate looking like a lamp's panel). Lamps keep their brightest texels
		const int toggle = kind != TEXLIGHT_NONE && emisMultiplier > 0.0f ?
			R_Textures_CreateToggleMask( entry, name, rgbaData, width, height, texHash ^ 0x544F47474C454D4BULL, maskHashStr, ARRAYSIZE( maskHashStr )) : 0;
		qboolean isLightFixture = kind == TEXLIGHT_FIXTURE && toggle >= 0;
		qboolean isScreen = kind == TEXLIGHT_SCREEN && toggle >= 0;
		if( isLightFixture && toggle > 0 )
		{
			const char *s = baseName + 2; // past "+0"
			while( *s == '{' || *s == '!' || *s == '~' )
				s++;
			char lower[64];
			Q_strncpy( lower, s, sizeof( lower ));
			for( char *p = lower; *p; p++ )
				if( *p >= 'A' && *p <= 'Z' )
					*p += 'a' - 'A';
			if( !R_Textures_NameIsLight( lower ))
			{
				isLightFixture = false;
				isScreen = true;
			}
		}
		cvar_t *debug = gEngfuncs.pfnGetCvarPointer( "rt_debug" );
		if( debug && debug->value > 0.0f && kind != TEXLIGHT_NONE )
			gEngfuncs.Con_Printf( "ref_openremix: texture light %s: %s%s\n", name, isLightFixture ? "lamp" : isScreen ? "screen" : "off",
			                      toggle > 0 ? " (lit part of its toggle)" : "" );

		if( isLightFixture && emisMultiplier > 0.0f )
		{
			matInfo.emissiveColorConstant.x = 1.0f;
			matInfo.emissiveColorConstant.y = 1.0f;
			matInfo.emissiveColorConstant.z = 1.0f;
			// As XashRT's lamps (emissiveMult 0.1 x 100 and lightIntensity 100 x 0.05): 150, ten
			// times theirs, made the lamps it does not list (Blue Shift's, Opposing Force's, some of
			// Half-Life's) blaze beside the ones it does
			matInfo.emissiveIntensity       = 15.0f * emisMultiplier;
			matInfo.emissiveTexture         = R_Textures_CreateBrightMask( entry, rgbaData, width, height, matInfo.emissiveIntensity, texHash ^ 0x4252494748544D4BULL, maskHashStr, ARRAYSIZE( maskHashStr ) ) ? maskHashStr : hashStr;
		}
		else if( isScreen && emisMultiplier > 0.0f )
		{
			matInfo.emissiveColorConstant.x = 1.0f;
			matInfo.emissiveColorConstant.y = 1.0f;
			matInfo.emissiveColorConstant.z = 1.0f;
			// As bright as what it shows: a panel that is dark throughout (~lab1_comp3f, c1a3's
			// tripwire emitters, at most 47 of 255) glowed white at a lit screen's strength in the
			// dark rooms it is in. Screens with content brighter than mid grey keep it
			float maxLum = 0.0f;
			for( size_t i = 0; i < (size_t)width * height; i++ )
				maxLum = Q_max( maxLum, 0.2126f * rgbaData[i * 4 + 0] + 0.7152f * rgbaData[i * 4 + 1] + 0.0722f * rgbaData[i * 4 + 2] );
			const float dim = Q_min( maxLum / 128.0f, 1.0f );
			matInfo.emissiveIntensity       = 10.0f * Q_max( dim * dim * dim, 0.02f ) * emisMultiplier;
			// A toggled sign's lit part, else the brightest texels
			if( toggle == 0 )
				matInfo.emissiveTexture = R_Textures_CreateBrightMask( entry, rgbaData, width, height, matInfo.emissiveIntensity, texHash ^ 0x4252494748544D4BULL, maskHashStr, ARRAYSIZE( maskHashStr ) ) ? maskHashStr : hashStr;
			else
				matInfo.emissiveTexture = maskHashStr;
			if( debug && debug->value > 0.0f )
				gEngfuncs.Con_Printf( "ref_openremix: screen %s: %dx%d max %.0f intensity %.2f mask %s\n", name, width, height, maxLum,
				                      matInfo.emissiveIntensity, matInfo.emissiveTexture == maskHashStr ? "made" : "albedo" );
			// Screens glow but light nothing: their light is their few bright texels (indicators,
			// screen content), as many tiny, intense lights splotching the walls around them and
			// taking samples from the lamps
			if( matInfo.pNext == (void *)&opaqueExt )
			{
				screenEmission.pNext = opaqueExt.pNext;
				opaqueExt.pNext      = &screenEmission;
			}
		}
	}

	// Optional PBR suffix detection: check for <name>_n, <name>_r, <name>_m, <name>_e
	char pbrPath[128];
	rpathchar_t normHashStr[32] = { 0 };
	rpathchar_t emisHashStr[32] = { 0 };

	// Normal map check
	Q_snprintf( pbrPath, sizeof( pbrPath ), "textures/%s_n.tga", name );
	rgbdata_t *pbrPic = gEngfuncs.FS_LoadImage ? gEngfuncs.FS_LoadImage( pbrPath, NULL, 0 ) : NULL;
	if( !pbrPic )
	{
		Q_snprintf( pbrPath, sizeof( pbrPath ), "textures/%s_norm.tga", name );
		pbrPic = gEngfuncs.FS_LoadImage ? gEngfuncs.FS_LoadImage( pbrPath, NULL, 0 ) : NULL;
	}
	if( pbrPic )
	{
		if( pbrPic->type != PF_RGBA_32 && gEngfuncs.Image_Process )
			gEngfuncs.Image_Process( &pbrPic, 0, 0, IMAGE_FORCE_RGBA, 0.0f );

		if( pbrPic && pbrPic->buffer )
		{
			uint64_t normHash = R_HashString64( pbrPath );
			R_PathPrintf( normHashStr, sizeof( normHashStr ) / sizeof( rpathchar_t ), RPATH( "0x%llx" ), (unsigned long long)normHash );

			remixapi_TextureInfo normTexInfo = texInfo;
			normTexInfo.hash     = normHash;
			normTexInfo.width    = pbrPic->width;
			normTexInfo.height   = pbrPic->height;
			normTexInfo.data     = pbrPic->buffer;
			normTexInfo.dataSize = (uint64_t)pbrPic->width * pbrPic->height * 4;

			remixapi_TextureHandle hNorm = NULL;
			if( g_remix.CreateTexture )
				g_remix.CreateTexture( &normTexInfo, &hNorm );

			matInfo.normalTexture = normHashStr;
		}
		if( pbrPic ) gEngfuncs.FS_FreeImage( pbrPic );
	}

	// PBR Emissive map check
	Q_snprintf( pbrPath, sizeof( pbrPath ), "textures/%s_e.tga", name );
	rgbdata_t *emisPic = gEngfuncs.FS_LoadImage ? gEngfuncs.FS_LoadImage( pbrPath, NULL, 0 ) : NULL;
	if( !emisPic )
	{
		Q_snprintf( pbrPath, sizeof( pbrPath ), "textures/%s_luma.tga", name );
		emisPic = gEngfuncs.FS_LoadImage ? gEngfuncs.FS_LoadImage( pbrPath, NULL, 0 ) : NULL;
	}
	if( emisPic )
	{
		if( emisPic->type != PF_RGBA_32 && gEngfuncs.Image_Process )
			gEngfuncs.Image_Process( &emisPic, 0, 0, IMAGE_FORCE_RGBA, 0.0f );

		if( emisPic && emisPic->buffer )
		{
			uint64_t emisHash = R_HashString64( pbrPath );
			R_PathPrintf( emisHashStr, sizeof( emisHashStr ) / sizeof( rpathchar_t ), RPATH( "0x%llx" ), (unsigned long long)emisHash );

			remixapi_TextureInfo emisTexInfo = texInfo;
			emisTexInfo.hash     = emisHash;
			emisTexInfo.width    = emisPic->width;
			emisTexInfo.height   = emisPic->height;
			emisTexInfo.data     = emisPic->buffer;
			emisTexInfo.dataSize = (uint64_t)emisPic->width * emisPic->height * 4;

			remixapi_TextureHandle hEmis = NULL;
			if( g_remix.CreateTexture )
				g_remix.CreateTexture( &emisTexInfo, &hEmis );

			matInfo.emissiveTexture = emisHashStr;
			matInfo.emissiveIntensity = 40.0f * ( emisMultiplier > 0.0f ? emisMultiplier : 1.0f );
			matInfo.emissiveColorConstant.x = 1.0f;
			matInfo.emissiveColorConstant.y = 1.0f;
			matInfo.emissiveColorConstant.z = 1.0f;
		}
		if( emisPic ) gEngfuncs.FS_FreeImage( emisPic );
	}

	if( g_remix.CreateMaterial )
	{
		remixapi_ErrorCode err = g_remix.CreateMaterial( &matInfo, &entry->matHandle );
		if( err != REMIXAPI_ERROR_CODE_SUCCESS )
		{
			gEngfuncs.Con_Reportf( S_WARN "ref_openremix: CreateMaterial failed for %s (code %u)\n", name, (unsigned)err );
			entry->matHandle = s_defaultMaterial;
		}
		else if( clearGlass )
		{
			gEngfuncs.Con_Printf( "^2ref_openremix: Created ray-traced glass material for '%s' (IOR=%.2f, dist=%.1f)^7\n",
			                      name, transExt.refractiveIndex, transExt.transmittanceMeasurementDistance );
		}
	}

	// World sprite frames ("#sprites/x.spr(...).spr", not "#HUD/...") get an additive FX variant
	R_Textures_DestroyFx( entry );
	if( name[0] == '#' && Q_strnicmp( name, "#HUD/", 5 ) && Q_stristr( name, ".spr" ) )
		R_Textures_CreateFx( entry, name, width, height, rgbaData );

	// Blood decals ({blood, {bigblood, {yblood, {bloodhand): wet paint
	if( FBitSet( flags, TF_DECAL ) && Q_stristr( baseName, "blood" ))
		R_Textures_CreatePaint( entry, width, height, rgbaData );

	if( rebuild )
		return texnum;

	// Map and model textures keep their pixels: their material is remade (by the same hash,
	// which OpenRemix swaps in wherever it is drawn) when a setting it depends on changes
	R_Textures_FreePixels( entry );
	if( studioTexture || ( nameLen > 4 && !Q_stricmp( name + nameLen - 4, ".mip" )))
	{
		entry->pixels = (byte *)Mem_Malloc( r_temppool, (size_t)width * height * 4 );
		entry->pixelsName = (char *)Mem_Malloc( r_temppool, nameLen + 1 );
		if( entry->pixels && entry->pixelsName )
		{
			memcpy( entry->pixels, rgbaData, (size_t)width * height * 4 );
			memcpy( entry->pixelsName, name, nameLen + 1 );
		}
		else
			R_Textures_FreePixels( entry );
	}

	// A toggled texture's other state, loaded before this one, made its emission without it
	// (R_Textures_CreateToggleMask): remade now that both are here
	{
		char sibling[256];
		const int other = R_Textures_ToggleSibling( name, sibling, sizeof( sibling )) ? R_Textures_FindWithPixels( sibling ) : 0;
		if( other > 0 && other != texnum && g_remixTextures[other].matHandle )
		{
			remix_texture_t *o = &g_remixTextures[other];
			s_rebuildTexnum = other;
			R_Textures_UploadRGBA( o->pixelsName, o->width, o->height, o->pixels, o->flags );
			s_rebuildTexnum = 0;
		}
	}

	// 3. Register with 2D UI system so HUD and menus can draw this texture
	R_UI_RegisterTexture( texnum, name, (int)width, (int)height, rgbaData, REMIXAPI_FORMAT_R8G8B8A8_UNORM );

	return texnum;
}

/*
 * R_Textures_CheckSettings - Remakes map and model materials (from their kept pixels) when auto
 * PBR or texture filtering changes, so the change shows at once instead of on the next map load
 */
void R_Textures_CheckSettings( void )
{
	qboolean changed = R_AutoPBR_SettingsChanged();
	if( rt_texture_nearest && FBitSet( rt_texture_nearest->flags, FCVAR_CHANGED ))
	{
		ClearBits( rt_texture_nearest->flags, FCVAR_CHANGED );
		changed = true;
	}
	if( !changed )
		return;

	int rebuilt = 0;
	for( int i = 1; i < MAX_REMIX_TEXTURES; i++ )
	{
		remix_texture_t *entry = &g_remixTextures[i];
		if( !entry->registered || !entry->pixels || !entry->pixelsName || !entry->matHandle )
			continue;
		s_rebuildTexnum = i;
		R_Textures_UploadRGBA( entry->pixelsName, entry->width, entry->height, entry->pixels, entry->flags );
		rebuilt++;
	}
	s_rebuildTexnum = 0;
	if( rebuilt )
		gEngfuncs.Con_Reportf( "ref_openremix: rebuilt %d materials for the new texture settings\n", rebuilt );
}

/*
 * R_Textures_ForceOpaque - Images without IMAGE_HAS_ALPHA are opaque. Paletted BMPs take
 * "alpha" from the palette's reserved byte (usually 0); the GL renderer uploads them as RGB,
 * so do the same or additive UI art (menu buttons) is invisible.
 */
static void R_Textures_ForceOpaque( rgbdata_t *pic, int originalFlags )
{
	if( FBitSet( originalFlags, IMAGE_HAS_ALPHA ) || !pic || !pic->buffer || pic->type != PF_RGBA_32 )
		return;

	size_t numPixels = (size_t)pic->width * pic->height;
	for( size_t i = 0; i < numPixels; i++ )
		pic->buffer[i * 4 + 3] = 255;
}

/*
 * GL_LoadTexture_Hook - Loads texture from disk or raw memory buffer via Engine FS
 */
int GL_LoadTexture_Hook( const char *name, const byte *buf, size_t size, int flags )
{
	if( !name || !*name )
		return 0;

	// Check if already loaded
	int existing = R_Textures_FindExact( name );
	if( existing > 0 && g_remixTextures[existing].matHandle )
		return existing;

	if( !gEngfuncs.FS_LoadImage )
		return 0;

	gEngfuncs.Image_SetForceFlags( 0 );
	rgbdata_t *pic = gEngfuncs.FS_LoadImage( name, buf, size );
	if( !pic )
		return 0;

	int originalFlags = pic->flags;
	if( pic->type != PF_RGBA_32 && gEngfuncs.Image_Process )
	{
		gEngfuncs.Image_Process( &pic, 0, 0, IMAGE_FORCE_RGBA, 0.0f );
	}

	if( !pic || !pic->buffer || pic->width <= 0 || pic->height <= 0 )
	{
		if( pic && gEngfuncs.FS_FreeImage ) gEngfuncs.FS_FreeImage( pic );
		return 0;
	}

	R_Textures_ForceOpaque( pic, originalFlags );

	s_uploadFog = pic->fogParams;
	int texnum = R_Textures_UploadRGBA( name, pic->width, pic->height, pic->buffer, flags );
	s_uploadFog = NULL;

	if( gEngfuncs.FS_FreeImage )
		gEngfuncs.FS_FreeImage( pic );

	return texnum;
}

/*
 * GL_LoadTextureFromBuffer_Hook - Loads texture from engine rgbdata_t (e.g. WAD miptex)
 */
int GL_LoadTextureFromBuffer_Hook( const char *name, rgbdata_t *pic, texFlags_t flags, qboolean update )
{
	(void)update;
	if( !pic || !pic->buffer || pic->width <= 0 || pic->height <= 0 )
		return 0;

	// Convert paletted or 24-bit to 32-bit RGBA if needed
	rgbdata_t *workingPic = pic;
	qboolean freedCopy = false;

	if( workingPic->type != PF_RGBA_32 && gEngfuncs.FS_CopyImage && gEngfuncs.Image_Process )
	{
		workingPic = gEngfuncs.FS_CopyImage( pic );
		if( workingPic )
		{
			gEngfuncs.Image_Process( &workingPic, 0, 0, IMAGE_FORCE_RGBA, 0.0f );
			R_Textures_ForceOpaque( workingPic, pic->flags );
			freedCopy = true;
		}
		else
		{
			workingPic = pic;
		}
	}

	s_uploadFog = pic->fogParams;
	int texnum = R_Textures_UploadRGBA( name, workingPic->width, workingPic->height, workingPic->buffer, flags );
	s_uploadFog = NULL;

	if( freedCopy && gEngfuncs.FS_FreeImage )
		gEngfuncs.FS_FreeImage( workingPic );

	if( !Q_strcmp( name, REF_PARTICLE_TEXTURE ) )
		tr.particleTexture = texnum;

	return texnum;
}

/*
 * GL_CreateTexture_Hook - Direct creation from raw buffer
 */
int GL_CreateTexture_Hook( const char *name, int width, int height, const void *buffer, texFlags_t flags )
{
	if( !buffer || width <= 0 || height <= 0 )
		return 0;

	int texnum = R_Textures_UploadRGBA( name, (uint32_t)width, (uint32_t)height, (const byte *)buffer, flags );
	if( !Q_strcmp( name, REF_PARTICLE_TEXTURE ) )
		tr.particleTexture = texnum;

	return texnum;
}

int GL_FindTexture_Hook( const char *name )
{
	return R_Textures_Find( name );
}

const char *GL_TextureName_Hook( unsigned int texnum )
{
	return R_Textures_GetName( texnum );
}

void GL_FreeTexture_Hook( unsigned int texnum )
{
	if( texnum > 0 && texnum < MAX_REMIX_TEXTURES )
	{
		remix_texture_t *entry = &g_remixTextures[texnum];
		if( entry->registered )
		{
			if( entry->matHandle && g_remix.DestroyMaterial )
			{
				g_remix.DestroyMaterial( entry->matHandle );
				entry->matHandle = NULL;
			}
			if( entry->texHandle && g_remix.DestroyTexture )
			{
				g_remix.DestroyTexture( entry->texHandle );
				entry->texHandle = NULL;
			}
			R_Textures_DestroyFx( entry );
			R_Textures_FreePixels( entry );
			entry->registered = false;
		}
	}
	R_UI_FreeTexture( (int)texnum );
}

void GL_UpdateTexture_Hook( int texnum, int cols, int rows, int width, int height, const byte *buffer, pixformat_t fmt )
{
	remixapi_Format rfmt = ( fmt == PF_BGRA_32 ) ? REMIXAPI_FORMAT_B8G8R8A8_UNORM : REMIXAPI_FORMAT_R8G8B8A8_UNORM;
	R_UI_UpdateTextureRegion( texnum, cols, rows, width, height, buffer, rfmt, width * 4 );
}

/*
 * Mod_StudioLoadTextures_Hook - Called by engine when studio model is loaded
 */
// Model being loaded by Mod_StudioLoadTextures_Hook, used to name its textures
static char s_studioModelName[128];

void Mod_StudioLoadTextures_Hook( model_t *mod, void *data )
{
	studiohdr_t *phdr = (studiohdr_t *)data;
	if( !phdr || phdr->textureindex <= 0 || phdr->numtextures <= 0 )
		return;

	// Same naming as the GL renderer: "#models/barney/BX_Chrome1.mdl"
	Q_strncpy( s_studioModelName, mod ? mod->name : "", sizeof( s_studioModelName ) );
	COM_StripExtension( s_studioModelName );

	mstudiotexture_t *ptexture = (mstudiotexture_t *)((byte *)phdr + phdr->textureindex);
	for( int i = 0; i < phdr->numtextures; i++ )
	{
		R_Textures_GetOrCreateForStudio( &ptexture[i], phdr );
	}

	s_studioModelName[0] = '\0';
}

/*
 * R_Textures_GetOrCreateForBSP - Retrieves or creates OpenRemix material for BSP surface bucket
 */
remixapi_MaterialHandle R_Textures_GetOrCreateForBSP( texture_t *tx, const model_t *mod )
{
	if( !tx )
		return s_defaultMaterial;

	// 1. Check if already loaded with valid material
	if( tx->gl_texturenum > 0 && tx->gl_texturenum < MAX_REMIX_TEXTURES )
	{
		if( g_remixTextures[tx->gl_texturenum].matHandle )
			return g_remixTextures[tx->gl_texturenum].matHandle;
	}

	// 2. Search by name or base name in registry
	int existing = R_Textures_Find( tx->name );
	if( existing > 0 && g_remixTextures[existing].matHandle )
	{
		tx->gl_texturenum = existing;
		return g_remixTextures[existing].matHandle;
	}

	// 3. Try searching with map name prefix e.g. #maps/<map>.bsp:<name>.mip
	const model_t *world = tr.worldmodel ? tr.worldmodel : mod;
	const char *mapName = ( world && world->name && world->name[0] != '*' ) ? world->name : ( ( mod && mod->name && mod->name[0] != '*' ) ? mod->name : NULL );
	if( mapName )
	{
		char mapTexName[128];
		Q_snprintf( mapTexName, sizeof( mapTexName ), "#%s:%s.mip", mapName, tx->name );
		existing = R_Textures_Find( mapTexName );
		if( existing > 0 && g_remixTextures[existing].matHandle )
		{
			tx->gl_texturenum = existing;
			return g_remixTextures[existing].matHandle;
		}

		if( gEngfuncs.FS_LoadImage )
		{
			rgbdata_t *pic = gEngfuncs.FS_LoadImage( mapTexName, NULL, 0 );
			if( pic )
			{
				if( pic->type != PF_RGBA_32 && gEngfuncs.Image_Process )
					gEngfuncs.Image_Process( &pic, 0, 0, IMAGE_FORCE_RGBA, 0.0f );

				if( pic && pic->buffer )
				{
					int texnum = R_Textures_UploadRGBA( mapTexName, pic->width, pic->height, pic->buffer, 0 );
					tx->gl_texturenum = texnum;
					gEngfuncs.FS_FreeImage( pic );
					if( texnum > 0 && g_remixTextures[texnum].matHandle )
						return g_remixTextures[texnum].matHandle;
				}
				else if( pic )
				{
					gEngfuncs.FS_FreeImage( pic );
				}
			}
		}
	}

	// 4. Try to load from disk / WAD via engine
	if( gEngfuncs.FS_LoadImage )
	{
		rgbdata_t *pic = gEngfuncs.FS_LoadImage( tx->name, NULL, 0 );
		if( pic )
		{
			if( pic->type != PF_RGBA_32 && gEngfuncs.Image_Process )
				gEngfuncs.Image_Process( &pic, 0, 0, IMAGE_FORCE_RGBA, 0.0f );

			if( pic && pic->buffer )
			{
				int texnum = R_Textures_UploadRGBA( tx->name, pic->width, pic->height, pic->buffer, 0 );
				tx->gl_texturenum = texnum;
				gEngfuncs.FS_FreeImage( pic );
				if( texnum > 0 && g_remixTextures[texnum].matHandle )
					return g_remixTextures[texnum].matHandle;
			}
			else if( pic )
			{
				gEngfuncs.FS_FreeImage( pic );
			}
		}
	}

	return s_defaultMaterial;
}

/*
 * R_Textures_GetOrCreateForStudio - Decodes 8-bit paletted studio texture and creates OpenRemix material
 */
remixapi_MaterialHandle R_Textures_GetOrCreateForStudio( mstudiotexture_t *ptexture, const studiohdr_t *phdr )
{
	if( !ptexture || !phdr )
		return s_defaultMaterial;

	// After loading, index holds our texture number. While loading (s_studioModelName set)
	// it is still the offset of the pixel data, which for small models is a valid-looking
	// texture number of something else entirely (HEV textures on headcrabs): never trust it then
	if( !s_studioModelName[0] && ptexture->index > 0 && ptexture->index < MAX_REMIX_TEXTURES )
	{
		if( g_remixTextures[ptexture->index].matHandle )
			return g_remixTextures[ptexture->index].matHandle;
	}

	char texName[192];
	if( s_studioModelName[0] )
	{
		char base[64];
		COM_FileBase( ptexture->name, base, sizeof( base ) );
		Q_snprintf( texName, sizeof( texName ), "#%s/%s.mdl", s_studioModelName, base );
	}
	else
	{
		Q_strncpy( texName, ptexture->name, sizeof( texName ) );
	}

	int existing = R_Textures_FindExact( texName );
	if( existing > 0 && g_remixTextures[existing].matHandle )
	{
		ptexture->index = existing;
		return g_remixTextures[existing].matHandle;
	}

	if( ptexture->width <= 0 || ptexture->height <= 0 )
		return s_defaultMaterial;

	// Decode 8-bit paletted pixels into RGBA32
	const byte *pixels = (const byte *)phdr + ptexture->index;
	const byte *palette = (const byte *)phdr + ptexture->index + ( ptexture->width * ptexture->height );

	uint32_t numPixels = (uint32_t)( ptexture->width * ptexture->height );
	byte *rgba = (byte *)Mem_Malloc( r_temppool, numPixels * 4 );
	if( !rgba )
		return s_defaultMaterial;

	const qboolean isMasked = ( ptexture->flags & STUDIO_NF_MASKED ) != 0;
	for( uint32_t i = 0; i < numPixels; i++ )
	{
		byte palIdx = pixels[i];
		rgba[i * 4 + 0] = palette[palIdx * 3 + 0];
		rgba[i * 4 + 1] = palette[palIdx * 3 + 1];
		rgba[i * 4 + 2] = palette[palIdx * 3 + 2];
		rgba[i * 4 + 3] = ( isMasked && palIdx == 255 ) ? 0 : 255;
	}

	int texnum = R_Textures_UploadRGBA( texName, (uint32_t)ptexture->width, (uint32_t)ptexture->height, rgba, ptexture->flags );
	Mem_Free( rgba );

	ptexture->index = texnum;

	if( texnum > 0 && g_remixTextures[texnum].matHandle )
		return g_remixTextures[texnum].matHandle;

	return s_defaultMaterial;
}
