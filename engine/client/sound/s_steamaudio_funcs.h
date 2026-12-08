/* Generated from phonon.h (Steam Audio 4.8.1) by the list in s_steamaudio.c: the functions the engine
   loads from libphonon at runtime. X( return type, name, parameters ) */
#define STEAMAUDIO_FUNCS( X ) \
	X( IPLerror, iplContextCreate, ( IPLContextSettings* settings, IPLContext* context )) \
	X( void, iplContextRelease, ( IPLContext* context )) \
	X( IPLVector3, iplCalculateRelativeDirection, ( IPLContext context, IPLVector3 sourcePosition, IPLVector3 listenerPosition, IPLVector3 listenerAhead, IPLVector3 listenerUp )) \
	X( IPLerror, iplEmbreeDeviceCreate, ( IPLContext context, IPLEmbreeDeviceSettings* settings, IPLEmbreeDevice* device )) \
	X( void, iplEmbreeDeviceRelease, ( IPLEmbreeDevice* device )) \
	X( IPLerror, iplSceneCreate, ( IPLContext context, IPLSceneSettings* settings, IPLScene* scene )) \
	X( void, iplSceneRelease, ( IPLScene* scene )) \
	X( void, iplSceneCommit, ( IPLScene scene )) \
	X( IPLerror, iplStaticMeshCreate, ( IPLScene scene, IPLStaticMeshSettings* settings, IPLStaticMesh* staticMesh )) \
	X( void, iplStaticMeshRelease, ( IPLStaticMesh* staticMesh )) \
	X( void, iplStaticMeshAdd, ( IPLStaticMesh staticMesh, IPLScene scene )) \
	X( void, iplStaticMeshRemove, ( IPLStaticMesh staticMesh, IPLScene scene )) \
	X( IPLerror, iplInstancedMeshCreate, ( IPLScene scene, IPLInstancedMeshSettings* settings, IPLInstancedMesh* instancedMesh )) \
	X( void, iplInstancedMeshRelease, ( IPLInstancedMesh* instancedMesh )) \
	X( void, iplInstancedMeshAdd, ( IPLInstancedMesh instancedMesh, IPLScene scene )) \
	X( void, iplInstancedMeshRemove, ( IPLInstancedMesh instancedMesh, IPLScene scene )) \
	X( void, iplInstancedMeshUpdateTransform, ( IPLInstancedMesh instancedMesh, IPLScene scene, IPLMatrix4x4 transform )) \
	X( IPLerror, iplAudioBufferAllocate, ( IPLContext context, IPLint32 numChannels, IPLint32 numSamples, IPLAudioBuffer* audioBuffer )) \
	X( void, iplAudioBufferFree, ( IPLContext context, IPLAudioBuffer* audioBuffer )) \
	X( IPLerror, iplHRTFCreate, ( IPLContext context, IPLAudioSettings* audioSettings, IPLHRTFSettings* hrtfSettings, IPLHRTF* hrtf )) \
	X( void, iplHRTFRelease, ( IPLHRTF* hrtf )) \
	X( IPLerror, iplBinauralEffectCreate, ( IPLContext context, IPLAudioSettings* audioSettings, IPLBinauralEffectSettings* effectSettings, IPLBinauralEffect* effect )) \
	X( void, iplBinauralEffectRelease, ( IPLBinauralEffect* effect )) \
	X( void, iplBinauralEffectReset, ( IPLBinauralEffect effect )) \
	X( IPLAudioEffectState, iplBinauralEffectApply, ( IPLBinauralEffect effect, IPLBinauralEffectParams* params, IPLAudioBuffer* in, IPLAudioBuffer* out )) \
	X( IPLerror, iplAmbisonicsDecodeEffectCreate, ( IPLContext context, IPLAudioSettings* audioSettings, IPLAmbisonicsDecodeEffectSettings* effectSettings, IPLAmbisonicsDecodeEffect* effect )) \
	X( void, iplAmbisonicsDecodeEffectRelease, ( IPLAmbisonicsDecodeEffect* effect )) \
	X( void, iplAmbisonicsDecodeEffectReset, ( IPLAmbisonicsDecodeEffect effect )) \
	X( IPLAudioEffectState, iplAmbisonicsDecodeEffectApply, ( IPLAmbisonicsDecodeEffect effect, IPLAmbisonicsDecodeEffectParams* params, IPLAudioBuffer* in, IPLAudioBuffer* out )) \
	X( IPLerror, iplDirectEffectCreate, ( IPLContext context, IPLAudioSettings* audioSettings, IPLDirectEffectSettings* effectSettings, IPLDirectEffect* effect )) \
	X( void, iplDirectEffectRelease, ( IPLDirectEffect* effect )) \
	X( void, iplDirectEffectReset, ( IPLDirectEffect effect )) \
	X( IPLAudioEffectState, iplDirectEffectApply, ( IPLDirectEffect effect, IPLDirectEffectParams* params, IPLAudioBuffer* in, IPLAudioBuffer* out )) \
	X( IPLerror, iplReflectionEffectCreate, ( IPLContext context, IPLAudioSettings* audioSettings, IPLReflectionEffectSettings* effectSettings, IPLReflectionEffect* effect )) \
	X( void, iplReflectionEffectRelease, ( IPLReflectionEffect* effect )) \
	X( void, iplReflectionEffectReset, ( IPLReflectionEffect effect )) \
	X( IPLAudioEffectState, iplReflectionEffectApply, ( IPLReflectionEffect effect, IPLReflectionEffectParams* params, IPLAudioBuffer* in, IPLAudioBuffer* out, IPLReflectionMixer mixer )) \
	X( IPLerror, iplReflectionMixerCreate, ( IPLContext context, IPLAudioSettings* audioSettings, IPLReflectionEffectSettings* effectSettings, IPLReflectionMixer* mixer )) \
	X( void, iplReflectionMixerRelease, ( IPLReflectionMixer* mixer )) \
	X( void, iplReflectionMixerReset, ( IPLReflectionMixer mixer )) \
	X( IPLAudioEffectState, iplReflectionMixerApply, ( IPLReflectionMixer mixer, IPLReflectionEffectParams* params, IPLAudioBuffer* out )) \
	X( IPLerror, iplSimulatorCreate, ( IPLContext context, IPLSimulationSettings* settings, IPLSimulator* simulator )) \
	X( void, iplSimulatorRelease, ( IPLSimulator* simulator )) \
	X( void, iplSimulatorSetScene, ( IPLSimulator simulator, IPLScene scene )) \
	X( void, iplSimulatorSetSharedInputs, ( IPLSimulator simulator, IPLSimulationFlags flags, IPLSimulationSharedInputs* sharedInputs )) \
	X( void, iplSimulatorCommit, ( IPLSimulator simulator )) \
	X( void, iplSimulatorRunDirect, ( IPLSimulator simulator )) \
	X( void, iplSimulatorRunReflections, ( IPLSimulator simulator )) \
	X( IPLerror, iplSourceCreate, ( IPLSimulator simulator, IPLSourceSettings* settings, IPLSource* source )) \
	X( void, iplSourceRelease, ( IPLSource* source )) \
	X( void, iplSourceAdd, ( IPLSource source, IPLSimulator simulator )) \
	X( void, iplSourceRemove, ( IPLSource source, IPLSimulator simulator )) \
	X( void, iplSourceSetInputs, ( IPLSource source, IPLSimulationFlags flags, IPLSimulationInputs* inputs )) \
	X( void, iplSourceGetOutputs, ( IPLSource source, IPLSimulationFlags flags, IPLSimulationOutputs* outputs )) \

