#include "au_host.h"

#include <CoreGraphics/CoreGraphics.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <dlfcn.h>
#include <fstream>
#include <objc/message.h>
#include <objc/runtime.h>
#include <set>
#include <sys/stat.h>

namespace au_backend {

namespace {

char *dup_cstr(const std::string &s) {
    char *copy = static_cast<char *>(std::malloc(s.size() + 1));
    if (copy) {
        std::memcpy(copy, s.c_str(), s.size() + 1);
    }
    return copy;
}

std::string cfstring_to_std(CFStringRef cf) {
    if (!cf) {
        return {};
    }
    const char *cstr = CFStringGetCStringPtr(cf, kCFStringEncodingUTF8);
    if (cstr) {
        return std::string(cstr);
    }
    const CFIndex length = CFStringGetLength(cf);
    const CFIndex max_size = CFStringGetMaximumSizeForEncoding(length, kCFStringEncodingUTF8) + 1;
    std::string out(static_cast<size_t>(max_size), '\0');
    if (CFStringGetCString(cf, out.data(), max_size, kCFStringEncodingUTF8)) {
        out.resize(std::strlen(out.c_str()));
        return out;
    }
    return {};
}

bool is_unreserved_uri_char(unsigned char c) {
    return std::isalnum(c) != 0 || c == '-' || c == '_' || c == '.' || c == '~';
}

std::string encode_ostype(OSType code) {
    const unsigned char bytes[4] = {
        static_cast<unsigned char>((code >> 24) & 0xFFu),
        static_cast<unsigned char>((code >> 16) & 0xFFu),
        static_cast<unsigned char>((code >> 8) & 0xFFu),
        static_cast<unsigned char>(code & 0xFFu),
    };
    std::string out;
    out.reserve(12);
    char hex[4];
    for (unsigned char b : bytes) {
        if (is_unreserved_uri_char(b)) {
            out.push_back(static_cast<char>(b));
        } else {
            std::snprintf(hex, sizeof(hex), "%%%02X", static_cast<unsigned int>(b));
            out.append(hex);
        }
    }
    return out;
}

int hex_nibble(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
    }
    return -1;
}

bool decode_ostype(const std::string &segment, OSType &out_code) {
    std::string raw;
    raw.reserve(4);
    for (size_t i = 0; i < segment.size(); ++i) {
        if (segment[i] == '%') {
            if (i + 2 >= segment.size()) {
                return false;
            }
            const int hi = hex_nibble(segment[i + 1]);
            const int lo = hex_nibble(segment[i + 2]);
            if (hi < 0 || lo < 0) {
                return false;
            }
            raw.push_back(static_cast<char>((hi << 4) | lo));
            i += 2;
        } else {
            raw.push_back(segment[i]);
        }
    }
    if (raw.size() != 4) {
        return false;
    }
    out_code = (static_cast<uint32_t>(static_cast<unsigned char>(raw[0])) << 24) |
               (static_cast<uint32_t>(static_cast<unsigned char>(raw[1])) << 16) |
               (static_cast<uint32_t>(static_cast<unsigned char>(raw[2])) << 8) |
               static_cast<uint32_t>(static_cast<unsigned char>(raw[3]));
    return true;
}

std::string ostype_to_printable(OSType code) {
    char buf[5];
    for (int i = 0; i < 4; ++i) {
        const unsigned char c = static_cast<unsigned char>((code >> (24 - i * 8)) & 0xFFu);
        buf[i] = (c >= 32 && c <= 126) ? static_cast<char>(c) : '?';
    }
    buf[4] = '\0';
    return std::string(buf);
}

std::string sanitize_symbol(const std::string &name, AudioUnitParameterID id) {
    std::string out;
    out.reserve(name.size());
    bool prev_underscore = false;
    for (unsigned char c : name) {
        if (std::isalnum(c) != 0) {
            out.push_back(static_cast<char>(std::tolower(c)));
            prev_underscore = false;
        } else if (!out.empty() && !prev_underscore) {
            out.push_back('_');
            prev_underscore = true;
        }
    }
    while (!out.empty() && out.back() == '_') {
        out.pop_back();
    }
    if (out.empty()) {
        out = "param_" + std::to_string(id);
    }
    return out;
}

std::string unit_enum_to_string(AudioUnitParameterUnit unit) {
    switch (unit) {
    case kAudioUnitParameterUnit_Percent:
        return "%";
    case kAudioUnitParameterUnit_Seconds:
        return "s";
    case kAudioUnitParameterUnit_SampleFrames:
        return "frames";
    case kAudioUnitParameterUnit_Phase:
    case kAudioUnitParameterUnit_Degrees:
        return "deg";
    case kAudioUnitParameterUnit_Rate:
        return "rate";
    case kAudioUnitParameterUnit_Hertz:
        return "Hz";
    case kAudioUnitParameterUnit_Cents:
    case kAudioUnitParameterUnit_AbsoluteCents:
        return "ct";
    case kAudioUnitParameterUnit_RelativeSemiTones:
        return "st";
    case kAudioUnitParameterUnit_Decibels:
        return "dB";
    case kAudioUnitParameterUnit_Meters:
        return "m";
    case kAudioUnitParameterUnit_Octaves:
        return "oct";
    case kAudioUnitParameterUnit_BPM:
        return "BPM";
    case kAudioUnitParameterUnit_Beats:
        return "beats";
    case kAudioUnitParameterUnit_Milliseconds:
        return "ms";
    case kAudioUnitParameterUnit_Ratio:
        return "ratio";
    default:
        return {};
    }
}

bool ends_with_component(const std::string &name) {
    const std::string suffix = ".component";
    return name.size() > suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool is_directory(const std::string &path) {
    struct stat st {};
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool read_file_bytes(const std::string &path, std::vector<uint8_t> &out) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f.is_open()) {
        return false;
    }
    const std::streamsize sz = f.tellg();
    if (sz <= 0) {
        return false;
    }
    f.seekg(0, std::ios::beg);
    out.resize(static_cast<size_t>(sz));
    return f.read(reinterpret_cast<char *>(out.data()), sz).good();
}

std::mutex g_registered_mutex;
std::set<std::string> g_registered_component_keys;
std::vector<void *> g_loaded_dlhandles;

std::string effective_custom_search_path(const std::string &search_path) {
    if (!search_path.empty()) {
        return search_path;
    }
    if (const char *env_path = std::getenv("AU_PATH"); env_path && env_path[0] != '\0') {
        return env_path;
    }
    return {};
}

void register_component_bundle(const std::string &bundle_path, std::set<std::string> *out_uris) {
    const std::string plist_path = bundle_path + "/Contents/Info.plist";
    std::vector<uint8_t> plist_bytes;
    if (!read_file_bytes(plist_path, plist_bytes)) {
        return;
    }

    CFDataRef data = CFDataCreate(kCFAllocatorDefault, plist_bytes.data(), static_cast<CFIndex>(plist_bytes.size()));
    if (!data) {
        return;
    }

    CFPropertyListRef plist =
        CFPropertyListCreateWithData(kCFAllocatorDefault, data, kCFPropertyListImmutable, nullptr, nullptr);
    CFRelease(data);
    if (!plist || CFGetTypeID(plist) != CFDictionaryGetTypeID()) {
        if (plist) {
            CFRelease(plist);
        }
        return;
    }

    CFDictionaryRef dict = static_cast<CFDictionaryRef>(plist);
    CFStringRef cf_exec = static_cast<CFStringRef>(CFDictionaryGetValue(dict, CFSTR("CFBundleExecutable")));
    CFArrayRef cf_components = static_cast<CFArrayRef>(CFDictionaryGetValue(dict, CFSTR("AudioComponents")));

    if (!cf_exec || CFGetTypeID(cf_exec) != CFStringGetTypeID() || !cf_components ||
        CFGetTypeID(cf_components) != CFArrayGetTypeID()) {
        CFRelease(plist);
        return;
    }

    const std::string exec_name = cfstring_to_std(cf_exec);
    if (exec_name.empty()) {
        CFRelease(plist);
        return;
    }
    const std::string binary_path = bundle_path + "/Contents/MacOS/" + exec_name;

    void *dl_handle = nullptr;
    const CFIndex count = CFArrayGetCount(cf_components);
    for (CFIndex i = 0; i < count; ++i) {
        CFDictionaryRef entry = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(cf_components, i));
        if (!entry || CFGetTypeID(entry) != CFDictionaryGetTypeID()) {
            continue;
        }

        CFStringRef cf_type = static_cast<CFStringRef>(CFDictionaryGetValue(entry, CFSTR("type")));
        CFStringRef cf_subtype = static_cast<CFStringRef>(CFDictionaryGetValue(entry, CFSTR("subtype")));
        CFStringRef cf_mfr = static_cast<CFStringRef>(CFDictionaryGetValue(entry, CFSTR("manufacturer")));
        CFStringRef cf_name = static_cast<CFStringRef>(CFDictionaryGetValue(entry, CFSTR("name")));
        CFStringRef cf_factory = static_cast<CFStringRef>(CFDictionaryGetValue(entry, CFSTR("factoryFunction")));
        CFNumberRef cf_version = static_cast<CFNumberRef>(CFDictionaryGetValue(entry, CFSTR("version")));

        if (!cf_type || !cf_subtype || !cf_mfr || !cf_name || !cf_factory ||
            CFGetTypeID(cf_type) != CFStringGetTypeID() || CFGetTypeID(cf_subtype) != CFStringGetTypeID() ||
            CFGetTypeID(cf_mfr) != CFStringGetTypeID() || CFGetTypeID(cf_name) != CFStringGetTypeID() ||
            CFGetTypeID(cf_factory) != CFStringGetTypeID()) {
            continue;
        }

        AudioComponentDescription desc{};
        if (!decode_ostype(cfstring_to_std(cf_type), desc.componentType) ||
            !decode_ostype(cfstring_to_std(cf_subtype), desc.componentSubType) ||
            !decode_ostype(cfstring_to_std(cf_mfr), desc.componentManufacturer)) {
            continue;
        }

        const std::string uri = format_au_uri(desc);
        const std::string reg_key = binary_path + "|" + uri;
        {
            std::lock_guard<std::mutex> lock(g_registered_mutex);
            if (g_registered_component_keys.count(reg_key) > 0) {
                if (out_uris) {
                    out_uris->insert(uri);
                }
                continue;
            }
        }

        if (!dl_handle) {
            dl_handle = dlopen(binary_path.c_str(), RTLD_LAZY | RTLD_LOCAL);
            if (!dl_handle) {
                continue;
            }
        }

        const std::string factory_name = cfstring_to_std(cf_factory);
        void *sym = dlsym(dl_handle, factory_name.c_str());
        if (!sym) {
            continue;
        }

        UInt32 version = 0x00010000u;
        if (cf_version && CFGetTypeID(cf_version) == CFNumberGetTypeID()) {
            SInt64 v64 = 0;
            if (CFNumberGetValue(cf_version, kCFNumberSInt64Type, &v64) && v64 >= 0) {
                version = static_cast<UInt32>(v64);
            }
        }

        auto factory_fn = reinterpret_cast<AudioComponentFactoryFunction>(sym);
        AudioComponent registered = AudioComponentRegister(&desc, cf_name, version, factory_fn);
        if (registered) {
            std::lock_guard<std::mutex> lock(g_registered_mutex);
            g_registered_component_keys.insert(reg_key);
            g_loaded_dlhandles.push_back(dl_handle);
            dl_handle = nullptr; // Ownership transferred to process-lifetime list
            if (out_uris) {
                out_uris->insert(uri);
            }
        }
    }

    if (dl_handle) {
        dlclose(dl_handle);
    }
    CFRelease(plist);
}

void scan_directory_for_components(const std::string &dir_path, std::set<std::string> *out_uris) {
    if (ends_with_component(dir_path) && is_directory(dir_path)) {
        register_component_bundle(dir_path, out_uris);
        return;
    }

    DIR *dir = opendir(dir_path.c_str());
    if (!dir) {
        return;
    }
    while (struct dirent *entry = readdir(dir)) {
        const std::string name = entry->d_name;
        if (name == "." || name == "..") {
            continue;
        }
        const std::string full = dir_path + "/" + name;
        if (is_directory(full)) {
            if (ends_with_component(name)) {
                register_component_bundle(full, out_uris);
            } else {
                scan_directory_for_components(full, out_uris);
            }
        }
    }
    closedir(dir);
}

std::set<std::string> collect_custom_component_uris(const std::string &custom_path) {
    std::set<std::string> uris;
    if (custom_path.empty()) {
        return uris;
    }
    size_t start = 0;
    while (start <= custom_path.size()) {
        const size_t sep = custom_path.find(':', start);
        const std::string part =
            (sep == std::string::npos) ? custom_path.substr(start) : custom_path.substr(start, sep - start);
        if (!part.empty()) {
            scan_directory_for_components(part, &uris);
        }
        if (sep == std::string::npos) {
            break;
        }
        start = sep + 1;
    }
    return uris;
}

bool is_midi_capable_type(OSType type) {
    return type == kAudioUnitType_MusicDevice || type == kAudioUnitType_MusicEffect ||
           type == kAudioUnitType_MIDIProcessor;
}

} // namespace

std::string format_au_uri(const AudioComponentDescription &desc) {
    return "au://" + encode_ostype(desc.componentType) + "/" + encode_ostype(desc.componentSubType) + "/" +
           encode_ostype(desc.componentManufacturer);
}

bool parse_au_uri(const std::string &uri, AudioComponentDescription &out_desc) {
    static const std::string prefix = "au://";
    if (uri.size() <= prefix.size() || uri.compare(0, prefix.size(), prefix) != 0) {
        return false;
    }

    const size_t s1 = uri.find('/', prefix.size());
    if (s1 == std::string::npos) {
        return false;
    }
    const size_t s2 = uri.find('/', s1 + 1);
    if (s2 == std::string::npos || uri.find('/', s2 + 1) != std::string::npos) {
        return false;
    }

    const std::string type_str = uri.substr(prefix.size(), s1 - prefix.size());
    const std::string subtype_str = uri.substr(s1 + 1, s2 - (s1 + 1));
    const std::string mfr_str = uri.substr(s2 + 1);

    std::memset(&out_desc, 0, sizeof(out_desc));
    return decode_ostype(type_str, out_desc.componentType) && decode_ostype(subtype_str, out_desc.componentSubType) &&
           decode_ostype(mfr_str, out_desc.componentManufacturer);
}

void register_components_in_search_path(const std::string &search_path) {
    const std::string custom_path = effective_custom_search_path(search_path);
    if (!custom_path.empty()) {
        collect_custom_component_uris(custom_path);
    }
}

std::vector<DiscoveredPlugin> scan_plugins(const std::string &search_path, bool include_names) {
    const std::string custom_path = effective_custom_search_path(search_path);
    const bool isolated = !custom_path.empty();
    const std::set<std::string> allowed_uris =
        isolated ? collect_custom_component_uris(custom_path) : std::set<std::string>{};
    if (isolated && allowed_uris.empty()) {
        return {};
    }

    const OSType types[] = {
        kAudioUnitType_MusicDevice, kAudioUnitType_Effect,        kAudioUnitType_MusicEffect,
        kAudioUnitType_Generator,   kAudioUnitType_MIDIProcessor,
    };

    std::vector<DiscoveredPlugin> results;
    std::set<std::string> seen;

    for (OSType type : types) {
        AudioComponentDescription query{};
        query.componentType = type;

        AudioComponent comp = nullptr;
        while ((comp = AudioComponentFindNext(comp, &query)) != nullptr) {
            AudioComponentDescription full{};
            if (AudioComponentGetDescription(comp, &full) != noErr) {
                continue;
            }
            const std::string uri = format_au_uri(full);
            if (isolated && allowed_uris.count(uri) == 0) {
                continue;
            }
            if (!seen.insert(uri).second) {
                continue;
            }

            DiscoveredPlugin info;
            info.uri = uri;
            if (include_names) {
                CFStringRef cf_name = nullptr;
                if (AudioComponentCopyName(comp, &cf_name) == noErr && cf_name) {
                    info.name = cfstring_to_std(cf_name);
                    CFRelease(cf_name);
                }
            }
            results.push_back(std::move(info));
        }
    }

    std::sort(results.begin(), results.end(), [](const DiscoveredPlugin &a, const DiscoveredPlugin &b) {
        if (a.name != b.name) {
            return a.name < b.name;
        }
        return a.uri < b.uri;
    });
    return results;
}

std::string resolve_plugin_name(const std::string &search_path, const std::string &uri) {
    AudioComponentDescription desc{};
    if (!parse_au_uri(uri, desc)) {
        return {};
    }

    const std::string custom_path = effective_custom_search_path(search_path);
    if (!custom_path.empty()) {
        const std::set<std::string> allowed_uris = collect_custom_component_uris(custom_path);
        if (allowed_uris.count(format_au_uri(desc)) == 0) {
            return {};
        }
    }

    AudioComponent comp = AudioComponentFindNext(nullptr, &desc);
    if (!comp) {
        return {};
    }

    CFStringRef cf_name = nullptr;
    if (AudioComponentCopyName(comp, &cf_name) == noErr && cf_name) {
        const std::string name = cfstring_to_std(cf_name);
        CFRelease(cf_name);
        return name;
    }
    return {};
}

// --- AuInstance ---

AuInstance::AuInstance(double p_sample_rate, int32_t p_block_size, std::string p_search_path)
    : sample_rate(p_sample_rate > 0.0 ? p_sample_rate : 48000.0), block_size(p_block_size > 0 ? p_block_size : 512),
      search_path(std::move(p_search_path)) {
}

AuInstance::~AuInstance() {
    unload_plugin();
}

void AuInstance::unload_plugin() {
    close_ui();
    deactivate();
    if (audio_unit) {
        if (render_callback_installed) {
            AURenderCallbackStruct cb{};
            AudioUnitSetProperty(audio_unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb,
                                 sizeof(cb));
            render_callback_installed = false;
        }
        AudioComponentInstanceDispose(audio_unit);
        audio_unit = nullptr;
    }
    component = nullptr;
    prepared = false;
    input_buffers.clear();
    output_buffers.clear();
    output_abl_storage.clear();
    input_params.clear();
    output_params.clear();
    presets.clear();
}

bool AuInstance::load_plugin(const std::string &uri) {
    unload_plugin();

    if (!parse_au_uri(uri, desc)) {
        std::fprintf(stderr, "AU: invalid URI '%s'\n", uri.c_str());
        return false;
    }

    const std::string custom_path = effective_custom_search_path(search_path);
    if (!custom_path.empty()) {
        const std::set<std::string> allowed_uris = collect_custom_component_uris(custom_path);
        if (allowed_uris.count(format_au_uri(desc)) == 0) {
            std::fprintf(stderr, "AU: component '%s' not found in configured search path\n", uri.c_str());
            return false;
        }
    }

    component = AudioComponentFindNext(nullptr, &desc);
    if (!component) {
        std::fprintf(stderr, "AU: component not found for '%s'\n", uri.c_str());
        return false;
    }

    const OSStatus status = AudioComponentInstanceNew(component, &audio_unit);
    if (status != noErr || !audio_unit) {
        std::fprintf(stderr, "AU: AudioComponentInstanceNew failed for '%s' (OSStatus=%d)\n", uri.c_str(),
                     static_cast<int>(status));
        audio_unit = nullptr;
        component = nullptr;
        return false;
    }

    plugin_uri = uri;
    CFStringRef cf_name = nullptr;
    if (AudioComponentCopyName(component, &cf_name) == noErr && cf_name) {
        plugin_name = cfstring_to_std(cf_name);
        CFRelease(cf_name);
    } else {
        plugin_name = uri;
    }

    query_buses();
    query_parameters();
    query_presets();
    return true;
}

void AuInstance::query_buses() {
    input_channel_count = 0;
    output_channel_count = 0;
    input_midi_count = is_midi_capable_type(desc.componentType) ? 1 : 0;
    output_midi_count = 0;

    UInt32 in_bus_count = 0;
    UInt32 size = sizeof(in_bus_count);
    if (AudioUnitGetProperty(audio_unit, kAudioUnitProperty_ElementCount, kAudioUnitScope_Input, 0, &in_bus_count,
                             &size) == noErr &&
        in_bus_count > 0) {
        AudioStreamBasicDescription asbd{};
        UInt32 asbd_size = sizeof(asbd);
        if (AudioUnitGetProperty(audio_unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &asbd,
                                 &asbd_size) == noErr &&
            asbd.mChannelsPerFrame > 0) {
            input_channel_count = static_cast<int32_t>(asbd.mChannelsPerFrame);
        }
    }

    UInt32 out_bus_count = 0;
    size = sizeof(out_bus_count);
    if (AudioUnitGetProperty(audio_unit, kAudioUnitProperty_ElementCount, kAudioUnitScope_Output, 0, &out_bus_count,
                             &size) == noErr &&
        out_bus_count > 0) {
        AudioStreamBasicDescription asbd{};
        UInt32 asbd_size = sizeof(asbd);
        if (AudioUnitGetProperty(audio_unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &asbd,
                                 &asbd_size) == noErr &&
            asbd.mChannelsPerFrame > 0) {
            output_channel_count = static_cast<int32_t>(asbd.mChannelsPerFrame);
        }
    }

    // Instruments and generators should not advertise audio inputs unless they explicitly support sidechain/input.
    if (desc.componentType == kAudioUnitType_MusicDevice || desc.componentType == kAudioUnitType_Generator) {
        input_channel_count = 0;
    }
    if (output_channel_count == 0 && desc.componentType != kAudioUnitType_MIDIProcessor) {
        output_channel_count = 2;
    }
}

void AuInstance::query_parameters() {
    input_params.clear();
    output_params.clear();

    UInt32 data_size = 0;
    Boolean writable = false;
    if (AudioUnitGetPropertyInfo(audio_unit, kAudioUnitProperty_ParameterList, kAudioUnitScope_Global, 0, &data_size,
                                 &writable) != noErr ||
        data_size == 0) {
        return;
    }

    const size_t param_count = data_size / sizeof(AudioUnitParameterID);
    std::vector<AudioUnitParameterID> param_ids(param_count);
    if (AudioUnitGetProperty(audio_unit, kAudioUnitProperty_ParameterList, kAudioUnitScope_Global, 0, param_ids.data(),
                             &data_size) != noErr) {
        return;
    }

    std::set<std::string> used_symbols;
    for (AudioUnitParameterID pid : param_ids) {
        AudioUnitParameterInfo info{};
        UInt32 info_size = sizeof(info);
        if (AudioUnitGetProperty(audio_unit, kAudioUnitProperty_ParameterInfo, kAudioUnitScope_Global, pid, &info,
                                 &info_size) != noErr) {
            continue;
        }

        AuParam param;
        param.id = pid;
        param.scope = kAudioUnitScope_Global;
        param.element = 0;

        if ((info.flags & kAudioUnitParameterFlag_HasCFNameString) != 0 && info.cfNameString != nullptr) {
            param.name = cfstring_to_std(info.cfNameString);
            if ((info.flags & kAudioUnitParameterFlag_CFNameRelease) != 0) {
                CFRelease(info.cfNameString);
            }
        } else {
            param.name = std::string(info.name, strnlen(info.name, sizeof(info.name)));
        }
        if (param.name.empty()) {
            param.name = "Param " + std::to_string(pid);
        }

        std::string sym = sanitize_symbol(param.name, pid);
        if (!used_symbols.insert(sym).second) {
            sym += "_" + std::to_string(pid);
            used_symbols.insert(sym);
        }
        param.symbol = sym;

        if (info.unit == kAudioUnitParameterUnit_CustomUnit && info.unitName != nullptr) {
            param.unit = cfstring_to_std(info.unitName);
            CFRelease(info.unitName);
        } else {
            param.unit = unit_enum_to_string(info.unit);
        }

        if ((info.flags & kAudioUnitParameterFlag_HasClump) != 0 && info.clumpID != kAudioUnitClumpID_System) {
            AudioUnitParameterNameInfo clump_info{};
            clump_info.inID = info.clumpID;
            clump_info.inDesiredLength = kAudioUnitParameterName_Full;
            UInt32 clump_size = sizeof(clump_info);
            if (AudioUnitGetProperty(audio_unit, kAudioUnitProperty_ParameterClumpName, kAudioUnitScope_Global, 0,
                                     &clump_info, &clump_size) == noErr &&
                clump_info.outName != nullptr) {
                param.module = cfstring_to_std(clump_info.outName);
                CFRelease(clump_info.outName);
            }
        }

        param.min_value = info.minValue;
        param.max_value = info.maxValue;
        param.default_value = info.defaultValue;
        param.current_value = info.defaultValue;

        AudioUnitParameterValue cur_val = info.defaultValue;
        if (AudioUnitGetParameter(audio_unit, pid, kAudioUnitScope_Global, 0, &cur_val) == noErr) {
            param.current_value = cur_val;
        }

        uint32_t host_flags = AUDIO_PLUGIN_HOST_PARAM_FLAG_NONE;
        const bool is_writable = (info.flags & kAudioUnitParameterFlag_IsWritable) != 0;
        const bool is_meter_ro = (info.flags & kAudioUnitParameterFlag_MeterReadOnly) != 0;

        if (is_writable && !is_meter_ro) {
            host_flags |= AUDIO_PLUGIN_HOST_PARAM_FLAG_AUTOMATABLE;
        } else {
            host_flags |= AUDIO_PLUGIN_HOST_PARAM_FLAG_READ_ONLY;
        }

        if ((info.flags & kAudioUnitParameterFlag_DisplayMask) == kAudioUnitParameterFlag_DisplayLogarithmic) {
            host_flags |= AUDIO_PLUGIN_HOST_PARAM_FLAG_LOGARITHMIC;
        }
        if ((info.flags & kAudioUnitParameterFlag_ExpertMode) != 0) {
            host_flags |= AUDIO_PLUGIN_HOST_PARAM_FLAG_HIDDEN;
        }

        if (info.unit == kAudioUnitParameterUnit_Boolean) {
            host_flags |= AUDIO_PLUGIN_HOST_PARAM_FLAG_TOGGLE | AUDIO_PLUGIN_HOST_PARAM_FLAG_STEPPED;
            param.step_count = 1;
        } else if (info.unit == kAudioUnitParameterUnit_Indexed) {
            host_flags |= AUDIO_PLUGIN_HOST_PARAM_FLAG_STEPPED;
            const int32_t span = static_cast<int32_t>(std::lround(param.max_value - param.min_value));
            param.step_count = span > 0 ? span : 1;

            CFArrayRef value_strings = nullptr;
            UInt32 vs_size = sizeof(value_strings);
            if (AudioUnitGetProperty(audio_unit, kAudioUnitProperty_ParameterValueStrings, kAudioUnitScope_Global, pid,
                                     &value_strings, &vs_size) == noErr &&
                value_strings != nullptr) {
                const CFIndex count = CFArrayGetCount(value_strings);
                for (CFIndex i = 0; i < count; ++i) {
                    CFStringRef label = static_cast<CFStringRef>(CFArrayGetValueAtIndex(value_strings, i));
                    if (label && CFGetTypeID(label) == CFStringGetTypeID()) {
                        AuParamChoice choice;
                        choice.label = cfstring_to_std(label);
                        choice.value = param.min_value + static_cast<float>(i);
                        param.choices.push_back(std::move(choice));
                    }
                }
                CFRelease(value_strings);
                if (!param.choices.empty()) {
                    host_flags |= AUDIO_PLUGIN_HOST_PARAM_FLAG_ENUMERATION;
                }
            }
        }

        param.flags = host_flags;

        if ((host_flags & AUDIO_PLUGIN_HOST_PARAM_FLAG_READ_ONLY) != 0) {
            output_params.push_back(std::move(param));
        } else {
            input_params.push_back(std::move(param));
        }
    }
}

void AuInstance::query_presets() {
    presets.clear();

    CFArrayRef preset_array = nullptr;
    UInt32 size = sizeof(preset_array);
    if (AudioUnitGetProperty(audio_unit, kAudioUnitProperty_FactoryPresets, kAudioUnitScope_Global, 0, &preset_array,
                             &size) != noErr ||
        preset_array == nullptr) {
        return;
    }

    const CFIndex count = CFArrayGetCount(preset_array);
    for (CFIndex i = 0; i < count; ++i) {
        const auto *au_preset = static_cast<const AUPreset *>(CFArrayGetValueAtIndex(preset_array, i));
        if (!au_preset) {
            continue;
        }
        AuPresetEntry entry;
        entry.number = au_preset->presetNumber;
        entry.name = au_preset->presetName ? cfstring_to_std(au_preset->presetName)
                                           : ("Preset " + std::to_string(au_preset->presetNumber));
        presets.push_back(std::move(entry));
    }

    CFRelease(preset_array);
}

OSStatus AuInstance::input_render_callback(void *in_ref_con, AudioUnitRenderActionFlags *, const AudioTimeStamp *,
                                           UInt32, UInt32 in_number_frames, AudioBufferList *io_data) {
    auto *self = static_cast<AuInstance *>(in_ref_con);
    if (!self || !io_data) {
        return kAudio_ParamError;
    }

    const size_t copy_frames = std::min<size_t>(in_number_frames, static_cast<size_t>(self->max_frames));
    for (UInt32 i = 0; i < io_data->mNumberBuffers; ++i) {
        auto *dst = static_cast<float *>(io_data->mBuffers[i].mData);
        if (!dst) {
            continue;
        }
        io_data->mBuffers[i].mDataByteSize = in_number_frames * static_cast<UInt32>(sizeof(float));
        if (i < self->input_buffers.size() && copy_frames > 0) {
            std::memcpy(dst, self->input_buffers[i].data(), copy_frames * sizeof(float));
            if (copy_frames < in_number_frames) {
                std::memset(dst + copy_frames, 0, (in_number_frames - copy_frames) * sizeof(float));
            }
        } else {
            std::memset(dst, 0, in_number_frames * sizeof(float));
        }
    }
    return noErr;
}

bool AuInstance::prepare(int32_t p_max_frames) {
    if (!audio_unit) {
        return false;
    }
    if (initialized) {
        deactivate();
    }

    max_frames = std::max(p_max_frames, block_size);
    if (max_frames <= 0) {
        max_frames = 512;
    }

    UInt32 max_frames_u32 = static_cast<UInt32>(max_frames);
    AudioUnitSetProperty(audio_unit, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0,
                         &max_frames_u32, sizeof(max_frames_u32));

    auto make_asbd = [this](int32_t channels) {
        AudioStreamBasicDescription asbd{};
        asbd.mSampleRate = sample_rate;
        asbd.mFormatID = kAudioFormatLinearPCM;
        asbd.mFormatFlags = kAudioFormatFlagsNativeFloatPacked | kAudioFormatFlagIsNonInterleaved;
        asbd.mBytesPerPacket = sizeof(float);
        asbd.mFramesPerPacket = 1;
        asbd.mBytesPerFrame = sizeof(float);
        asbd.mChannelsPerFrame = static_cast<UInt32>(channels);
        asbd.mBitsPerChannel = 32;
        return asbd;
    };

    if (input_channel_count > 0) {
        AudioStreamBasicDescription in_asbd = make_asbd(input_channel_count);
        const OSStatus st = AudioUnitSetProperty(audio_unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0,
                                                 &in_asbd, sizeof(in_asbd));
        if (st != noErr) {
            // Some AUs only accept mono or their native channel count; query back what they have.
            UInt32 sz = sizeof(in_asbd);
            if (AudioUnitGetProperty(audio_unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &in_asbd,
                                     &sz) == noErr &&
                in_asbd.mChannelsPerFrame > 0) {
                input_channel_count = static_cast<int32_t>(in_asbd.mChannelsPerFrame);
                AudioStreamBasicDescription retry = make_asbd(input_channel_count);
                AudioUnitSetProperty(audio_unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &retry,
                                     sizeof(retry));
            }
        }
    }

    if (output_channel_count > 0) {
        AudioStreamBasicDescription out_asbd = make_asbd(output_channel_count);
        const OSStatus st = AudioUnitSetProperty(audio_unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0,
                                                 &out_asbd, sizeof(out_asbd));
        if (st != noErr) {
            UInt32 sz = sizeof(out_asbd);
            if (AudioUnitGetProperty(audio_unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &out_asbd,
                                     &sz) == noErr &&
                out_asbd.mChannelsPerFrame > 0) {
                output_channel_count = static_cast<int32_t>(out_asbd.mChannelsPerFrame);
                AudioStreamBasicDescription retry = make_asbd(output_channel_count);
                const OSStatus st2 = AudioUnitSetProperty(audio_unit, kAudioUnitProperty_StreamFormat,
                                                          kAudioUnitScope_Output, 0, &retry, sizeof(retry));
                if (st2 != noErr) {
                    std::fprintf(stderr, "AU: failed to set output StreamFormat (OSStatus=%d)\n",
                                 static_cast<int>(st2));
                    return false;
                }
            }
        }
    }

    input_buffers.assign(static_cast<size_t>(input_channel_count),
                         std::vector<float>(static_cast<size_t>(max_frames), 0.0f));
    output_buffers.assign(static_cast<size_t>(output_channel_count),
                          std::vector<float>(static_cast<size_t>(max_frames), 0.0f));

    if (output_channel_count > 0) {
        const size_t abl_bytes =
            offsetof(AudioBufferList, mBuffers) + static_cast<size_t>(output_channel_count) * sizeof(AudioBuffer);
        output_abl_storage.assign(abl_bytes, 0);
    } else {
        output_abl_storage.clear();
    }

    if (input_channel_count > 0) {
        AURenderCallbackStruct cb{};
        cb.inputProc = AuInstance::input_render_callback;
        cb.inputProcRefCon = this;
        const OSStatus st = AudioUnitSetProperty(audio_unit, kAudioUnitProperty_SetRenderCallback,
                                                 kAudioUnitScope_Input, 0, &cb, sizeof(cb));
        if (st != noErr) {
            std::fprintf(stderr, "AU: failed to set input render callback (OSStatus=%d)\n", static_cast<int>(st));
            return false;
        }
        render_callback_installed = true;
    }

    prepared = true;
    return true;
}

bool AuInstance::activate() {
    if (!audio_unit || !prepared) {
        return false;
    }
    if (initialized) {
        return true;
    }

    const OSStatus st = AudioUnitInitialize(audio_unit);
    if (st != noErr) {
        std::fprintf(stderr, "AU: AudioUnitInitialize failed for '%s' (OSStatus=%d)\n", plugin_uri.c_str(),
                     static_cast<int>(st));
        return false;
    }

    AudioUnitReset(audio_unit, kAudioUnitScope_Global, 0);
    sample_time = 0.0;
    initialized = true;
    return true;
}

void AuInstance::deactivate() {
    if (audio_unit && initialized) {
        AudioUnitUninitialize(audio_unit);
        initialized = false;
    }
}

int32_t AuInstance::perform(int32_t frames) {
    if (!audio_unit || !initialized || frames <= 0) {
        return 0;
    }

    const int32_t nframes = std::min(frames, max_frames);

    // Flush queued parameter changes.
    std::vector<std::pair<int32_t, float>> param_changes;
    {
        std::lock_guard<std::mutex> lock(param_mutex);
        param_changes.swap(pending_param_changes);
    }
    for (const auto &kv : param_changes) {
        const int32_t idx = kv.first;
        if (idx >= 0 && static_cast<size_t>(idx) < input_params.size()) {
            const AuParam &p = input_params[static_cast<size_t>(idx)];
            AudioUnitSetParameter(audio_unit, p.id, p.scope, p.element, kv.second, 0);
        }
    }

    // Flush queued MIDI input events.
    if (input_midi_count > 0) {
        std::deque<AudioPluginHostMidiEvent> events;
        {
            std::lock_guard<std::mutex> lock(midi_mutex);
            events.swap(midi_in_queue);
        }
        for (const auto &ev : events) {
            if (ev.size <= 0) {
                continue;
            }
            const UInt32 status = ev.data[0];
            const UInt32 data1 = ev.size >= 2 ? ev.data[1] : 0u;
            const UInt32 data2 = ev.size >= 3 ? ev.data[2] : 0u;
            const UInt32 offset = (ev.frame >= 0 && ev.frame < nframes) ? static_cast<UInt32>(ev.frame) : 0u;
            MusicDeviceMIDIEvent(audio_unit, status, data1, data2, offset);
        }
    }

    if (output_channel_count > 0 && !output_abl_storage.empty()) {
        auto *abl = reinterpret_cast<AudioBufferList *>(output_abl_storage.data());
        abl->mNumberBuffers = static_cast<UInt32>(output_channel_count);
        for (int32_t ch = 0; ch < output_channel_count; ++ch) {
            auto &buf = output_buffers[static_cast<size_t>(ch)];
            std::memset(buf.data(), 0, static_cast<size_t>(nframes) * sizeof(float));
            abl->mBuffers[ch].mNumberChannels = 1;
            abl->mBuffers[ch].mDataByteSize = static_cast<UInt32>(nframes) * static_cast<UInt32>(sizeof(float));
            abl->mBuffers[ch].mData = buf.data();
        }

        AudioUnitRenderActionFlags flags = 0;
        AudioTimeStamp ts{};
        ts.mFlags = kAudioTimeStampSampleTimeValid;
        ts.mSampleTime = sample_time;

        const OSStatus st = AudioUnitRender(audio_unit, &flags, &ts, 0, static_cast<UInt32>(nframes), abl);
        if (st != noErr) {
            return 0;
        }

        for (int32_t ch = 0; ch < output_channel_count; ++ch) {
            void *rendered = abl->mBuffers[ch].mData;
            float *dst = output_buffers[static_cast<size_t>(ch)].data();
            if (rendered && rendered != dst) {
                std::memcpy(dst, rendered, static_cast<size_t>(nframes) * sizeof(float));
            }
        }
    }

    sample_time += static_cast<double>(nframes);

    if (!output_params.empty()) {
        std::lock_guard<std::mutex> lock(param_mutex);
        for (auto &p : output_params) {
            AudioUnitParameterValue val = p.current_value;
            if (AudioUnitGetParameter(audio_unit, p.id, p.scope, p.element, &val) == noErr) {
                p.current_value = val;
            }
        }
    }

    return nframes;
}

int32_t AuInstance::get_input_channel_count() const {
    return input_channel_count;
}

int32_t AuInstance::get_output_channel_count() const {
    return output_channel_count;
}

float *AuInstance::get_input_channel_buffer(int32_t channel) {
    if (channel < 0 || static_cast<size_t>(channel) >= input_buffers.size()) {
        return nullptr;
    }
    return input_buffers[static_cast<size_t>(channel)].data();
}

float *AuInstance::get_output_channel_buffer(int32_t channel) {
    if (channel < 0 || static_cast<size_t>(channel) >= output_buffers.size()) {
        return nullptr;
    }
    return output_buffers[static_cast<size_t>(channel)].data();
}

int32_t AuInstance::get_input_midi_count() const {
    return input_midi_count;
}

int32_t AuInstance::get_output_midi_count() const {
    return output_midi_count;
}

void AuInstance::write_midi_in(int32_t bus, const AudioPluginHostMidiEvent &event) {
    if (bus != 0 || input_midi_count <= 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(midi_mutex);
    midi_in_queue.push_back(event);
}

bool AuInstance::read_midi_out(int32_t bus, AudioPluginHostMidiEvent &out_event) {
    if (bus != 0 || output_midi_count <= 0) {
        return false;
    }
    std::lock_guard<std::mutex> lock(midi_mutex);
    if (midi_out_queue.empty()) {
        return false;
    }
    out_event = midi_out_queue.front();
    midi_out_queue.pop_front();
    return true;
}

int32_t AuInstance::get_input_parameter_count() const {
    return static_cast<int32_t>(input_params.size());
}

int32_t AuInstance::get_output_parameter_count() const {
    return static_cast<int32_t>(output_params.size());
}

void AuInstance::fill_param_info(int32_t index, const AuParam &p, AudioPluginHostParamInfo *out_info) const {
    std::memset(out_info, 0, sizeof(*out_info));
    out_info->index = index;
    out_info->id = p.id;
    out_info->symbol = dup_cstr(p.symbol);
    out_info->name = dup_cstr(p.name);
    out_info->module = dup_cstr(p.module);
    out_info->unit = dup_cstr(p.unit);
    out_info->min_value = p.min_value;
    out_info->max_value = p.max_value;
    out_info->default_value = p.default_value;
    out_info->step_count = p.step_count;
    out_info->flags = p.flags;

    if (!p.choices.empty()) {
        out_info->choice_count = p.choices.size();
        out_info->choices = static_cast<AudioPluginHostParamChoice *>(
            std::calloc(p.choices.size(), sizeof(AudioPluginHostParamChoice)));
        if (out_info->choices) {
            for (size_t i = 0; i < p.choices.size(); ++i) {
                out_info->choices[i].label = dup_cstr(p.choices[i].label);
                out_info->choices[i].value = p.choices[i].value;
            }
        } else {
            out_info->choice_count = 0;
        }
    }
}

bool AuInstance::get_input_parameter_info(int32_t index, AudioPluginHostParamInfo *out_info) const {
    if (!out_info || index < 0 || static_cast<size_t>(index) >= input_params.size()) {
        return false;
    }
    fill_param_info(index, input_params[static_cast<size_t>(index)], out_info);
    return true;
}

bool AuInstance::get_output_parameter_info(int32_t index, AudioPluginHostParamInfo *out_info) const {
    if (!out_info || index < 0 || static_cast<size_t>(index) >= output_params.size()) {
        return false;
    }
    fill_param_info(index, output_params[static_cast<size_t>(index)], out_info);
    return true;
}

void AuInstance::free_parameter_info(AudioPluginHostParamInfo *info) {
    if (!info) {
        return;
    }
    std::free(const_cast<char *>(info->symbol));
    std::free(const_cast<char *>(info->name));
    std::free(const_cast<char *>(info->module));
    std::free(const_cast<char *>(info->unit));
    if (info->choices) {
        for (size_t i = 0; i < info->choice_count; ++i) {
            std::free(const_cast<char *>(info->choices[i].label));
        }
        std::free(info->choices);
    }
    std::memset(info, 0, sizeof(*info));
}

float AuInstance::get_input_parameter_value(int32_t index) const {
    std::lock_guard<std::mutex> lock(param_mutex);
    if (index < 0 || static_cast<size_t>(index) >= input_params.size()) {
        return 0.0f;
    }
    return input_params[static_cast<size_t>(index)].current_value;
}

void AuInstance::set_input_parameter_value(int32_t index, float value) {
    std::lock_guard<std::mutex> lock(param_mutex);
    if (index < 0 || static_cast<size_t>(index) >= input_params.size()) {
        return;
    }
    AuParam &p = input_params[static_cast<size_t>(index)];
    const float clamped = std::clamp(value, p.min_value, p.max_value);
    p.current_value = clamped;
    pending_param_changes.emplace_back(index, clamped);
}

float AuInstance::get_output_parameter_value(int32_t index) const {
    std::lock_guard<std::mutex> lock(param_mutex);
    if (index < 0 || static_cast<size_t>(index) >= output_params.size()) {
        return 0.0f;
    }
    return output_params[static_cast<size_t>(index)].current_value;
}

void AuInstance::set_output_parameter_value(int32_t index, float value) {
    std::lock_guard<std::mutex> lock(param_mutex);
    if (index < 0 || static_cast<size_t>(index) >= output_params.size()) {
        return;
    }
    output_params[static_cast<size_t>(index)].current_value = value;
}

std::vector<std::string> AuInstance::get_presets() const {
    std::vector<std::string> out;
    out.reserve(presets.size());
    for (const auto &p : presets) {
        out.push_back(p.name);
    }
    return out;
}

bool AuInstance::load_preset(const std::string &preset_name) {
    if (!audio_unit) {
        return false;
    }
    for (const auto &entry : presets) {
        if (entry.name == preset_name) {
            CFStringRef cf_name =
                CFStringCreateWithCString(kCFAllocatorDefault, entry.name.c_str(), kCFStringEncodingUTF8);
            AUPreset preset{};
            preset.presetNumber = entry.number;
            preset.presetName = cf_name;
            const OSStatus st = AudioUnitSetProperty(audio_unit, kAudioUnitProperty_PresentPreset,
                                                     kAudioUnitScope_Global, 0, &preset, sizeof(preset));
            if (cf_name) {
                CFRelease(cf_name);
            }
            if (st != noErr) {
                return false;
            }
            // Refresh cached parameter values from the AU after preset load.
            std::lock_guard<std::mutex> lock(param_mutex);
            pending_param_changes.clear();
            for (auto &p : input_params) {
                AudioUnitParameterValue val = p.current_value;
                if (AudioUnitGetParameter(audio_unit, p.id, p.scope, p.element, &val) == noErr) {
                    p.current_value = val;
                }
            }
            return true;
        }
    }
    return false;
}

void AuInstance::dump_info() const {
    std::printf("AU Component: %s (%s/%s/%s)\n", plugin_name.c_str(), ostype_to_printable(desc.componentType).c_str(),
                ostype_to_printable(desc.componentSubType).c_str(),
                ostype_to_printable(desc.componentManufacturer).c_str());
}

void AuInstance::refresh_parameter_values() {
    if (!audio_unit) {
        return;
    }
    std::lock_guard<std::mutex> lock(param_mutex);
    for (auto &p : input_params) {
        AudioUnitParameterValue val = p.current_value;
        if (AudioUnitGetParameter(audio_unit, p.id, p.scope, p.element, &val) == noErr) {
            p.current_value = val;
        }
    }
    for (auto &p : output_params) {
        AudioUnitParameterValue val = p.current_value;
        if (AudioUnitGetParameter(audio_unit, p.id, p.scope, p.element, &val) == noErr) {
            p.current_value = val;
        }
    }
}

bool AuInstance::get_state(std::vector<uint8_t> &out_data) {
    out_data.clear();
    if (!audio_unit) {
        return false;
    }

    // Apply any queued parameter updates so state snapshots reflect recent set_input_parameter_value() calls.
    std::vector<std::pair<int32_t, float>> pending;
    {
        std::lock_guard<std::mutex> lock(param_mutex);
        pending.swap(pending_param_changes);
    }
    for (const auto &kv : pending) {
        const int32_t idx = kv.first;
        if (idx >= 0 && static_cast<size_t>(idx) < input_params.size()) {
            const AuParam &p = input_params[static_cast<size_t>(idx)];
            AudioUnitSetParameter(audio_unit, p.id, p.scope, p.element, kv.second, 0);
        }
    }

    CFPropertyListRef plist = nullptr;
    UInt32 size = sizeof(plist);
    if (AudioUnitGetProperty(audio_unit, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &plist, &size) !=
            noErr ||
        plist == nullptr) {
        return false;
    }

    CFDataRef data = CFPropertyListCreateData(kCFAllocatorDefault, plist, kCFPropertyListBinaryFormat_v1_0, 0, nullptr);
    CFRelease(plist);
    if (!data) {
        return false;
    }

    const CFIndex len = CFDataGetLength(data);
    const UInt8 *bytes = CFDataGetBytePtr(data);
    if (len > 0 && bytes != nullptr) {
        out_data.assign(bytes, bytes + len);
    }
    CFRelease(data);
    return !out_data.empty();
}

bool AuInstance::set_state(const uint8_t *data, size_t size) {
    if (!audio_unit || data == nullptr || size == 0) {
        return false;
    }

    CFDataRef cf_data = CFDataCreate(kCFAllocatorDefault, data, static_cast<CFIndex>(size));
    if (!cf_data) {
        return false;
    }

    CFPropertyListRef plist =
        CFPropertyListCreateWithData(kCFAllocatorDefault, cf_data, kCFPropertyListImmutable, nullptr, nullptr);
    CFRelease(cf_data);
    if (!plist) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(param_mutex);
        pending_param_changes.clear();
    }

    const OSStatus st = AudioUnitSetProperty(audio_unit, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0,
                                             &plist, sizeof(plist));
    CFRelease(plist);
    if (st != noErr) {
        return false;
    }

    refresh_parameter_values();
    return true;
}

namespace {

CGRect nsview_get_frame(id view) {
    SEL sel = sel_registerName("frame");
#if defined(__x86_64__)
    using Fn = void (*)(CGRect *, id, SEL);
    CGRect rect{};
    reinterpret_cast<Fn>(objc_msgSend_stret)(&rect, view, sel);
    return rect;
#else
    using Fn = CGRect (*)(id, SEL);
    return reinterpret_cast<Fn>(objc_msgSend)(view, sel);
#endif
}

void nsview_set_frame(id view, CGRect rect) {
    using Fn = void (*)(id, SEL, CGRect);
    reinterpret_cast<Fn>(objc_msgSend)(view, sel_registerName("setFrame:"), rect);
}

void nsview_set_frame_origin(id view, CGPoint origin) {
    using Fn = void (*)(id, SEL, CGPoint);
    reinterpret_cast<Fn>(objc_msgSend)(view, sel_registerName("setFrameOrigin:"), origin);
}

} // namespace

int AuInstance::has_ui() const {
    if (!audio_unit) {
        return AUDIO_PLUGIN_HOST_UI_NONE;
    }
    UInt32 data_size = 0;
    Boolean writable = false;
    if (AudioUnitGetPropertyInfo(audio_unit, kAudioUnitProperty_CocoaUI, kAudioUnitScope_Global, 0, &data_size,
                                 &writable) == noErr &&
        data_size >= sizeof(AudioUnitCocoaViewInfo)) {
        return AUDIO_PLUGIN_HOST_UI_EMBEDDED;
    }
    return AUDIO_PLUGIN_HOST_UI_NONE;
}

bool AuInstance::open_ui(const char *window_api, void *parent_window, const AudioPluginHostUiHostCallbacks *callbacks,
                         int32_t *out_width, int32_t *out_height, int *out_resizable) {
    if (!audio_unit || parent_window == nullptr) {
        return false;
    }
    if (window_api != nullptr && std::strcmp(window_api, "cocoa") != 0) {
        return false;
    }
    if (ui_open) {
        close_ui();
    }

    UInt32 data_size = 0;
    Boolean writable = false;
    if (AudioUnitGetPropertyInfo(audio_unit, kAudioUnitProperty_CocoaUI, kAudioUnitScope_Global, 0, &data_size,
                                 &writable) != noErr ||
        data_size < sizeof(AudioUnitCocoaViewInfo)) {
        return false;
    }

    std::vector<uint8_t> info_buf(data_size, 0);
    if (AudioUnitGetProperty(audio_unit, kAudioUnitProperty_CocoaUI, kAudioUnitScope_Global, 0, info_buf.data(),
                             &data_size) != noErr ||
        data_size < sizeof(AudioUnitCocoaViewInfo)) {
        return false;
    }

    const auto *view_info = reinterpret_cast<const AudioUnitCocoaViewInfo *>(info_buf.data());
    const size_t num_classes = (data_size - offsetof(AudioUnitCocoaViewInfo, mCocoaAUViewClass)) / sizeof(CFStringRef);
    CFURLRef bundle_url = view_info->mCocoaAUViewBundleLocation;
    CFStringRef primary_class = (num_classes > 0) ? view_info->mCocoaAUViewClass[0] : nullptr;

    auto release_cocoa_info = [&]() {
        if (bundle_url) {
            CFRelease(bundle_url);
        }
        for (size_t i = 0; i < num_classes; ++i) {
            if (view_info->mCocoaAUViewClass[i]) {
                CFRelease(view_info->mCocoaAUViewClass[i]);
            }
        }
    };

    if (!bundle_url || !primary_class) {
        release_cocoa_info();
        return false;
    }

    using IdFromIdFn = id (*)(id, SEL, id);
    using ClassFromIdFn = Class (*)(id, SEL, id);
    using IdNoArgFn = id (*)(id, SEL);
    using BoolFromSelFn = BOOL (*)(id, SEL, SEL);
    using UiViewFn = id (*)(id, SEL, AudioUnit, CGSize);
    using VoidFromIdFn = void (*)(id, SEL, id);
    using VoidNoArgFn = void (*)(id, SEL);
    using UIntNoArgFn = unsigned long (*)(id, SEL);

    id nsbundle_cls = reinterpret_cast<id>(objc_getClass("NSBundle"));
    if (!nsbundle_cls) {
        release_cocoa_info();
        return false;
    }
    id bundle = reinterpret_cast<IdFromIdFn>(objc_msgSend)(
        nsbundle_cls, sel_registerName("bundleWithURL:"),
        static_cast<id>(const_cast<void *>(static_cast<const void *>(bundle_url))));
    if (!bundle) {
        release_cocoa_info();
        return false;
    }

    Class factory_cls = reinterpret_cast<ClassFromIdFn>(objc_msgSend)(
        bundle, sel_registerName("classNamed:"),
        static_cast<id>(const_cast<void *>(static_cast<const void *>(primary_class))));
    release_cocoa_info();
    if (!factory_cls) {
        return false;
    }

    id factory_alloc =
        reinterpret_cast<IdNoArgFn>(objc_msgSend)(reinterpret_cast<id>(factory_cls), sel_registerName("alloc"));
    id factory =
        factory_alloc ? reinterpret_cast<IdNoArgFn>(objc_msgSend)(factory_alloc, sel_registerName("init")) : nullptr;
    if (!factory) {
        return false;
    }

    SEL ui_sel = sel_registerName("uiViewForAudioUnit:withSize:");
    if (!reinterpret_cast<BoolFromSelFn>(objc_msgSend)(factory, sel_registerName("respondsToSelector:"), ui_sel)) {
        reinterpret_cast<VoidNoArgFn>(objc_msgSend)(factory, sel_registerName("release"));
        return false;
    }

    id view = reinterpret_cast<UiViewFn>(objc_msgSend)(factory, ui_sel, audio_unit, CGSizeMake(640.0, 480.0));
    if (!view) {
        reinterpret_cast<VoidNoArgFn>(objc_msgSend)(factory, sel_registerName("release"));
        return false;
    }

    reinterpret_cast<IdNoArgFn>(objc_msgSend)(view, sel_registerName("retain"));

    CGRect frame = nsview_get_frame(view);
    int32_t width = (frame.size.width > 1.0) ? static_cast<int32_t>(std::lround(frame.size.width)) : 640;
    int32_t height = (frame.size.height > 1.0) ? static_cast<int32_t>(std::lround(frame.size.height)) : 480;
    if (frame.size.width <= 1.0 || frame.size.height <= 1.0) {
        nsview_set_frame(view, CGRectMake(0.0, 0.0, static_cast<double>(width), static_cast<double>(height)));
    } else {
        nsview_set_frame_origin(view, CGPointMake(0.0, 0.0));
    }

    id parent_view = static_cast<id>(parent_window);
    reinterpret_cast<VoidFromIdFn>(objc_msgSend)(parent_view, sel_registerName("addSubview:"), view);

    const unsigned long mask = reinterpret_cast<UIntNoArgFn>(objc_msgSend)(view, sel_registerName("autoresizingMask"));
    const bool resizable = (mask != 0ul);

    if (callbacks != nullptr) {
        ui_callbacks = *callbacks;
    } else {
        std::memset(&ui_callbacks, 0, sizeof(ui_callbacks));
    }

    ui_factory = factory;
    ui_view = view;
    last_ui_width = width;
    last_ui_height = height;
    ui_open = true;

    if (out_width != nullptr) {
        *out_width = width;
    }
    if (out_height != nullptr) {
        *out_height = height;
    }
    if (out_resizable != nullptr) {
        *out_resizable = resizable ? 1 : 0;
    }
    return true;
}

void AuInstance::resize_ui(int32_t width, int32_t height) {
    if (!ui_open || !ui_view) {
        return;
    }
    const int32_t w = width > 0 ? width : 1;
    const int32_t h = height > 0 ? height : 1;
    nsview_set_frame(static_cast<id>(ui_view), CGRectMake(0.0, 0.0, static_cast<double>(w), static_cast<double>(h)));
    last_ui_width = w;
    last_ui_height = h;
}

void AuInstance::poll_ui() {
    if (!ui_open || !ui_view) {
        return;
    }
    CGRect frame = nsview_get_frame(static_cast<id>(ui_view));
    const int32_t w = static_cast<int32_t>(std::lround(frame.size.width));
    const int32_t h = static_cast<int32_t>(std::lround(frame.size.height));
    if (w > 0 && h > 0 && (w != last_ui_width || h != last_ui_height)) {
        last_ui_width = w;
        last_ui_height = h;
        if (ui_callbacks.request_resize) {
            ui_callbacks.request_resize(ui_callbacks.host_data, w, h);
        }
    }
}

void AuInstance::close_ui() {
    if (!ui_open && !ui_view && !ui_factory) {
        return;
    }
    ui_open = false;

    using VoidNoArgFn = void (*)(id, SEL);
    if (ui_view) {
        id view = static_cast<id>(ui_view);
        reinterpret_cast<VoidNoArgFn>(objc_msgSend)(view, sel_registerName("removeFromSuperview"));
        reinterpret_cast<VoidNoArgFn>(objc_msgSend)(view, sel_registerName("release"));
        ui_view = nullptr;
    }
    if (ui_factory) {
        id factory = static_cast<id>(ui_factory);
        reinterpret_cast<VoidNoArgFn>(objc_msgSend)(factory, sel_registerName("release"));
        ui_factory = nullptr;
    }
    last_ui_width = 0;
    last_ui_height = 0;
    std::memset(&ui_callbacks, 0, sizeof(ui_callbacks));
    refresh_parameter_values();
}

} // namespace au_backend
