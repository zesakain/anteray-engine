# ANTERAY Audio Test Project (`AudioTest`)

## 1. Purpose
`AudioTest` is the official repository-contained verification project for ANTERAY ENGINE Milestone 13 (13A–13H). It exercises ECS audio components (`AudioListenerComponent`, `AudioSourceComponent`), Lua 5.4 `audio` / `Audio` bindings, Editor Asset Browser/Preview/Mixer/Diagnostics, 3D spatialization, streaming, and physical SDL3 audio output.

- **Required Engine Version:** ANTERAY ENGINE `0.1.0` (Milestone 13H+)
- **Audio Backend:** `SdlAudioBackend` (WASAPI on Windows; PipeWire/PulseAudio/ALSA on Linux), with automatic fallback to `NullAudioBackend` in headless environments (`--headless` or `SDL_AUDIO_DRIVER=dummy`).
- **Supported Audio Formats:** RIFF/WAVE (`.wav`: 8/16/24/32-bit PCM and 32-bit IEEE Float). Compressed formats (OGG, MP3, FLAC) are intentionally unsupported without a codec ADR.

---

## 2. Opening and Running the Project

### Via ANTERAY Hub
1. Build or launch `anteray_hub`.
2. Click **Open Project** and select the `projects/AudioTest` directory (containing `AudioTest.anteray-project`).
3. Launch into ANTERAY Editor; `Scenes/AudioOverview.anteray` opens automatically as the startup scene.

### Via ANTERAY Editor / CLI
Run from the repository root:
```bash
./build/editor/bin/anteray --scene projects/AudioTest/Scenes/AudioOverview.anteray
```
Or open any scene in `projects/AudioTest/Scenes/` via **File -> Open Scene** in ANTERAY Editor.

### Audio Output Setup
- Ensure an OS playback device is active and unmuted (WASAPI on Windows; PipeWire/PulseAudio/ALSA on Linux).
- Do **not** pass `--headless` or `SDL_AUDIO_DRIVER=dummy` when testing physical audio output.
- Open the **Audio** panel in ANTERAY Editor (**Diagnostics** tab) to confirm:
  - `Backend: SDL3 (Physical)`
  - `Sample Rate: 48000 Hz` (or native device rate)
  - Enumerated output devices listed.

---

## 3. Included Scenes & Expected Behavior

| Scene | Purpose | Controls / Interaction | Expected Audible & Debug Behavior |
| :--- | :--- | :--- | :--- |
| `AudioOverview.anteray` | Central overview & transport test | Select `AmbientWindSource`, `SpatialBeaconLeft`, or `MusicSource` in Hierarchy; use Inspector Play/Pause/Stop, Volume, Pitch, Loop, or Editor **Audio** panel Preview. | Ambient wind + left-panned beacon play on Start; active voice count >= 2; Audio Diagnostics shows callbacks incrementing. |
| `SpatialAudio.anteray` | 3D panning, attenuation & Doppler | Press **Play** in Editor; move `SpatialListener` in Inspector or observe `SpatialTest.lua` orbiting beacon. | Clear left/right stereo panning, distance rolloff (Linear, InverseDistance, Exponential), and subtle Doppler pitch shift on orbit. |
| `MixerEffects.anteray` | Hierarchical buses & DSP effects | Press **Play**; open **Audio -> Mixer** tab; create `Music`/`SFX` buses, adjust Gain, Mute, Solo, or attach `LowPass` / `HighPass`. | Muting/soloing or sweeping `LowPass` cutoff (e.g. 400 Hz) audibly filters playback; cycle routing attempts are rejected with an error message. |
| `Streaming.anteray` | Long-form playback & telemetry | Press **Play**; inspect **Audio -> Diagnostics** tab. | Smooth playback of `theme_48k_stereo.wav`; `Dropped Cmds: 0`; no audible clicks or underruns. |
| `MultipleVoices.anteray` | Concurrent multi-voice mixing (48 kHz + 44.1 kHz) | Press **Play**; inspect **Audio -> Diagnostics** active voice list. | Simultaneous playback of 4 spatial sources including 44.1 kHz -> 48 kHz resampling; `Active Voices: 4`. |
| `LuaAudio.anteray` | Lua 5.4 `audio` API & event callbacks | Press **Play**; `AudioTest.lua` preloads, sets listener, plays, and orbits a voice via `audio.set_spatial`. | Audible oscillating spatial beacon driven from Lua `on_update`; clean voice stop on PIE **Stop**. |

---

## 4. Asset Origins & Licenses
All `.wav` files under `projects/AudioTest/Assets/Audio/` are **100% original synthetic waveforms** generated deterministically by `tools/generate_audio_test_assets.py` (ANTERAY ENGINE repository, same license as the repository):
- `sfx/click_48k_mono.wav` (48 kHz, mono, 0.15 s)
- `sfx/explosion_44k_mono.wav` (44.1 kHz, mono, 0.60 s)
- `music/theme_48k_stereo.wav` (48 kHz, stereo, 6.00 s)
- `ambient/wind_loop_48k_mono.wav` (48 kHz, mono, 2.00 s, phase-aligned loop)
- `spatial/beacon_48k_mono.wav` (48 kHz, mono, 1.00 s)
- `test-signals/sine_440hz_48k_mono.wav` (48 kHz, mono, 1.00 s)
- `test-signals/sine_1000hz_44k_mono.wav` (44.1 kHz, mono, 1.00 s)

---

## 5. Troubleshooting
- **No sound heard:** Check **Audio -> Diagnostics**. If `Backend: Null (Headless)`, SDL3 could not open an OS audio device (check PulseAudio/PipeWire service on Linux or default playback device on Windows).
- **Clip fails to play:** Verify working directory is the repository root (or project root is set) and the file is a valid `.wav`.

---

## 6. Manual Hardware Validation Checklist
- [ ] Open `projects/AudioTest` in ANTERAY Hub and launch Editor.
- [ ] Confirm `Audio -> Diagnostics` shows `SDL3 (Physical)` and lists your output device.
- [ ] Preview `theme_48k_stereo.wav` in `Audio -> Assets & Preview` (Play / Pause / Resume / Stop).
- [ ] Press Play on `AudioOverview.anteray` and hear ambient wind + left beacon.
- [ ] Press Play on `SpatialAudio.anteray` and hear stereo panning + Doppler orbit.
- [ ] Press Play on `MixerEffects.anteray`, add a `LowPass` effect, and hear live filtering.
- [ ] Press Stop and confirm `Active Voices` returns to `0`.
