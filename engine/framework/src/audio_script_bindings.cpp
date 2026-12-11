/// @file audio_script_bindings.cpp
/// @brief Sandboxed Lua 5.4 audio module and control-thread event bridge implementation.

#include "framework/audio_script_bindings.h"

#include "audio/audio_spatial.h"
#include "core/log.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>

namespace eng::framework {
namespace {

struct AudioBindingState {
    audio::AudioSystem* audioSystem{nullptr};
    std::array<audio::AudioVoiceHandle, kMaxScriptAudioVoices> scriptVoices{};
};

// Control-thread binding state (simulation thread only).
AudioBindingState gAudioBinding{};

[[nodiscard]] double encodeVoiceToken(audio::AudioVoiceHandle h) noexcept {
    if (!h.isValid()) {
        return 0.0;
    }
    const uint64_t raw = (static_cast<uint64_t>(h.generation) << 16ULL) |
                         (static_cast<uint64_t>(h.index) & 0xFFFFULL);
    return static_cast<double>(raw);
}

[[nodiscard]] bool decodeVoiceToken(double val, audio::AudioVoiceHandle& out) noexcept {
    constexpr double kMaxExactInt = 9007199254740991.0; // 2^53 - 1
    if (!std::isfinite(val) || val <= 0.0 || val > kMaxExactInt || std::floor(val) != val) {
        out = {};
        return false;
    }
    const auto raw = static_cast<uint64_t>(val);
    out.index = static_cast<uint32_t>(raw & 0xFFFFULL);
    out.generation = static_cast<uint32_t>((raw >> 16ULL) & 0xFFFFFFFFULL);
    return out.isValid();
}

[[nodiscard]] int32_t pushBoolError(script::ScriptCallContext& ctx, std::string_view err) noexcept {
    ctx.pushBool(false);
    ctx.pushString(err);
    return 2;
}

[[nodiscard]] int32_t pushNilError(script::ScriptCallContext& ctx, std::string_view err) noexcept {
    ctx.pushNil();
    ctx.pushString(err);
    return 2;
}

void pruneInactiveScriptVoices(audio::AudioSystem& sys) noexcept {
    for (auto& h : gAudioBinding.scriptVoices) {
        if (h.isValid() && !sys.isVoiceActive(h)) {
            h = {};
        }
    }
}

[[nodiscard]] bool trackScriptVoice(audio::AudioSystem& sys,
                                    audio::AudioVoiceHandle handle) noexcept {
    pruneInactiveScriptVoices(sys);
    for (auto& h : gAudioBinding.scriptVoices) {
        if (!h.isValid()) {
            h = handle;
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool hasFreeScriptVoiceSlot(audio::AudioSystem& sys) noexcept {
    pruneInactiveScriptVoices(sys);
    for (const auto& h : gAudioBinding.scriptVoices) {
        if (!h.isValid()) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] const char* audioErrorCodeString(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::Ok:
        return "ok";
    case ErrorCode::InvalidArgument:
        return "invalid_argument";
    case ErrorCode::InvalidState:
        return "invalid_state";
    case ErrorCode::OutOfMemory:
        return "out_of_memory";
    case ErrorCode::HandleResolutionFailed:
        return "handle_resolution_failed";
    case ErrorCode::NotSupported:
        return "not_supported";
    default:
        return "audio_error";
    }
}

[[nodiscard]] const char* voiceStateToLuaString(audio::VoiceState s) noexcept {
    switch (s) {
    case audio::VoiceState::Playing:
        return "playing";
    case audio::VoiceState::Paused:
        return "paused";
    case audio::VoiceState::Stopping:
        return "stopping";
    case audio::VoiceState::Retired:
    case audio::VoiceState::Idle:
        return "stopped";
    }
    return "stopped";
}

// audio.preload(path) -> bool, err?
int32_t luaAudioPreload(script::ScriptCallContext& ctx, void* /*ud*/) {
    auto* sys = gAudioBinding.audioSystem;
    if (sys == nullptr || !sys->isInitialized()) {
        return pushBoolError(ctx, "audio_not_initialized");
    }
    const std::string_view path = ctx.getString(1);
    if (path.empty()) {
        return pushBoolError(ctx, "invalid_path");
    }
    auto res = sys->loadClipFromFile(path);
    if (!res.hasValue()) {
        return pushBoolError(ctx, "load_failed");
    }
    ctx.pushBool(true);
    return 1;
}

// audio.play(path [, volume [, pitch [, loop [, busName]]]]) -> voiceToken | (nil, err)
int32_t luaAudioPlay(script::ScriptCallContext& ctx, void* /*ud*/) {
    auto* sys = gAudioBinding.audioSystem;
    if (sys == nullptr || !sys->isInitialized()) {
        return pushNilError(ctx, "audio_not_initialized");
    }
    const std::string_view path = ctx.getString(1);
    if (path.empty()) {
        return pushNilError(ctx, "invalid_path");
    }

    const double volNum = ctx.getNumber(2, 1.0);
    const double pitchNum = ctx.getNumber(3, 1.0);
    if (!std::isfinite(volNum) || volNum < 0.0 || !std::isfinite(pitchNum) || pitchNum <= 0.0) {
        return pushNilError(ctx, "invalid_argument");
    }
    const bool loop = ctx.getBool(4, false);
    const std::string_view busName = ctx.getString(5);

    if (!hasFreeScriptVoiceSlot(*sys)) {
        return pushNilError(ctx, "script_voice_limit_reached");
    }

    audio::AudioBusHandle bus{};
    if (!busName.empty()) {
        bus = sys->findBusByName(busName);
        if (!bus.isValid()) {
            return pushNilError(ctx, "bus_not_found");
        }
    }

    auto clipRes = sys->loadClipFromFile(path);
    if (!clipRes.hasValue()) {
        return pushNilError(ctx, "clip_load_failed");
    }

    auto playRes = sys->playClip(clipRes.value(), static_cast<float>(volNum),
                                 static_cast<float>(pitchNum), loop, bus);
    if (!playRes.hasValue()) {
        return pushNilError(ctx, "voice_allocation_failed");
    }

    (void)trackScriptVoice(*sys, playRes.value());
    ctx.pushNumber(encodeVoiceToken(playRes.value()));
    return 1;
}

// audio.stop(voice) -> bool, err?
int32_t luaAudioStop(script::ScriptCallContext& ctx, void* /*ud*/) {
    auto* sys = gAudioBinding.audioSystem;
    if (sys == nullptr || !sys->isInitialized()) {
        return pushBoolError(ctx, "audio_not_initialized");
    }
    audio::AudioVoiceHandle handle{};
    if (!decodeVoiceToken(ctx.getNumber(1, -1.0), handle)) {
        return pushBoolError(ctx, "invalid_voice_handle");
    }
    auto res = sys->stopVoice(handle);
    if (!res.hasValue()) {
        return pushBoolError(ctx, "voice_not_active");
    }
    for (auto& h : gAudioBinding.scriptVoices) {
        if (h == handle) {
            h = {};
        }
    }
    ctx.pushBool(true);
    return 1;
}

// audio.pause(voice) -> bool, err?
int32_t luaAudioPause(script::ScriptCallContext& ctx, void* /*ud*/) {
    auto* sys = gAudioBinding.audioSystem;
    if (sys == nullptr || !sys->isInitialized()) {
        return pushBoolError(ctx, "audio_not_initialized");
    }
    audio::AudioVoiceHandle handle{};
    if (!decodeVoiceToken(ctx.getNumber(1, -1.0), handle)) {
        return pushBoolError(ctx, "invalid_voice_handle");
    }
    auto res = sys->pauseVoice(handle);
    if (!res.hasValue()) {
        return pushBoolError(ctx, "pause_failed");
    }
    ctx.pushBool(true);
    return 1;
}

// audio.resume(voice) -> bool, err?
int32_t luaAudioResume(script::ScriptCallContext& ctx, void* /*ud*/) {
    auto* sys = gAudioBinding.audioSystem;
    if (sys == nullptr || !sys->isInitialized()) {
        return pushBoolError(ctx, "audio_not_initialized");
    }
    audio::AudioVoiceHandle handle{};
    if (!decodeVoiceToken(ctx.getNumber(1, -1.0), handle)) {
        return pushBoolError(ctx, "invalid_voice_handle");
    }
    auto res = sys->resumeVoice(handle);
    if (!res.hasValue()) {
        return pushBoolError(ctx, "resume_failed");
    }
    ctx.pushBool(true);
    return 1;
}

// audio.set_volume(voice, volume) -> bool, err?
int32_t luaAudioSetVolume(script::ScriptCallContext& ctx, void* /*ud*/) {
    auto* sys = gAudioBinding.audioSystem;
    if (sys == nullptr || !sys->isInitialized()) {
        return pushBoolError(ctx, "audio_not_initialized");
    }
    audio::AudioVoiceHandle handle{};
    if (!decodeVoiceToken(ctx.getNumber(1, -1.0), handle)) {
        return pushBoolError(ctx, "invalid_voice_handle");
    }
    const double vol = ctx.getNumber(2, std::numeric_limits<double>::quiet_NaN());
    if (!std::isfinite(vol) || vol < 0.0) {
        return pushBoolError(ctx, "invalid_volume");
    }
    auto res = sys->setVoiceVolume(handle, static_cast<float>(vol));
    if (!res.hasValue()) {
        return pushBoolError(ctx, "voice_not_active");
    }
    ctx.pushBool(true);
    return 1;
}

// audio.set_pitch(voice, pitch) -> bool, err?
int32_t luaAudioSetPitch(script::ScriptCallContext& ctx, void* /*ud*/) {
    auto* sys = gAudioBinding.audioSystem;
    if (sys == nullptr || !sys->isInitialized()) {
        return pushBoolError(ctx, "audio_not_initialized");
    }
    audio::AudioVoiceHandle handle{};
    if (!decodeVoiceToken(ctx.getNumber(1, -1.0), handle)) {
        return pushBoolError(ctx, "invalid_voice_handle");
    }
    const double pitch = ctx.getNumber(2, std::numeric_limits<double>::quiet_NaN());
    if (!std::isfinite(pitch) || pitch <= 0.0) {
        return pushBoolError(ctx, "invalid_pitch");
    }
    auto res = sys->setVoicePitch(handle, static_cast<float>(pitch));
    if (!res.hasValue()) {
        return pushBoolError(ctx, "voice_not_active");
    }
    ctx.pushBool(true);
    return 1;
}

// audio.set_looping(voice, loop) -> bool, err?
int32_t luaAudioSetLooping(script::ScriptCallContext& ctx, void* /*ud*/) {
    auto* sys = gAudioBinding.audioSystem;
    if (sys == nullptr || !sys->isInitialized()) {
        return pushBoolError(ctx, "audio_not_initialized");
    }
    audio::AudioVoiceHandle handle{};
    if (!decodeVoiceToken(ctx.getNumber(1, -1.0), handle)) {
        return pushBoolError(ctx, "invalid_voice_handle");
    }
    if (ctx.getArgCount() < 2) {
        return pushBoolError(ctx, "missing_loop_arg");
    }
    const bool loop = ctx.getBool(2, false);
    auto res = sys->setVoiceLooping(handle, loop);
    if (!res.hasValue()) {
        return pushBoolError(ctx, "voice_not_active");
    }
    ctx.pushBool(true);
    return 1;
}

// audio.set_bus(voice, busName) -> bool, err?
int32_t luaAudioSetBus(script::ScriptCallContext& ctx, void* /*ud*/) {
    auto* sys = gAudioBinding.audioSystem;
    if (sys == nullptr || !sys->isInitialized()) {
        return pushBoolError(ctx, "audio_not_initialized");
    }
    audio::AudioVoiceHandle handle{};
    if (!decodeVoiceToken(ctx.getNumber(1, -1.0), handle)) {
        return pushBoolError(ctx, "invalid_voice_handle");
    }
    const std::string_view busName = ctx.getString(2);
    if (busName.empty()) {
        return pushBoolError(ctx, "invalid_bus_name");
    }
    const audio::AudioBusHandle bus = sys->findBusByName(busName);
    if (!bus.isValid()) {
        return pushBoolError(ctx, "bus_not_found");
    }
    auto res = sys->setVoiceBus(handle, bus);
    if (!res.hasValue()) {
        return pushBoolError(ctx, "set_bus_failed");
    }
    ctx.pushBool(true);
    return 1;
}

// audio.set_spatial(voice, positionVec3 [, velocityVec3 [, refDist [, maxDist [, rolloff]]]])
int32_t luaAudioSetSpatial(script::ScriptCallContext& ctx, void* /*ud*/) {
    auto* sys = gAudioBinding.audioSystem;
    if (sys == nullptr || !sys->isInitialized()) {
        return pushBoolError(ctx, "audio_not_initialized");
    }
    audio::AudioVoiceHandle handle{};
    if (!decodeVoiceToken(ctx.getNumber(1, -1.0), handle)) {
        return pushBoolError(ctx, "invalid_voice_handle");
    }
    if (ctx.getArgCount() < 2) {
        return pushBoolError(ctx, "missing_position");
    }
    const Vec3 pos = ctx.getVec3(2);
    const Vec3 vel = (ctx.getArgCount() >= 3) ? ctx.getVec3(3) : Vec3::zero();
    const double refDist = ctx.getNumber(4, 1.0);
    const double maxDist = ctx.getNumber(5, 50.0);
    const double rolloff = ctx.getNumber(6, 1.0);
    if (!std::isfinite(refDist) || refDist <= 0.0 || !std::isfinite(maxDist) || maxDist < refDist ||
        !std::isfinite(rolloff) || rolloff < 0.0) {
        return pushBoolError(ctx, "invalid_spatial_params");
    }

    audio::SpatialSourceConfig cfg{};
    cfg.spatialized = true;
    cfg.position = pos;
    cfg.velocity = vel;
    cfg.referenceDistanceMeters = static_cast<float>(refDist);
    cfg.maxDistanceMeters = static_cast<float>(maxDist);
    cfg.rolloffFactor = static_cast<float>(rolloff);

    const auto eval = audio::evaluateSpatialAudio(sys->getListener(), cfg);
    auto res =
        sys->setVoiceSpatialParams(handle, eval.leftGain, eval.rightGain, eval.dopplerPitchScale);
    if (!res.hasValue()) {
        return pushBoolError(ctx, "voice_not_active");
    }
    ctx.pushBool(true);
    return 1;
}

// audio.set_listener(positionVec3 [, forwardVec3 [, upVec3 [, velocityVec3]]]) -> bool, err?
int32_t luaAudioSetListener(script::ScriptCallContext& ctx, void* /*ud*/) {
    auto* sys = gAudioBinding.audioSystem;
    if (sys == nullptr || !sys->isInitialized()) {
        return pushBoolError(ctx, "audio_not_initialized");
    }
    if (ctx.getArgCount() < 1) {
        return pushBoolError(ctx, "missing_position");
    }
    audio::AudioListener listener{};
    listener.position = ctx.getVec3(1);
    listener.forward = (ctx.getArgCount() >= 2) ? ctx.getVec3(2) : Vec3{0.0F, 0.0F, -1.0F};
    listener.up = (ctx.getArgCount() >= 3) ? ctx.getVec3(3) : Vec3{0.0F, 1.0F, 0.0F};
    listener.velocity = (ctx.getArgCount() >= 4) ? ctx.getVec3(4) : Vec3::zero();
    listener.active = true;
    sys->setListener(listener);
    ctx.pushBool(true);
    return 1;
}

// audio.is_playing(voice) -> bool
int32_t luaAudioIsPlaying(script::ScriptCallContext& ctx, void* /*ud*/) {
    auto* sys = gAudioBinding.audioSystem;
    if (sys == nullptr || !sys->isInitialized()) {
        ctx.pushBool(false);
        return 1;
    }
    audio::AudioVoiceHandle handle{};
    if (!decodeVoiceToken(ctx.getNumber(1, -1.0), handle)) {
        ctx.pushBool(false);
        return 1;
    }
    ctx.pushBool(sys->getVoiceState(handle) == audio::VoiceState::Playing);
    return 1;
}

// audio.get_state(voice) -> "playing"|"paused"|"stopping"|"stopped"
int32_t luaAudioGetState(script::ScriptCallContext& ctx, void* /*ud*/) {
    auto* sys = gAudioBinding.audioSystem;
    if (sys == nullptr || !sys->isInitialized()) {
        ctx.pushString("stopped");
        return 1;
    }
    audio::AudioVoiceHandle handle{};
    if (!decodeVoiceToken(ctx.getNumber(1, -1.0), handle)) {
        ctx.pushString("stopped");
        return 1;
    }
    ctx.pushString(voiceStateToLuaString(sys->getVoiceState(handle)));
    return 1;
}

// audio.set_master_volume(volume) -> bool, err?
int32_t luaAudioSetMasterVolume(script::ScriptCallContext& ctx, void* /*ud*/) {
    auto* sys = gAudioBinding.audioSystem;
    if (sys == nullptr || !sys->isInitialized()) {
        return pushBoolError(ctx, "audio_not_initialized");
    }
    const double vol = ctx.getNumber(1, std::numeric_limits<double>::quiet_NaN());
    if (!std::isfinite(vol) || vol < 0.0) {
        return pushBoolError(ctx, "invalid_volume");
    }
    sys->setMasterVolume(static_cast<float>(vol));
    ctx.pushBool(true);
    return 1;
}

// audio.get_master_volume() -> number
int32_t luaAudioGetMasterVolume(script::ScriptCallContext& ctx, void* /*ud*/) {
    auto* sys = gAudioBinding.audioSystem;
    ctx.pushNumber(sys != nullptr ? static_cast<double>(sys->getMasterVolume()) : 0.0);
    return 1;
}

// audio.get_active_voice_count() -> number
int32_t luaAudioGetActiveVoiceCount(script::ScriptCallContext& ctx, void* /*ud*/) {
    auto* sys = gAudioBinding.audioSystem;
    ctx.pushNumber(sys != nullptr ? static_cast<double>(sys->getActiveVoiceCount()) : 0.0);
    return 1;
}

} // namespace

Result<void, script::ScriptError> registerAudioScriptBindings(script::ScriptEngine& scriptEngine,
                                                              audio::AudioSystem& audioSystem) {
    gAudioBinding.audioSystem = &audioSystem;
    gAudioBinding.scriptVoices.fill({});

    const std::array<script::ScriptHostFunction, 16> audioFns{{
        {"preload", &luaAudioPreload, nullptr, true},
        {"play", &luaAudioPlay, nullptr, true},
        {"stop", &luaAudioStop, nullptr, true},
        {"pause", &luaAudioPause, nullptr, true},
        {"resume", &luaAudioResume, nullptr, true},
        {"set_volume", &luaAudioSetVolume, nullptr, true},
        {"set_pitch", &luaAudioSetPitch, nullptr, true},
        {"set_looping", &luaAudioSetLooping, nullptr, true},
        {"set_bus", &luaAudioSetBus, nullptr, true},
        {"set_spatial", &luaAudioSetSpatial, nullptr, true},
        {"set_listener", &luaAudioSetListener, nullptr, true},
        {"set_master_volume", &luaAudioSetMasterVolume, nullptr, true},
        {"is_playing", &luaAudioIsPlaying, nullptr, false},
        {"get_state", &luaAudioGetState, nullptr, false},
        {"get_master_volume", &luaAudioGetMasterVolume, nullptr, false},
        {"get_active_voice_count", &luaAudioGetActiveVoiceCount, nullptr, false},
    }};

    auto res = scriptEngine.registerModule("audio", audioFns);
    if (!res.hasValue()) {
        return res;
    }
    auto aliasRes = scriptEngine.executeString("Audio = Audio or audio", "audio_alias");
    if (!aliasRes.hasValue()) {
        return aliasRes.error();
    }
    return Result<void, script::ScriptError>::success();
}

void AudioScriptBridge::bind(script::ScriptEngine* scriptEngine,
                             audio::AudioSystem* audioSystem) noexcept {
    scriptEngine_ = scriptEngine;
    audioSystem_ = audioSystem;
}

void AudioScriptBridge::reset() noexcept {
    if (audioSystem_ != nullptr && audioSystem_->isInitialized()) {
        for (auto& h : gAudioBinding.scriptVoices) {
            if (h.isValid()) {
                (void)audioSystem_->stopVoice(h);
                h = {};
            }
        }
    }
    scriptEngine_ = nullptr;
    audioSystem_ = nullptr;
}

void AudioScriptBridge::update() {
    if (scriptEngine_ == nullptr || audioSystem_ == nullptr || !scriptEngine_->isInitialized() ||
        !audioSystem_->isInitialized() || scriptEngine_->isStandbyMode()) {
        return;
    }

    std::array<audio::AudioVoiceEvent, 64> events{};
    for (;;) {
        const size_t count = audioSystem_->drainVoiceEvents(events);
        if (count == 0U) {
            break;
        }
        for (size_t i = 0U; i < count; ++i) {
            const auto& ev = events[i];
            const double token = encodeVoiceToken(ev.voice);
            switch (ev.type) {
            case audio::AudioVoiceEventType::Started:
                if (scriptEngine_->hasFunction("on_audio_started")) {
                    const std::array<script::ScriptValue, 1> args{token};
                    (void)scriptEngine_->callFunction("on_audio_started", args);
                }
                break;
            case audio::AudioVoiceEventType::Finished:
                if (scriptEngine_->hasFunction("on_audio_finished")) {
                    const std::array<script::ScriptValue, 1> args{token};
                    (void)scriptEngine_->callFunction("on_audio_finished", args);
                }
                break;
            case audio::AudioVoiceEventType::Stopped:
                if (scriptEngine_->hasFunction("on_audio_stopped")) {
                    const std::array<script::ScriptValue, 1> args{token};
                    (void)scriptEngine_->callFunction("on_audio_stopped", args);
                }
                break;
            case audio::AudioVoiceEventType::Error:
                if (scriptEngine_->hasFunction("on_audio_error")) {
                    const std::array<script::ScriptValue, 2> args{
                        token, std::string(audioErrorCodeString(ev.errorCode))};
                    (void)scriptEngine_->callFunction("on_audio_error", args);
                }
                break;
            }
        }
        if (count < events.size()) {
            break;
        }
    }
}

} // namespace eng::framework
