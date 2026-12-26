// SPDX-License-Identifier: BSD-2-Clause-Patent
#import <AudioToolbox/AudioToolbox.h>
#include <math.h>

static const AudioObjectPropertyAddress outputAddress =
    {kAudioHardwarePropertyDefaultOutputDevice,kAudioObjectPropertyScopeGlobal,kAudioObjectPropertyElementMain};
typedef struct {
    AudioDeviceID device;
    AudioObjectPropertyAddress gain;
    Float32 level;
    UInt32 muted;
    bool hasMute;
} Output;
static const AudioObjectPropertyAddress muteAddress =
    {kAudioDevicePropertyMute,kAudioDevicePropertyScopeOutput,kAudioObjectPropertyElementMain};

static bool readValue(AudioDeviceID device,const AudioObjectPropertyAddress *a,void *result,UInt32 size) {
    UInt32 length=size;
    return AudioObjectGetPropertyData(device,a,0,NULL,&length,result)==noErr && length==size;
}
static bool writable(AudioDeviceID d,const AudioObjectPropertyAddress *a) {
    Boolean write=false;
    return AudioObjectHasProperty(d,a) && !AudioObjectIsPropertySettable(d,a,&write) && write;
}
static bool readOutput(Output *out){
    *out=(Output){0};
    if (!readValue(kAudioObjectSystemObject,&outputAddress,&out->device,sizeof(out->device)) || !out->device) return false;
    out->gain=(AudioObjectPropertyAddress){kAudioHardwareServiceDeviceProperty_VirtualMainVolume,
        kAudioDevicePropertyScopeOutput,kAudioObjectPropertyElementMain};
    if (!writable(out->device,&out->gain)) out->gain.mSelector=kAudioDevicePropertyVolumeScalar;
    if (!writable(out->device,&out->gain) ||
        !readValue(out->device,&out->gain,&out->level,sizeof(out->level)) ||
        !isfinite(out->level) || out->level<0 || out->level>1) return false;
    out->hasMute=AudioObjectHasProperty(out->device,&muteAddress);
    if (out->hasMute && (!readValue(out->device,&muteAddress,&out->muted,sizeof(out->muted)) ||
        (out->muted && !writable(out->device,&muteAddress)))) return false;
    return true;
}
static bool adjustOutput(Output *out,int direction,AudioDeviceID expected) {
    if (!readOutput(out) || direction==0 || (expected && expected!=out->device)) return false;
    Float32 desired=nextLevel(out->level,direction);
    if (out->level!=desired && AudioObjectSetPropertyData(out->device,&out->gain,0,NULL,sizeof(desired),&desired)) return false;
    if (out->muted && desired>0) {
        UInt32 audible=0;
        if (AudioObjectSetPropertyData(out->device,&muteAddress,0,NULL,sizeof(audible),&audible)) return false;
        out->muted=0;
    }
    return readValue(out->device,&out->gain,&out->level,sizeof(out->level));
}
