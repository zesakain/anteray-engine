# ANTERAY Audio Playback Core (Milestone 13B)

This document supplements [audio_architecture.md](audio_architecture.md) with the implemented Milestone 13B playback architecture.

## 1. SDL3 Hardware Backend (`engine/audio/src/sdl3/`)

- **Subsystem Ownership**: `SdlAudioBackend::initialize()` calls `SDL_InitSubSystem(SDL_INIT_AUDIO)` and `shutdown()` calls `SDL_QuitSubSystem(SDL_INIT_AUDIO)` only if it initialized the subsystem. Video/input subsystems in `engine/platform` remain untouched.
- **Canonical Format**: Mixing operates in `Float32` interleaved PCM (`SDL_AUDIO_F32`). Hardware capabilities (`actualBufferFrames`, `nativeSampleRateHz`, `nativeChannels`) are queried via `SDL_GetAudioDeviceFormat()`.
- **Device Loss & Recovery**: `pollDeviceEvents()` uses `SDL_PeepEvents` on `[SDL_EVENT_AUDIO_DEVICE_ADDED, SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED]` so platform video/input events are never consumed. If the active device is removed or changes format, the backend closes the stream and reopens `SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK`.
- **Safe Shutdown**: `SDL_DestroyAudioStream()` acquires SDL3's internal stream lock and waits for any active `streamCallback` to finish before returning.

## 2. AudioClip Data & Ownership (`audio_clip.h`)

- Accepts decoded `Float32` or `Int16` PCM (`AudioClipDesc`), validates bounds (`sampleRateHz` in `[8000, 192000]`, `channels` in `[1, 8]`, `frameCount > 0`), computes `durationSeconds`, and normalizes to canonical `Float32`.
- Registered in `AudioSystem`'s `SlotMap<AudioClipSlot>` (`kMaxClipCapacity = 256`).
- **Mid-Playback Destruction Safety**: Each slot tracks `std::atomic<uint32_t> activeVoiceRefCount`. Calling `destroyClip()` while voices are active marks `pendingDestroy = true` (invalidating new `playClip()` lookups) and defers erasure until `activeVoiceRefCount == 0` in `AudioSystem::update()` or `shutdown()`.

## 3. AudioSource & Voice Pool (`audio_source.h`, `audio_voice.h`)

- `AudioSource` is a non-copyable playback controller owning at most **one** active `AudioVoiceHandle` at a time.
  - Repeated `play()` stops the previous voice before allocating a new one.
  - `setClip()` while playing/paused stops the active voice first.
  - `~AudioSource()` stops any active voice cleanly.
- Voice capacity is bounded (`config.maxVoices`). Exhaustion returns `ErrorCode::OutOfMemory` (no silent voice stealing).

## 4. Bounded SPSC Command Queue & Mixing (`audio_command_queue.h`, `audio_mixer.cpp`)

- `AudioCommandQueue<512>` is a pre-allocated lock-free SPSC ring buffer (`head_`, `tail_` with `acquire`/`release` ordering). Overflow returns `ErrorCode::OutOfMemory` and increments `droppedCount_`.
- `mixAudioBlock()` drains up to `256` commands per callback, sums active voices with linear pitch interpolation and `voiceGain * masterGain`, wraps looping cursors, marks completed one-shot voices `VoiceState::Stopping`, and clamps final samples to `[-1.0F, 1.0F]`.
- The engine mixer performs no heap allocations, mutex operations, I/O, logging, or ECS/Lua calls. SDL3 stream submission is outside that guarantee: its internal queue can lock or allocate. The mixer runs at the stream input rate; SDL3 converts to the device rate.
