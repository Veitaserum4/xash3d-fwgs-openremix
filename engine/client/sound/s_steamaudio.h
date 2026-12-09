/*
s_steamaudio.h - ray-traced audio through Steam Audio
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

#ifndef S_STEAMAUDIO_H
#define S_STEAMAUDIO_H

// Steam Audio ships for x64 Linux and Windows; it runs on SDL's threads
#if XASH_SDL >= 2 && (( XASH_LINUX && !XASH_ANDROID ) || XASH_WIN32 ) && XASH_AMD64
#define XASH_STEAMAUDIO 1
#endif

// how a channel is heard through Steam Audio
typedef enum
{
	S_RT_NONE = 0, // the GoldSrc mixer alone: menu, ambients, sounds without attenuation
	S_RT_SPATIAL,  // occlusion, transmission, HRTF and reflections from where it plays
	S_RT_SELF,     // the listener's own sounds: heard dry as before, and reflected by the room
} s_rt_mode_t;

// samples Steam Audio processes at once; the mixer renders its channels in blocks of this
#define S_RT_FRAME_SIZE 512

#if XASH_STEAMAUDIO

void S_RT_Init( void );
void S_RT_Shutdown( void );
qboolean S_RT_Active( void );
qboolean S_RT_ReplacesRoomFX( void );
s_rt_mode_t S_RT_ChannelMode( const channel_t *ch );
void S_RT_FreeChannel( const channel_t *ch );
void S_RT_Update( void );
void S_RT_BeginBlock( void );
void S_RT_ProcessChannel( const channel_t *ch, s_rt_mode_t mode, const portable_samplepair_t *buf, int num_samples );
void S_RT_EndBlock( portable_samplepair_t *dst, int num_samples );
void S_RT_Stats( int *sources, int *refl_ms, int *reverbs );

#else // !XASH_STEAMAUDIO

static inline void S_RT_Init( void ) { }
static inline void S_RT_Shutdown( void ) { }
static inline qboolean S_RT_Active( void ) { return false; }
static inline qboolean S_RT_ReplacesRoomFX( void ) { return false; }
static inline s_rt_mode_t S_RT_ChannelMode( const channel_t *ch ) { return S_RT_NONE; }
static inline void S_RT_FreeChannel( const channel_t *ch ) { }
static inline void S_RT_Update( void ) { }
static inline void S_RT_BeginBlock( void ) { }
static inline void S_RT_ProcessChannel( const channel_t *ch, s_rt_mode_t mode, const portable_samplepair_t *buf, int num_samples ) { }
static inline void S_RT_EndBlock( portable_samplepair_t *dst, int num_samples ) { }
static inline void S_RT_Stats( int *sources, int *refl_ms, int *reverbs ) { *sources = *refl_ms = *reverbs = 0; }

#endif // !XASH_STEAMAUDIO

#endif // S_STEAMAUDIO_H
