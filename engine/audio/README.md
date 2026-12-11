# Engine Audio (`engine/audio`)

## Responsibility (Milestone 13A + 13B + 13C + 13D)
- Owns the single authoritative `AudioSystem` lifecycle (`initialize`, `shutdown`, `suspend`, `resume`, `update`).
- Provides `SdlAudioBackend` (WASAPI on Windows, PipeWire/PulseAudio/ALSA on Linux) and `NullAudioBackend` (headless CI/tests).
- Manages decoded PCM `AudioClip` handles with voice-refcounted deferred reclamation, bounded `AudioVoiceHandle` pool, `AudioSource` playback controllers, lock-free SPSC `AudioCommandQueue`, and real-time `mixAudioBlock` mixing.
- Provides 3D spatial audio (`AudioListener`, `SpatialSourceConfig`, Linear/Inverse/Exponential attenuation, equal-power stereo panning, radial Doppler pitch shift, and main-thread `Transform` snapshot integration).
- Provides a 32-bus hierarchical Audio Mixer (`AudioBusHandle`, parent-child routing, mute/solo propagation, cycle prevention, and per-bus `Gain`/`LowPass`/`HighPass` DSP effects).

## What It Does Not Do (Yet)
- Does **not** decode compressed audio formats (MP3/OGG/FLAC) or stream from disk.
- Does **not** depend on `engine/render`, `engine/rhi`, `/editor`, or `/game`.
- Does **not** expose OS-specific or SDL3 headers in public headers (`engine/audio/include/audio/`).
- Does **not** interrupt, reset, or recreate audio infrastructure across Two-State Conductor transitions.

## Collaborators
- Uses `engine/core` (`Result<T>`, `Error`, logging).
- Controlled by application runtime / `engine/framework` (future integration in 13B+).

## Conventions
- Public headers: `engine/audio/include/audio/`
- Private backends: `engine/audio/src/`
- Tests: `tests/unit/audio/`
- Architecture doc: `docs/audio_architecture.md`
- ADR: `docs/adr/0021-audio-architecture-foundation.md`
