/*
 * r_bake.h - The map's static scene for renderers that bake it (Forward+)
 */
#ifndef R_BAKE_H
#define R_BAKE_H

#include "r_local.h"

void R_Bake_Init( void );
void R_Bake_Loading( void );
void R_Bake_Publish( const model_t *worldmodel );
void R_Bake_Frame( void );

#endif // R_BAKE_H
