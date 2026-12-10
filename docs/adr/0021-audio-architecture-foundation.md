# ADR-0021: Audio Architecture Foundation (Milestone 13A)

- **Status**: Accepted (Milestone 13A Foundation)
- **Date**: 2026-12-11
- **Authors**: ANTERAY Contributors

## Context

`engine/audio/` previously existed only as a placeholder directory with a brief `README.md`. Before implementing audio playback, decoding, mixing, or spatial audio, ANTERAY requires a clean, platform-independent architectural foundation that:
1. Respects layered engine boundaries (`engine/audio` independent of `engine/render`, `/editor`, and `/game`).
2. Supports Windows and Linux equally without introducing unapproved third-party dependencies.
3. Operates cleanly in headless CI and test environments via a `NullAudioBackend`.
4. Preserves the Two-State Conductor over a single Shared World invariant.

## Decision

1. **Zero-Dependency 13A Foundation**:
   - Implement `engine/audio` (`anteray::engine_audio`) depending only on `anteray::engine_core` and `anteray::engine_flags` (`-fno-exceptions`, `-fno-rtti`).
   - Expose only backend-agnostic public headers under `engine/audio/include/audio/`:
     - `audio_types.h` (`AudioConfig`, `AudioCapabilities`, `AudioDeviceInfo`, `AudioState`, `validateAudioConfig`)
     - `audio_backend.h` (`AudioBackend` interface, `createNullAudioBackend()`)
     - `audio_system.h` (`AudioSystem` single-owner lifecycle coordinator)
2. **Headless Null Backend**:
   - Implement `NullAudioBackend` under `engine/audio/src/null/` accurately reporting `hasPhysicalOutput = false`, `isHeadless = true`, and `0` physical devices.
   - Allow `AudioBackendType::Auto` to fall back to `NullAudioBackend` when `allowNullFallback == true`, and fail explicitly with `ErrorCode::NotSupported` when `allowNullFallback == false`.
3. **Two-State Conductor Compatibility**:
   - `AudioSystem` is owned once at the runtime level, independent of `Mode` A and `Mode` B. Mode switches never recreate or reset `AudioSystem`.
4. **Defer Hardware Audio Dependency Selection to 13B**:
   - Hardware backend library selection (`SDL3 Audio` vs `miniaudio`) is explicitly deferred to Milestone 13B and will require its own ADR and user approval per ADR-0006.

## Consequences

### Positive
- Engine, Hub, Editor, and headless CI tests compile and pass on Windows and Linux with zero new build or runtime dependencies.
- Clear public/private boundary prevents OS audio headers (`<windows.h>`, `<alsa/asoundlib.h>`, etc.) from leaking into engine headers.
- Deterministic failure handling and Two-State Conductor invariants are unit-tested without physical audio hardware.

### Negative
- Physical audio output is not available in Milestone 13A; `AudioBackendType::PlatformDefault` with `allowNullFallback = false` returns `ErrorCode::NotSupported` until 13B.
