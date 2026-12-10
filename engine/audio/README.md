# Engine Audio (`engine/audio`)

## Responsibility (Milestone 13A)
- Owns the single authoritative `AudioSystem` lifecycle (`initialize`, `shutdown`, `suspend`, `resume`).
- Defines backend-agnostic configuration (`AudioConfig`), capability reporting (`AudioCapabilities`), device descriptors (`AudioDeviceInfo`), and the `AudioBackend` abstraction.
- Provides `NullAudioBackend` for headless CI, unit tests, and environments without audio hardware.

## What It Does Not Do (13A Scope)
- Does **not** perform audio playback, decoding, DSP, mixing, spatialization, or streaming yet (scheduled for Milestone 13B+).
- Does **not** depend on `engine/render`, `engine/rhi`, `/editor`, or `/game`.
- Does **not** expose OS-specific or third-party audio headers in public headers.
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
