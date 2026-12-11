# Engine Audio (`engine/audio`)

## Responsibility (Milestone 13A + 13B + 13C + 13D + 13E)
- Owns the single authoritative `AudioSystem` lifecycle (`initialize`, `shutdown`, `suspend`, `resume`, `update`).
- Provides `SdlAudioBackend` (WASAPI on Windows, PipeWire/PulseAudio/ALSA on Linux) and `NullAudioBackend` (headless CI/tests).
- Manages decoded PCM `AudioClip` handles with voice-refcounted deferred reclamation, bounded `AudioVoiceHandle` pool, `AudioSource` playback controllers, lock-free SPSC `AudioCommandQueue`, and real-time `mixAudioBlock` mixing.
- Provides 3D spatial audio (`AudioListener`, `SpatialSourceConfig`, Linear/Inverse/Exponential attenuation, equal-power stereo panning, radial Doppler pitch shift, and main-thread `Transform` snapshot integration).
- Provides a 32-bus hierarchical Audio Mixer (`AudioBusHandle`, parent-child routing, mute/solo propagation, cycle prevention, and per-bus `Gain`/`LowPass`/`HighPass` DSP effects).
- Provides zero-dependency RIFF/WAVE decoding (`AudioDecoder`), LRU-budgeted preloaded `AudioClip` caching (`loadClipFromFile`), and lock-free SPSC ring-buffered `AudioStreamHandle` streaming with optional `JobSystem` background decoding.

## What It Does Not Do (Yet)
- Does **not** decode compressed audio formats (MP3/OGG/FLAC) — returns `ErrorCode::NotSupported` per ADR-0006 until a codec ADR is approved.
- Does **not** depend on `engine/render`, `engine/rhi`, `/editor`, or `/game`.
- Does **not** expose OS-specific or SDL3 headers in public headers (`engine/audio/include/audio/`).
- Does **not** interrupt, reset, or recreate audio infrastructure across Two-State Conductor transitions.

## Collaborators
- Uses `engine/core` (`Result<T>`, `Error`, `JobSystem`, logging).
- Integrated with Flecs ECS and Lua 5.4 via `engine/framework` (`audio_components`, `audio_script_bindings`, `RuntimeSession`).
- Emits bounded control-thread `AudioVoiceEvent`s (`Started`, `Finished`, `Stopped`, `Error`) without touching the real-time audio callback.

## Conventions
- Public headers: `engine/audio/include/audio/`
- Private backends: `engine/audio/src/`
- Tests: `tests/unit/audio/`
- Architecture docs: `docs/audio_architecture.md`, `docs/audio_mixer.md`, `docs/audio_streaming.md`
- ADR: `docs/adr/0021-audio-architecture-foundation.md`
