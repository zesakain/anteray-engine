# ADR-0022: SDL3 Audio Hardware Backend for ANTERAY ENGINE

- **Status**: Proposed (Requires User Approval Before Implementation)
- **Date**: 2026-12-11
- **Authors**: ANTERAY Contributors
- **Supersedes / Extends**: Extends `docs/adr/0021-audio-architecture-foundation.md` (Milestone 13A) for Milestone 13B+

---

## 1. Context and Problem Statement

Milestone 13A established `engine/audio` (`AudioSystem`, `AudioBackend`, `NullAudioBackend`) with zero external dependencies. To support real-time audio playback in Milestone 13B and beyond, ANTERAY needs a hardware audio backend that works across **Windows** and **Linux**, preserves headless CI execution via `NullAudioBackend`, obeys strict real-time audio safety rules, and avoids unnecessary build or distribution bloat.

## 2. Requirements and Constraints

- **Platform Support**: Windows (`clang-cl` / MSVC, vcpkg) and Linux (GCC / Clang, multiple distros, AppImage).
- **Compiler Flags**: Must compile cleanly with C++20, `-fno-exceptions`, `-fno-rtti`, and `-Wall -Wextra -Wconversion -Wshadow -Werror` (`/W4 /WX` on Windows).
- **Architecture**: Must remain behind `AudioBackend` in `engine/audio/src/`, with zero third-party or OS audio headers in `engine/audio/include/audio/`.
- **Real-Time Safety**: Audio callback must perform zero heap allocations, zero blocking mutex waits, zero file/network I/O, zero logging, zero Lua calls, and zero ECS mutations.
- **Two-State Conductor**: One authoritative `AudioSystem`; mode switches (`State A <-> State B`) never recreate or reset the audio device.
- **Dependency Policy (ADR-0006)**: Zero unapproved third-party dependencies.

## 3. Evaluated Alternatives

| Alternative | License | Windows & Linux | Build / Distribution Impact | Real-Time & `-fno-exceptions` | Assessment |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **SDL3 Audio** (`SDL_AudioStream` / `SDL_OpenAudioDeviceStream`) | `zlib` (Apache-2.0 compatible) | WASAPI (Windows); PipeWire, PulseAudio, ALSA (Linux); Dummy driver | **Zero new dependencies** (`SDL3::SDL3` already in CI, `vcpkg`, and AppImage) | Pure C99/C11 API; callback model (`SDL_AudioStreamCallback`) | **Recommended** |
| **miniaudio** | `MIT-0` / `Unlicense` | WASAPI/DSound/WinMM (Windows); Pulse/ALSA/JACK (Linux) | Adds new vendored header; requires ADR + user approval | Pure C; custom allocators; direct device callback | Strongest alternative if SDL3 stream overhead proves limiting |
| **Direct Native OS APIs** (WASAPI + ALSA/Pulse/PipeWire) | OS-native | Separate per-OS backends | Zero external deps, high maintenance & Linux distro complexity | Direct hardware callback | Rejected due to high maintenance cost |

## 4. SDL3 Technical Findings (Verified from Repository & Installed SDL3 Headers)

*Inspected sources*: Installed `/usr/include/SDL3/SDL_version.h` (`3.4.20`), `/usr/include/SDL3/SDL_audio.h`, `/usr/include/SDL3/SDL_events.h`, `/usr/include/SDL3/SDL_hints.h`, `.github/workflows/ci.yml` (`release-3.2.8`), `.github/workflows/release.yml`, and `engine/platform/CMakeLists.txt`.

1. **Initialization**: `engine/platform` currently initializes `SDL_INIT_VIDEO | SDL_INIT_GAMEPAD` (verified in `engine/platform/src/sdl_platform.cpp` / `rg SDL_INIT_AUDIO`). Audio requires `SDL_InitSubSystem(SDL_INIT_AUDIO)` (and `SDL_QuitSubSystem(SDL_INIT_AUDIO)` on shutdown), which is reference-counted independently of video in SDL3.
2. **Device Discovery & Default Playback**:
   - `SDL_GetAudioPlaybackDevices(int* count)` returns an `SDL_free`-owned `SDL_AudioDeviceID*` list.
   - `SDL_GetAudioDeviceName(SDL_AudioDeviceID devid)` returns the device display name.
   - `SDL_GetAudioDeviceFormat(SDL_AudioDeviceID devid, SDL_AudioSpec* spec, int* sample_frames)` queries native format, sample rate, channels, and actual device period (`sample_frames`).
   - `SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK` (`0xFFFFFFFFu`) opens the logical default playback device, allowing SDL3 to handle OS default-device routing transparently.
3. **Stream & Callback Model**:
   - `SDL_OpenAudioDeviceStream(devid, &spec, callback, userdata)` opens the device **paused** and binds an `SDL_AudioStream*`. Playback begins only after `SDL_ResumeAudioStreamDevice(stream)`.
   - `SDL_AudioStreamCallback(void* userdata, SDL_AudioStream* stream, int additional_amount, int total_amount)` runs on SDL's audio thread with the stream lock already held by SDL3 (`SDL_audio.h` lines 1879-1884). Calling `SDL_PutAudioStreamData(stream, buf, len)` inside the callback feeds PCM without acquiring another lock.
   - `SDL_DestroyAudioStream(stream)` waits for any in-progress callback to finish (via stream lock) and closes the associated device.
4. **Formats, Sample Rates & Buffer Sizing**:
   - `SDL_AudioFormat` supports `SDL_AUDIO_S16`, `SDL_AUDIO_F32`, etc., and `SDL_AudioStream` handles format/channel/sample-rate conversion automatically when `src_spec` and `dst_spec` differ.
   - `SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES` hints the desired device buffer size (`AudioConfig::bufferFrames`).
5. **Hot-Plug Events**:
   - `SDL_events.h` defines `SDL_EVENT_AUDIO_DEVICE_ADDED`, `SDL_EVENT_AUDIO_DEVICE_REMOVED`, and `SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED`.

## 5. Windows Findings

- **Verified by Inspection**:
  - `README.md` and `.github/workflows/release.yml` install `sdl3[vulkan]:x64-windows` via `vcpkg` and copy `build/release/bin/*.dll` into the release `.zip`. No new `vcpkg` port or Windows SDK is required for SDL3 Audio.
  - Compiles with `clang-cl` / MSVC under `/W4 /WX /EHs-c- /GR-` because SDL3 is pure C.
- **Unverified (Not Executed on Windows)**:
  - Actual `clang-cl` / MSVC compilation of `engine/audio` with `SDL3::SDL3`.
  - Runtime WASAPI device enumeration, default device switching, buffer latency, and device-loss recovery on Windows 10/11.

## 6. Linux Findings

- **Verified by Inspection**:
  - `.github/workflows/ci.yml` and `release.yml` already install `libasound2-dev` and `libpulse-dev` when building SDL3 `release-3.2.8` from source, and bundle `libSDL3.so*` into the Linux AppImage.
  - `SDL_HINT_AUDIO_DRIVER` supports `"dummy"` for headless CI/testing when no PipeWire/PulseAudio/ALSA daemon is running.
- **Unverified (Runtime)**:
  - PipeWire vs PulseAudio vs ALSA runtime selection and hot-plug behavior on diverse user distributions (depends on host audio daemon availability at runtime, not just compiled SDL3 drivers).

## 7. Real-Time Safety Assessment

- **Can SDL3 Audio meet ANTERAY's real-time rules?** **Yes, with disciplined usage**:
  - **Setup on main thread**: `SDL_OpenAudioDeviceStream` and all stream/buffer creation happen in `AudioBackend::initialize()` on the main thread (never in the callback).
  - **Zero-allocation callback**: Inside `SDL_AudioStreamCallback`, the backend mixes active voices from a **pre-allocated voice pool** into a fixed stack/pre-allocated `float` scratch buffer and submits via `SDL_PutAudioStreamData()`. Matching `spec` (`SDL_AUDIO_F32`, native sample rate/channels) avoids internal resampler allocations.
  - **Main-thread -> Audio-thread communication**: Use a bounded, lock-free **SPSC command ring buffer** (e.g., play/stop/gain commands) and atomic telemetry counters. Never call `ENG_LOG_*`, Lua, Flecs, `malloc`/`new`, or `std::mutex` inside the callback.
  - **Safe shutdown**: `SDL_DestroyAudioStream(stream)` synchronizes with any running callback before returning, preventing callback use-after-free when tearing down `AudioSystem` or `SdlAudioBackend`.

## 8. Dependency and Distribution Impact

- **Zero new third-party dependencies**: `SDL3::SDL3` is already required by `engine/platform`, `hub`, and `editor`, and is already packaged in Windows `.zip` (`SDL3.dll`) and Linux `.AppImage` (`libSDL3.so*`).
- **CMake**: `engine/audio/CMakeLists.txt` can call `find_package(SDL3 CONFIG REQUIRED)` and link `SDL3::SDL3` as `PRIVATE` (matching `engine/platform/CMakeLists.txt`), keeping `engine/audio` decoupled from `engine/platform` and keeping `<SDL3/SDL_audio.h>` out of public headers.
- **Optional build toggle**: A CMake option (e.g., `ANTERAY_ENABLE_SDL3_AUDIO=ON`) can allow headless-only builds to compile `NullAudioBackend` without SDL3 if ever needed.

## 9. Proposed Architecture (For 13B)

- Keep `engine/audio/include/audio/` completely SDL-free.
- Add `engine/audio/src/sdl3/sdl_audio_backend.{h,cpp}` implementing `AudioBackend` + `createSdlAudioBackend()`.
- `AudioSystem::initialize(config)`:
  - `AudioBackendType::Null` -> `createNullAudioBackend()`.
  - `AudioBackendType::Auto` -> attempt `createSdlAudioBackend()->initialize(config)`; if it fails and `config.allowNullFallback` is true, log warning and fall back to `createNullAudioBackend()`.
  - `AudioBackendType::PlatformDefault` -> attempt `createSdlAudioBackend()->initialize(config)`; fail if unavailable unless `allowNullFallback` is true.
- Keep `NullAudioBackend` as the default for headless CI and unit tests.

## 10. Proposed API Changes (Deferred to 13B, Justified by Inspection)

1. **`AudioCapabilities` additions**:
   - `uint32_t actualBufferFrames{0}`: `SDL_GetAudioDeviceFormat` returns the real driver period `sample_frames`, which may differ from `AudioConfig::bufferFrames`.
   - `bool supportsHotPlug{false}`: distinguish real backends (`true`) from `NullAudioBackend` (`false`).
   - `uint32_t supportedFormatMask{0}`: report supported PCM formats (`Int16`, `Float32`).
2. **`AudioBackend::pollDeviceEvents()` (or platform event bridge)**: needed if `SDL_EVENT_AUDIO_DEVICE_*` events are consumed by `engine/platform` and forwarded, or queried via `AudioSystem`.
3. **Playback Core (13B)**: `AudioBufferHandle` (`SlotMap`), `AudioVoiceHandle`, SPSC command queue, and pre-allocated voice pool.

## 11. Device Loss and Recovery Strategy

- Opening `SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK` lets SDL3 automatically migrate audio output when the OS default device changes.
- On `SDL_EVENT_AUDIO_DEVICE_REMOVED` for an explicitly opened non-default device (or fatal stream error), the backend should transition cleanly to a recoverable state or re-open `SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK` on the main thread without crashing simulation or Conductor.

## 12. Suspend / Resume Semantics

- `AudioBackend::suspend()` calls `SDL_PauseAudioStreamDevice(stream)` — stops invoking the audio callback / hardware consumption while keeping the stream, pre-allocated voice pool, and loaded buffers intact.
- `AudioBackend::resume()` calls `SDL_ResumeAudioStreamDevice(stream)` — resumes audio output seamlessly.
- `AudioSystem::shutdown()` calls `SDL_DestroyAudioStream(stream)` and `SDL_QuitSubSystem(SDL_INIT_AUDIO)`.

## 13. Testing Strategy

- **Headless / CI (No audio hardware)**: Continue running `audio_test` with `NullAudioBackend` and mock `AudioBackend` injection; optionally test `SdlAudioBackend` under `SDL_AUDIO_DRIVER=dummy` in CI.
- **Hardware / Manual (Windows & Linux)**: Dedicated opt-in test/tool verifying device enumeration, default playback, `suspend()`/`resume()`, and hot-unplug recovery on real hardware.

## 14. Performance and Latency Considerations

- Default `AudioConfig::bufferFrames = 512` at `48000 Hz` corresponds to ~`10.67 ms` per period; `SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES` should be set before `SDL_OpenAudioDeviceStream` to request low-latency periods without forcing costly resampling.
- Matching `src_spec` and `dst_spec` to `SDL_AUDIO_F32` at device native sample rate avoids per-callback conversion overhead.

## 15. Risks and Limitations

- `SDL_PutAudioStreamData` inside `SDL_AudioStreamCallback` relies on SDL3's internal stream buffer; if `src_spec` != `dst_spec`, SDL3's resampler may allocate internal scratch buffers on format change. Mitigation: configure stream to match native device rate or lock format at `initialize()`.
- `SDL_InitSubSystem(SDL_INIT_AUDIO)` / `SDL_PollEvent` interaction between `engine/platform` and `engine/audio` must be coordinated so `engine/platform` does not discard `SDL_EVENT_AUDIO_DEVICE_*` silently if `engine/audio` relies on them.
- Windows runtime behavior and Linux PipeWire/ALSA edge cases remain unverified until 13B implementation and multi-platform testing.

## 16. Decision Recommendation

**Recommend adopting SDL3 Audio (`SDL_AudioStream` + `SDL_OpenAudioDeviceStream`) as the Milestone 13B hardware audio backend**, with `NullAudioBackend` preserved for headless CI and fallback.

## 17. Conditions Required Before Implementation

1. Explicit user approval of this proposed ADR (ADR-0022).
2. Confirmation of `AudioCapabilities` extensions (`actualBufferFrames`, `supportsHotPlug`).
3. Agreement on `SDL_INIT_AUDIO` initialization & `SDL_EVENT_AUDIO_DEVICE_*` routing between `engine/platform` and `engine/audio`.
4. Verification of Windows (`clang-cl` / `vcpkg`) build once 13B implementation begins.
