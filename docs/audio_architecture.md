# ANTERAY Audio Architecture (Milestone 13A Foundation)

This document specifies the foundational architecture for `engine/audio` established in **Milestone 13A**. Features marked as *Future (13B+)* are **not yet implemented** and are documented strictly as integration boundaries.

---

## 1. Audio Module Responsibilities

In Milestone 13A, `engine/audio` is responsible for:
- Defining platform-independent audio types (`AudioConfig`, `AudioCapabilities`, `AudioDeviceInfo`, `AudioState`, `AudioBackendType`, `AudioSampleFormat`).
- Validating audio initialization configuration (`validateAudioConfig`).
- Providing the abstract `AudioBackend` interface for device lifecycle, capability reporting, device enumeration, and suspend/resume.
- Providing `AudioSystem` as the single authoritative owner of the active `AudioBackend`.
- Providing `NullAudioBackend` for headless execution, CI, and environments without audio hardware.

## 2. Public / Private Module Boundaries

- **Public headers** (`engine/audio/include/audio/`):
  - `audio_types.h`, `audio_backend.h`, `audio_system.h`.
  - Depend only on `engine/core` (`core/result.h`) and C++20 standard library headers (`<array>`, `<cstdint>`, `<memory>`, `<span>`, `<string_view>`).
  - Contain **zero** OS audio headers (`<windows.h>`, `<mmdeviceapi.h>`, `<alsa/asoundlib.h>`, `<pulse/...>`) and **zero** third-party audio types.
- **Private implementations** (`engine/audio/src/`):
  - `audio_system.cpp` and `null/null_audio_backend.{h,cpp}`.
  - Future platform/library backends (e.g., `src/miniaudio/` or `src/sdl3/` or `src/wasapi/`) will live strictly under `engine/audio/src/`.
- **Layering**:
  - `engine/audio` sits in the Simulation layer alongside `engine/physics` and `engine/anim`.
  - `engine/audio` **never** depends on `engine/render`, `engine/rhi`, `/editor`, or `/game`.
  - Compiled with `-fno-exceptions` and `-fno-rtti` (`anteray::engine_flags`).

## 3. Backend Abstraction

`AudioBackend` (`engine/audio/include/audio/audio_backend.h`) isolates all backend-specific initialization, device discovery, and OS lifecycle behind a minimal virtual interface:
- `initialize(const AudioConfig&)` / `shutdown()`
- `isInitialized()` / `getBackendName()` / `getCapabilities()`
- `enumerateOutputDevices(std::span<AudioDeviceInfo>)` (allocation-free)
- `suspend()` / `resume()`

`AudioSystem` owns `std::unique_ptr<AudioBackend>` and exposes `initializeWithBackend(...)` for deterministic dependency injection and failure testing without physical hardware. A backend initialization failure sets `AudioSystem` to `AudioState::Failed`, cleans up the backend, and returns an explicit `Error` without crashing unrelated engine subsystems.

## 4. Windows and Linux Compatibility Strategy

- **Windows**:
  - Must preserve existing `clang-cl` / MSVC builds and `vcpkg` packaging without requiring manual SDK installs.
  - Future hardware backend must initialize COM/audio threads safely and handle missing/disconnected output devices cleanly.
- **Linux**:
  - Must preserve existing GCC/Clang builds across distributions without hardcoding distro-specific paths.
  - Must tolerate headless CI runners and systems with no PulseAudio/PipeWire/ALSA daemon running by falling back to `NullAudioBackend` when `allowNullFallback == true`.
  - Must avoid adding unapproved shared-library runtime dependencies to the AppImage packaging pipeline.
- **Cross-Platform**:
  - All `#ifdef _WIN32` / `#ifdef __linux__` branching is forbidden in `engine/audio/include/audio/`.

## 5. Null Backend Behavior

`NullAudioBackend` (`engine/audio/src/null/null_audio_backend.{h,cpp}`):
- Initializes and shuts down cleanly without touching OS audio drivers.
- Reports accurate capabilities:
  - `backendName = "NullAudio"`
  - `isHeadless = true`
  - `hasPhysicalOutput = false`
  - `supportsDeviceEnumeration = false`
  - `supportsSpatialAudio = false`
  - `supportsStreaming = false`
- `enumerateOutputDevices()` returns `0` (does not fabricate fake physical devices).
- Supports `suspend()` / `resume()` and repeated `initialize()` / `shutdown()` cycles.

## 6. Initialization and Shutdown Lifecycle

```
Uninitialized ──initialize(cfg)──▶ Initialized ◀──resume()──▶ Suspended
      ▲                │                 │                        │
      │            (error)               └───────shutdown()───────┘
      │                ▼                                          │
      └──────────── Failed ──────────────shutdown()───────────────┘
```

- `AudioSystem::initialize()` validates `AudioConfig` first, selects the backend, and delegates to `initializeWithBackend()`.
- Calling `initialize()` when already initialized returns `ErrorCode::InvalidState` without disturbing the active backend.
- Calling `shutdown()` is idempotent and safe from any state (and is invoked automatically by `~AudioSystem()`).

## 7. Real-Time Safety Constraints (Boundary for 13B+)

Milestone 13A establishes the boundary that any future audio render/callback thread introduced in 13B+ **must never**:
- Perform heap allocation or deallocation (`new`, `delete`, `malloc`, `std::vector` growth).
- Acquire blocking mutexes or locks.
- Perform blocking file/network I/O or on-the-fly asset decoding.
- Perform unbounded loops or operations.
- Call blocking logging, Lua scripts, or Flecs ECS structural mutations.

Communication between the main/simulation thread and the future audio render thread will use lock-free SPSC ring buffers / atomic snapshots and pre-allocated voice pools. Ad-hoc `std::thread` creation is prohibited in `engine/` per `AGENTS.md`; any worker tasks must use `JobSystem` or the backend's dedicated OS audio callback thread.

## 8. Interaction with the Two-State Conductor

- ANTERAY runs two alternating gameplay states (`State A` and `State B`) over a single shared `World`.
- `AudioSystem` is a **single authoritative engine subsystem** owned by the runtime outside `Mode` A and `Mode` B.
- **Invariants**:
  - Never create separate `AudioSystem` or `AudioBackend` instances for State A and State B.
  - Mode transitions (`requestTransition` -> `prepare` -> `commit` -> `exit` -> `enter`) must **never** reinitialize, reset, or destroy the audio device.
  - Continuous ambient/music/physics-driven audio continues seamlessly across mode switches; future mode-specific mixes (e.g., tactical slow-motion low-pass filter or UI ducking) will be driven via `ActionClock` / `SystemGroup` parameters rather than device teardown.

## 9. Dependency Evaluation & Unresolved Decisions (For 13B)

No third-party audio dependency was added in Milestone 13A (per ADR-0006 and `AGENTS.md`). Candidate options evaluated for Milestone 13B:

| Option | License | Win/Linux Support | Distribution / Build | Real-Time & `-fno-exceptions/-fno-rtti` | Status |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **SDL3 Audio** (`SDL_AudioStream`) | zlib (Apache-2.0 compatible) | Windows (WASAPI) & Linux (PipeWire/Pulse/ALSA) | **Already linked in `engine/platform`** (zero new binary deps) | Pure C API; callback-driven; `-fno-exceptions` native | Strongest zero-new-dependency candidate, requires ADR if `engine/audio` links `SDL3` |
| **miniaudio** | MIT-0 / Unlicense (Apache-2.0 compatible) | Windows (WASAPI/DSound/WinMM) & Linux (Pulse/ALSA/JACK) | Single-header C library; zero external runtime `.so`/`.dll` | Pure C; custom allocator hooks; callback-driven | Strongest standalone audio library candidate; requires ADR + approval |
| **Direct Native APIs** (WASAPI + ALSA/Pulse/PipeWire) | OS-native | Windows & Linux | Zero third-party deps, but high boilerplate & distro quirks on Linux | Full control, high maintenance cost | Not recommended unless needed |

**Unresolved Decision**: Selecting **SDL3 Audio** vs **miniaudio** for Milestone 13B requires a dedicated ADR and explicit user approval before any library is linked or vendored.

## 10. Future Integration Points (13B+ Roadmap, Not Implemented in 13A)

- **13B (Playback & Mixing)**: Pre-allocated voice pool, lock-free command queue, master/SFX/music/UI buses, PCM buffer handles (`SlotMap`).
- **13C (Spatial Audio & Assets)**: 3D listener/emitter attenuation, panning, asset decoding (`dr_wav`/`stb_vorbis` or miniaudio decoders, subject to ADR).
- **13D (ECS, Conductor & Scripting)**: `AudioListenerComponent` / `AudioSourceComponent` in `SystemGroup::Continuous`, `ActionClock` pitch/filter modulation during Conductor transitions, and Lua bindings.
- **13E (Editor Tooling)**: Dear ImGui Audio Mixer / Voice Telemetry panel under `ANTERAY_BUILD_EDITOR`.
