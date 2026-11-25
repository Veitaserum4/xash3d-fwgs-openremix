/*
 * r_shafts.h - Light shafts as glowing air (remixapi_DrawVolumeShaftsEXT)
 */
#ifndef R_SHAFTS_H
#define R_SHAFTS_H

#include "r_local.h"

void     R_Shafts_Init( void );
void     R_Shafts_NewMap( void );
qboolean R_Shafts_Available( void );
// A fake light shaft brush drawn as a volume this frame instead of its sheets (false: draw it as before)
qboolean R_Shafts_Add( cl_entity_t *ent, unsigned int texnum, int amt );
// The frame's shafts to the runtime, once its entities are drawn
void     R_Shafts_Submit( void );

#endif // R_SHAFTS_H
