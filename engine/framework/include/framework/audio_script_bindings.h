/// @file audio_script_bindings.h
/// @brief Sandboxed Lua 5.4 bindings and main-thread event bridge for ANTERAY Audio.
///
/// Purpose:
/// Exposes a safe, bounded `audio` (aliased as `Audio`) Lua module without leaking internal
/// pointers, SDL types, or C++ ownership to scripts. Also provides `AudioScriptBridge` to
/// drain `AudioVoiceEvent`s on the control thread and dispatch Lua lifecycle callbacks
/// (`on_audio_started`, `on_audio_finished`, `on_audio_stopped`, `on_audio_error`).
///
/// Ownership and Lifetime:
/// Non-owning pointers to `ScriptEngine` and `AudioSystem`. Both must outlive or call `reset()`
/// before destruction.
///
/// Thread-safety:
/// Main/control thread only. Never called from the real-time audio callback.
/// Mutating `audio.*` calls are guarded by `ScriptExecutionMode::Standby`.

#pragma once

#include "audio/audio_system.h"
#include "core/result.h"
#include "script/script_engine.h"

namespace eng::framework {

/// Maximum number of concurrent voices a Lua script context may hold at once.
inline constexpr uint32_t kMaxScriptAudioVoices = 32U;

/// Registers the `audio` (and `Audio` alias) Lua module into `scriptEngine`.
///
/// Safety:
/// - Validates all Lua arguments and generational voice handles.
/// - Returns structured `(nil/false, error_string)` on invalid arguments or missing clips.
/// - Enforces `kMaxScriptAudioVoices` to prevent unbounded script voice creation.
/// - Mutating calls are rejected when `ScriptEngine::getExecutionMode() == Standby`.
[[nodiscard]] Result<void, script::ScriptError>
registerAudioScriptBindings(script::ScriptEngine& scriptEngine, audio::AudioSystem& audioSystem);

/// @class AudioScriptBridge
/// @brief Drains `AudioSystem` voice events on the control thread and dispatches Lua callbacks.
///
/// Dispatched global Lua hooks (if defined):
/// - `on_audio_started(voice)`
/// - `on_audio_finished(voice)`
/// - `on_audio_stopped(voice)`
/// - `on_audio_error(voice, errorMessage)`
class AudioScriptBridge {
public:
    AudioScriptBridge() noexcept = default;

    void bind(script::ScriptEngine* scriptEngine, audio::AudioSystem* audioSystem) noexcept;
    void reset() noexcept;

    /// Drains pending voice events and invokes matching Lua callbacks on the control thread.
    /// No-ops if unbound, uninitialized, or if `ScriptEngine` is in `Standby` mode.
    void update();

private:
    script::ScriptEngine* scriptEngine_{nullptr};
    audio::AudioSystem* audioSystem_{nullptr};
};

} // namespace eng::framework
