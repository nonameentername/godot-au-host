#include <AudioToolbox/AudioToolbox.h>
#include <CoreFoundation/CoreFoundation.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace {

constexpr int kMaxVoices = 16;
constexpr double kTwoPi = 6.28318530717958647692;
constexpr AudioUnitParameterID kParamGain = 0;

struct Voice {
    bool active = false;
    int note = 0;
    float velocity = 0.0f;
    double phase = 0.0;
    double phase_inc = 0.0;
};

struct SimpleAuPlugin {
    AudioComponentPlugInInterface interface;
    AudioComponentInstance instance = nullptr;
    AudioStreamBasicDescription output_format{};
    UInt32 max_frames_per_slice = 4096;
    float gain = 0.25f;
    SInt32 current_preset = 0;
    Voice voices[kMaxVoices]{};
};

const AUPreset kFactoryPresets[] = {
    {0, CFSTR("Init")},
    {1, CFSTR("Loud")},
};

double note_to_freq(int note) {
    return 440.0 * std::pow(2.0, (static_cast<double>(note) - 69.0) / 12.0);
}

OSStatus simple_initialize(void *self) {
    auto *plug = static_cast<SimpleAuPlugin *>(self);
    if (!plug) {
        return kAudio_ParamError;
    }
    for (auto &v : plug->voices) {
        v = Voice{};
    }
    return noErr;
}

OSStatus simple_uninitialize(void *) {
    return noErr;
}

OSStatus simple_reset(void *self, AudioUnitScope, AudioUnitElement) {
    auto *plug = static_cast<SimpleAuPlugin *>(self);
    if (!plug) {
        return kAudio_ParamError;
    }
    for (auto &v : plug->voices) {
        v = Voice{};
    }
    return noErr;
}

OSStatus simple_get_property_info(void *, AudioUnitPropertyID prop, AudioUnitScope scope, AudioUnitElement elem,
                                  UInt32 *out_data_size, Boolean *out_writable) {
    auto set_info = [&](UInt32 sz, Boolean w) {
        if (out_data_size) {
            *out_data_size = sz;
        }
        if (out_writable) {
            *out_writable = w;
        }
    };

    switch (prop) {
    case kAudioUnitProperty_ElementCount:
        set_info(sizeof(UInt32), false);
        return noErr;
    case kAudioUnitProperty_StreamFormat:
        if (scope == kAudioUnitScope_Output && elem == 0) {
            set_info(sizeof(AudioStreamBasicDescription), true);
            return noErr;
        }
        return kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_SampleRate:
        set_info(sizeof(Float64), true);
        return noErr;
    case kAudioUnitProperty_MaximumFramesPerSlice:
        set_info(sizeof(UInt32), true);
        return noErr;
    case kAudioUnitProperty_ParameterList:
        if (scope == kAudioUnitScope_Global) {
            set_info(sizeof(AudioUnitParameterID), false);
            return noErr;
        }
        return kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_ParameterInfo:
        if (scope == kAudioUnitScope_Global && elem == kParamGain) {
            set_info(sizeof(AudioUnitParameterInfo), false);
            return noErr;
        }
        return kAudioUnitErr_InvalidParameter;
    case kAudioUnitProperty_FactoryPresets:
        if (scope == kAudioUnitScope_Global) {
            set_info(sizeof(CFArrayRef), false);
            return noErr;
        }
        return kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_PresentPreset:
        if (scope == kAudioUnitScope_Global) {
            set_info(sizeof(AUPreset), true);
            return noErr;
        }
        return kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_ClassInfo:
        if (scope == kAudioUnitScope_Global) {
            set_info(sizeof(CFPropertyListRef), true);
            return noErr;
        }
        return kAudioUnitErr_InvalidScope;
    default:
        return kAudioUnitErr_InvalidProperty;
    }
}

OSStatus simple_get_property(void *self, AudioUnitPropertyID prop, AudioUnitScope scope, AudioUnitElement elem,
                             void *out_data, UInt32 *io_data_size) {
    auto *plug = static_cast<SimpleAuPlugin *>(self);
    if (!plug || !out_data || !io_data_size) {
        return kAudio_ParamError;
    }

    switch (prop) {
    case kAudioUnitProperty_ElementCount: {
        if (*io_data_size < sizeof(UInt32)) {
            return kAudioUnitErr_InvalidPropertyValue;
        }
        UInt32 count = 0;
        if (scope == kAudioUnitScope_Input) {
            count = 0;
        } else if (scope == kAudioUnitScope_Output || scope == kAudioUnitScope_Global) {
            count = 1;
        }
        *static_cast<UInt32 *>(out_data) = count;
        *io_data_size = sizeof(UInt32);
        return noErr;
    }
    case kAudioUnitProperty_StreamFormat: {
        if (scope != kAudioUnitScope_Output || elem != 0) {
            return kAudioUnitErr_InvalidScope;
        }
        if (*io_data_size < sizeof(AudioStreamBasicDescription)) {
            return kAudioUnitErr_InvalidPropertyValue;
        }
        std::memcpy(out_data, &plug->output_format, sizeof(AudioStreamBasicDescription));
        *io_data_size = sizeof(AudioStreamBasicDescription);
        return noErr;
    }
    case kAudioUnitProperty_SampleRate: {
        if (*io_data_size < sizeof(Float64)) {
            return kAudioUnitErr_InvalidPropertyValue;
        }
        *static_cast<Float64 *>(out_data) = plug->output_format.mSampleRate;
        *io_data_size = sizeof(Float64);
        return noErr;
    }
    case kAudioUnitProperty_MaximumFramesPerSlice: {
        if (*io_data_size < sizeof(UInt32)) {
            return kAudioUnitErr_InvalidPropertyValue;
        }
        *static_cast<UInt32 *>(out_data) = plug->max_frames_per_slice;
        *io_data_size = sizeof(UInt32);
        return noErr;
    }
    case kAudioUnitProperty_ParameterList: {
        if (scope != kAudioUnitScope_Global) {
            return kAudioUnitErr_InvalidScope;
        }
        if (*io_data_size < sizeof(AudioUnitParameterID)) {
            return kAudioUnitErr_InvalidPropertyValue;
        }
        *static_cast<AudioUnitParameterID *>(out_data) = kParamGain;
        *io_data_size = sizeof(AudioUnitParameterID);
        return noErr;
    }
    case kAudioUnitProperty_ParameterInfo: {
        if (scope != kAudioUnitScope_Global || elem != kParamGain) {
            return kAudioUnitErr_InvalidParameter;
        }
        if (*io_data_size < sizeof(AudioUnitParameterInfo)) {
            return kAudioUnitErr_InvalidPropertyValue;
        }
        AudioUnitParameterInfo info{};
        std::strncpy(info.name, "Gain", sizeof(info.name) - 1);
        info.cfNameString = CFSTR("Gain");
        info.unit = kAudioUnitParameterUnit_LinearGain;
        info.minValue = 0.0f;
        info.maxValue = 1.0f;
        info.defaultValue = 0.25f;
        info.flags = kAudioUnitParameterFlag_IsWritable | kAudioUnitParameterFlag_IsReadable |
                     kAudioUnitParameterFlag_HasCFNameString;
        std::memcpy(out_data, &info, sizeof(info));
        *io_data_size = sizeof(info);
        return noErr;
    }
    case kAudioUnitProperty_FactoryPresets: {
        if (scope != kAudioUnitScope_Global) {
            return kAudioUnitErr_InvalidScope;
        }
        if (*io_data_size < sizeof(CFArrayRef)) {
            return kAudioUnitErr_InvalidPropertyValue;
        }
        const void *values[2] = {&kFactoryPresets[0], &kFactoryPresets[1]};
        CFArrayRef arr = CFArrayCreate(kCFAllocatorDefault, values, 2, nullptr);
        *static_cast<CFArrayRef *>(out_data) = arr;
        *io_data_size = sizeof(CFArrayRef);
        return noErr;
    }
    case kAudioUnitProperty_PresentPreset: {
        if (scope != kAudioUnitScope_Global) {
            return kAudioUnitErr_InvalidScope;
        }
        if (*io_data_size < sizeof(AUPreset)) {
            return kAudioUnitErr_InvalidPropertyValue;
        }
        const SInt32 idx = (plug->current_preset == 1) ? 1 : 0;
        std::memcpy(out_data, &kFactoryPresets[idx], sizeof(AUPreset));
        *io_data_size = sizeof(AUPreset);
        return noErr;
    }
    case kAudioUnitProperty_ClassInfo: {
        if (scope != kAudioUnitScope_Global) {
            return kAudioUnitErr_InvalidScope;
        }
        if (*io_data_size < sizeof(CFPropertyListRef)) {
            return kAudioUnitErr_InvalidPropertyValue;
        }
        CFMutableDictionaryRef dict = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks,
                                                                &kCFTypeDictionaryValueCallBacks);
        if (!dict) {
            return kAudio_ParamError;
        }
        const float g = plug->gain;
        CFNumberRef gain_num = CFNumberCreate(kCFAllocatorDefault, kCFNumberFloat32Type, &g);
        if (gain_num) {
            CFDictionarySetValue(dict, CFSTR("gain"), gain_num);
            CFRelease(gain_num);
        }
        const SInt32 ver = 0;
        CFNumberRef ver_num = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &ver);
        if (ver_num) {
            CFDictionarySetValue(dict, CFSTR(kAUPresetVersionKey), ver_num);
            CFRelease(ver_num);
        }
        *static_cast<CFPropertyListRef *>(out_data) = dict;
        *io_data_size = sizeof(CFPropertyListRef);
        return noErr;
    }
    default:
        return kAudioUnitErr_InvalidProperty;
    }
}

OSStatus simple_set_property(void *self, AudioUnitPropertyID prop, AudioUnitScope scope, AudioUnitElement elem,
                             const void *in_data, UInt32 in_data_size) {
    auto *plug = static_cast<SimpleAuPlugin *>(self);
    if (!plug || !in_data) {
        return kAudio_ParamError;
    }

    switch (prop) {
    case kAudioUnitProperty_StreamFormat: {
        if (scope != kAudioUnitScope_Output || elem != 0 || in_data_size < sizeof(AudioStreamBasicDescription)) {
            return kAudioUnitErr_InvalidPropertyValue;
        }
        const auto *asbd = static_cast<const AudioStreamBasicDescription *>(in_data);
        if (asbd->mFormatID != kAudioFormatLinearPCM || asbd->mChannelsPerFrame != 2) {
            return kAudioUnitErr_FormatNotSupported;
        }
        plug->output_format = *asbd;
        if (plug->output_format.mSampleRate <= 0.0) {
            plug->output_format.mSampleRate = 48000.0;
        }
        return noErr;
    }
    case kAudioUnitProperty_SampleRate: {
        if (in_data_size < sizeof(Float64)) {
            return kAudioUnitErr_InvalidPropertyValue;
        }
        const Float64 sr = *static_cast<const Float64 *>(in_data);
        if (sr > 0.0) {
            plug->output_format.mSampleRate = sr;
        }
        return noErr;
    }
    case kAudioUnitProperty_MaximumFramesPerSlice: {
        if (in_data_size < sizeof(UInt32)) {
            return kAudioUnitErr_InvalidPropertyValue;
        }
        plug->max_frames_per_slice = *static_cast<const UInt32 *>(in_data);
        return noErr;
    }
    case kAudioUnitProperty_PresentPreset: {
        if (scope != kAudioUnitScope_Global || in_data_size < sizeof(AUPreset)) {
            return kAudioUnitErr_InvalidPropertyValue;
        }
        const auto *preset = static_cast<const AUPreset *>(in_data);
        if (preset->presetNumber == 0) {
            plug->current_preset = 0;
            plug->gain = 0.25f;
            return noErr;
        }
        if (preset->presetNumber == 1) {
            plug->current_preset = 1;
            plug->gain = 0.8f;
            return noErr;
        }
        return kAudioUnitErr_InvalidPropertyValue;
    }
    case kAudioUnitProperty_ClassInfo: {
        if (scope != kAudioUnitScope_Global || in_data_size < sizeof(CFPropertyListRef)) {
            return kAudioUnitErr_InvalidPropertyValue;
        }
        CFPropertyListRef plist = *static_cast<const CFPropertyListRef *>(in_data);
        if (!plist || CFGetTypeID(plist) != CFDictionaryGetTypeID()) {
            return kAudioUnitErr_InvalidPropertyValue;
        }
        CFDictionaryRef dict = static_cast<CFDictionaryRef>(plist);
        CFNumberRef gain_num = static_cast<CFNumberRef>(CFDictionaryGetValue(dict, CFSTR("gain")));
        if (gain_num && CFGetTypeID(gain_num) == CFNumberGetTypeID()) {
            float g = plug->gain;
            if (CFNumberGetValue(gain_num, kCFNumberFloat32Type, &g)) {
                plug->gain = std::clamp(g, 0.0f, 1.0f);
            }
        }
        return noErr;
    }
    default:
        return kAudioUnitErr_InvalidProperty;
    }
}

OSStatus simple_get_parameter(void *self, AudioUnitParameterID id, AudioUnitScope scope, AudioUnitElement,
                              AudioUnitParameterValue *out_value) {
    auto *plug = static_cast<SimpleAuPlugin *>(self);
    if (!plug || !out_value) {
        return kAudio_ParamError;
    }
    if (scope != kAudioUnitScope_Global || id != kParamGain) {
        return kAudioUnitErr_InvalidParameter;
    }
    *out_value = plug->gain;
    return noErr;
}

OSStatus simple_set_parameter(void *self, AudioUnitParameterID id, AudioUnitScope scope, AudioUnitElement,
                              AudioUnitParameterValue value, UInt32) {
    auto *plug = static_cast<SimpleAuPlugin *>(self);
    if (!plug) {
        return kAudio_ParamError;
    }
    if (scope != kAudioUnitScope_Global || id != kParamGain) {
        return kAudioUnitErr_InvalidParameter;
    }
    plug->gain = std::clamp(value, 0.0f, 1.0f);
    return noErr;
}

OSStatus simple_midi_event(void *self, UInt32 status, UInt32 data1, UInt32 data2, UInt32) {
    auto *plug = static_cast<SimpleAuPlugin *>(self);
    if (!plug) {
        return kAudio_ParamError;
    }

    const uint8_t msg = static_cast<uint8_t>(status & 0xF0u);
    const int note = static_cast<int>(data1 & 0x7Fu);
    const int vel = static_cast<int>(data2 & 0x7Fu);

    if (msg == 0x90u && vel > 0) {
        int slot = -1;
        for (int i = 0; i < kMaxVoices; ++i) {
            if (!plug->voices[i].active || plug->voices[i].note == note) {
                slot = i;
                break;
            }
        }
        if (slot < 0) {
            slot = 0;
        }
        Voice &v = plug->voices[slot];
        v.active = true;
        v.note = note;
        v.velocity = static_cast<float>(vel) / 127.0f;
        v.phase = 0.0;
        const double sr = plug->output_format.mSampleRate > 0.0 ? plug->output_format.mSampleRate : 48000.0;
        v.phase_inc = kTwoPi * note_to_freq(note) / sr;
    } else if (msg == 0x80u || (msg == 0x90u && vel == 0)) {
        for (auto &v : plug->voices) {
            if (v.active && v.note == note) {
                v.active = false;
            }
        }
    } else if (msg == 0xB0u && (note == 120 || note == 123)) {
        for (auto &v : plug->voices) {
            v.active = false;
        }
    }
    return noErr;
}

OSStatus simple_render(void *self, AudioUnitRenderActionFlags *, const AudioTimeStamp *, UInt32 output_bus,
                       UInt32 num_frames, AudioBufferList *io_data) {
    auto *plug = static_cast<SimpleAuPlugin *>(self);
    if (!plug || !io_data || output_bus != 0) {
        return kAudio_ParamError;
    }

    for (UInt32 ch = 0; ch < io_data->mNumberBuffers; ++ch) {
        auto *buf = static_cast<float *>(io_data->mBuffers[ch].mData);
        if (buf) {
            std::memset(buf, 0, num_frames * sizeof(float));
        }
        io_data->mBuffers[ch].mDataByteSize = num_frames * static_cast<UInt32>(sizeof(float));
    }

    float *left = (io_data->mNumberBuffers >= 1) ? static_cast<float *>(io_data->mBuffers[0].mData) : nullptr;
    float *right = (io_data->mNumberBuffers >= 2) ? static_cast<float *>(io_data->mBuffers[1].mData) : nullptr;

    for (UInt32 f = 0; f < num_frames; ++f) {
        float sum = 0.0f;
        for (auto &v : plug->voices) {
            if (!v.active) {
                continue;
            }
            sum += static_cast<float>(std::sin(v.phase)) * v.velocity * plug->gain;
            v.phase += v.phase_inc;
            if (v.phase >= kTwoPi) {
                v.phase -= kTwoPi;
            }
        }
        if (left) {
            left[f] = sum;
        }
        if (right) {
            right[f] = sum;
        }
    }
    return noErr;
}

OSStatus simple_open(void *self, AudioComponentInstance instance) {
    auto *plug = static_cast<SimpleAuPlugin *>(self);
    if (!plug) {
        return kAudio_ParamError;
    }
    plug->instance = instance;
    return noErr;
}

OSStatus simple_close(void *self) {
    delete static_cast<SimpleAuPlugin *>(self);
    return noErr;
}

AudioComponentMethod simple_lookup(SInt16 selector) {
    switch (selector) {
    case kAudioUnitInitializeSelect:
        return reinterpret_cast<AudioComponentMethod>(simple_initialize);
    case kAudioUnitUninitializeSelect:
        return reinterpret_cast<AudioComponentMethod>(simple_uninitialize);
    case kAudioUnitResetSelect:
        return reinterpret_cast<AudioComponentMethod>(simple_reset);
    case kAudioUnitGetPropertyInfoSelect:
        return reinterpret_cast<AudioComponentMethod>(simple_get_property_info);
    case kAudioUnitGetPropertySelect:
        return reinterpret_cast<AudioComponentMethod>(simple_get_property);
    case kAudioUnitSetPropertySelect:
        return reinterpret_cast<AudioComponentMethod>(simple_set_property);
    case kAudioUnitGetParameterSelect:
        return reinterpret_cast<AudioComponentMethod>(simple_get_parameter);
    case kAudioUnitSetParameterSelect:
        return reinterpret_cast<AudioComponentMethod>(simple_set_parameter);
    case kAudioUnitRenderSelect:
        return reinterpret_cast<AudioComponentMethod>(simple_render);
    case kMusicDeviceMIDIEventSelect:
        return reinterpret_cast<AudioComponentMethod>(simple_midi_event);
    default:
        return nullptr;
    }
}

} // namespace

extern "C" __attribute__((visibility("default"))) AudioComponentPlugInInterface *SimpleAuSynthFactory(
    const AudioComponentDescription *) {
    auto *plug = new SimpleAuPlugin();
    plug->interface.Open = simple_open;
    plug->interface.Close = simple_close;
    plug->interface.Lookup = simple_lookup;
    plug->interface.reserved = nullptr;

    plug->output_format.mSampleRate = 48000.0;
    plug->output_format.mFormatID = kAudioFormatLinearPCM;
    plug->output_format.mFormatFlags = kAudioFormatFlagsNativeFloatPacked | kAudioFormatFlagIsNonInterleaved;
    plug->output_format.mBytesPerPacket = sizeof(float);
    plug->output_format.mFramesPerPacket = 1;
    plug->output_format.mBytesPerFrame = sizeof(float);
    plug->output_format.mChannelsPerFrame = 2;
    plug->output_format.mBitsPerChannel = 32;

    return &plug->interface;
}
