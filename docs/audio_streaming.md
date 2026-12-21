# ANTERAY Audio Streaming & Resource Management (Milestone 13E)

## 1. Supported Formats & Decoder Architecture

- **Public Interface**: `AudioDecoder` (`engine/audio/include/audio/audio_decoder.h`) exposes incremental frame-based decoding (`openFile`, `openMemory`, `readFrames`, `seekFrame`, `getMetadata`, `isOpen`, `isEndOfStream`, `close`) producing canonical interleaved **Float32** PCM.
- **Built-in WAV Decoder**: `createWavDecoder()` implements zero-dependency RIFF/WAVE parsing supporting **8/16/24/32-bit integer PCM** and **32-bit IEEE Float**, arbitrary chunk skipping (`JUNK`, `LIST`, `bext`), and frame-accurate `seekFrame()`.
- **Compressed Formats (OGG Vorbis, FLAC, MP3)**: Per **ADR-0006** (no unapproved third-party dependencies), no external decoder library is bundled. `createDecoderForFile()` returns `ErrorCode::NotSupported` for `.ogg`, `.flac`, `.mp3`, and unknown extensions until a dedicated codec ADR is approved.

## 2. Preloaded vs. Streaming Resources

- **Preloaded (`AudioResourceMode::Preloaded`)**:
  - `AudioSystem::loadClipFromFile(filePath)` decodes the entire asset on the control thread, registers an `AudioClipHandle`, and caches it by path.
  - Subsequent `loadClipFromFile()` calls for the same path reuse the cached handle (`cacheHits++`).
  - Best for short SFX with low latency and repeated simultaneous triggers.
- **Streaming (`AudioResourceMode::Streaming`)**:
  - `AudioSystem::createStream(const AudioStreamDesc& desc)` opens an `AudioDecoder`, allocates a bounded SPSC `AudioSampleRingBuffer` (`bufferFrames`, default 16384 frames), and prefills it before returning `AudioStreamHandle`.
  - Best for music, ambience, and large assets without loading the entire file into RAM.

## 3. Ring Buffer & Real-Time Safety

- `AudioSampleRingBuffer` (`engine/audio/src/audio_ring_buffer.h`) is a preallocated, lock-free **Single-Producer Single-Consumer (SPSC)** ring buffer using `std::atomic<uint64_t>` read/write cursors with acquire/release ordering.
- **Producer** (either `JobSystem` worker or `AudioSystem::update()` on the main thread when no `JobSystem` is bound) writes decoded Float32 frames into `AudioSampleRingBuffer`.
- **Consumer** (audio callback in `AudioMixer`) reads frames without locking, allocating, or performing I/O.
- **Underrun Handling**: If fewer frames are available than requested, `AudioSampleRingBuffer::readFrames()` zeroes the remaining output buffer (safe silence fallback) and increments `underrunCount` atomically.

## 4. Background Decoding & Thread Ownership

- `AudioSystem::bindJobSystem(JobSystem* jobSystem)` binds the engine's existing `JobSystem` (no ad-hoc `std::thread` creation).
- During `AudioSystem::update()`, any active stream whose buffered frames drop below `refillThresholdFrames` and does not already have an in-flight decode job submits a bounded decode job to `JobSystem`.
- If `jobSystem == nullptr`, `AudioSystem::update()` refills synchronously on the calling thread in bounded chunks.
- **Cancellation, Seek & Reclamation**:
  - `AudioSystem::destroyStream(handle)` sets `cancelRequested = true` and `state = AudioResourceState::Cancelled`, stops any voice referencing the stream, and defers slot reclamation until both `jobInFlight == false` and active voice references drop to zero.
  - Voice reference counts (`activeVoiceRefCount`) are only decremented after the audio thread acknowledges `StopVoice` or natural completion via `VoiceState::Retired` (preventing premature destruction while the callback still holds clip/ring-buffer pointers).
  - `AudioSystem::seekStream(handle, frameIndex)` waits for any in-flight decode job, increments `seekEpoch`, seeks the decoder, and signals `AudioSampleRingBuffer::requestConsumerFlushToWriteCursor()` so only the consumer advances `readFrame_` on the audio thread (preserving strict SPSC ownership).
  - `AudioSystem::bindJobSystem()` waits for and reclaims all active stream jobs on the previous `JobSystem` before rebinding or unbinding.
  - Streaming voices perform bounded fractional linear resampling using `metadata.sampleRateHz`, `pitch`, and `dopplerPitchScale`.
  - `WavAudioDecoder` and `AudioClip::createFromPcm()` sanitize non-finite (`NaN`/`Inf`) and denormal Float32 samples, and `AudioMixer` IIR filters guard against non-finite filter state.

## 5. Resource Lifecycle & Memory Budget

- Explicit states (`AudioResourceState`): `Unloaded`, `Loading`, `Ready`, `Failed`, `Cancelled`.
- **Memory Budget & LRU Eviction**:
  - `AudioSystem::setResourceMemoryBudget(size_t budgetBytes)` sets the combined memory budget (default 64 MiB).
  - `AudioSystem::getCacheStats()` reports `loadedClipCount`, `activeStreamCount`, `usedClipBytes`, `usedStreamBufferBytes`, `budgetBytes`, `evictionCount`, `cacheHits`, and `cacheMisses`.
  - When loading a new preloaded clip exceeds `budgetBytes`, `AudioSystem` evicts the least-recently-used cached clips **whose `activeVoiceRefCount == 0`**. Clips actively referenced by playing voices are never evicted prematurely.

## 6. Error Handling & Packaging Notes

- Missing files, corrupted headers, invalid channel counts/sample rates, and unsupported formats return `Result` errors (`ErrorCode::NotFound`, `ErrorCode::InvalidArgument`, `ErrorCode::NotSupported`) without crashing.
- **Windows & Linux Packaging**: Because WAV decoding and `AudioSampleRingBuffer` are 100% self-contained C++20 and background decoding uses `eng::JobSystem`, Milestone 13E adds **zero** new external DLLs or shared libraries beyond existing SDL3.
