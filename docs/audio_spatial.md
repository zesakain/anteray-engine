# ANTERAY Spatial Audio Model (Milestone 13C)

This document specifies the 3D spatial audio mathematics, transform snapshot integration, and real-time safety guarantees implemented in **Milestone 13C** (`engine/audio/include/audio/audio_spatial.h` and `engine/audio/src/audio_spatial.cpp`).

## 1. Audio Listener & Transform Convention

- **Single Active Listener**: `AudioSystem::setListener(const AudioListener&)` maintains one authoritative 3D listener.
- **Coordinate System**: Matches ANTERAY's right-handed world space (`-Z` forward, `+Y` up, `+X` right).
- `AudioListener::fromTransform(transform, velocity)` extracts normalized `forward = transform.rotation.rotate({0, 0, -1})` and `up = transform.rotation.rotate({0, 1, 0})`.

## 2. Distance Attenuation Models

Let $d = \max(0, \text{distance})$, $d_{\text{ref}} = \max(10^{-4}, \text{refDistance})$, $d_{\text{max}} = \max(d_{\text{ref}}, \text{maxDistance})$, and $r = \max(0, \text{rolloff})$.

- For $d \le d_{\text{ref}}$ or $r = 0$: gain $= 1.0$.
- For $d \ge d_{\text{max}}$: gain $= 0.0$.
- **Linear**: $\text{clamp}\left(1 - r \cdot \frac{d - d_{\text{ref}}}{d_{\text{max}} - d_{\text{ref}}}, 0, 1\right)$
- **InverseDistance**: $\text{clamp}\left(\frac{d_{\text{ref}}}{d_{\text{ref}} + r \cdot (d - d_{\text{ref}})}, 0, 1\right)$
- **Exponential**: $\text{clamp}\left(\left(\frac{d}{d_{\text{ref}}}\right)^{-r}, 0, 1\right)$

All inputs are guarded against `NaN`/`Inf` and division by zero.

## 3. Equal-Power Stereo Panning

- Computes $\vec{r} = \text{normalize}(\vec{f} \times \vec{u})$ and $\text{pan} = \text{clamp}(\vec{d} \cdot \vec{r}, -1, 1)$, where $\vec{d}$ is the unit vector from listener to source ($\text{pan} = 0$ at zero distance).
- Equal-power law ($\theta = (\text{pan} + 1) \cdot \frac{\pi}{4}$):
  - $g_L = \cos(\theta)$, $g_R = \sin(\theta)$
  - Preserves constant acoustic power ($g_L^2 + g_R^2 = 1.0$) with no center dip or phase cancellation.
- Note: HRTF is **not** claimed or implemented in 13C.

## 4. Doppler Effect (Radial Velocity Only)

Let $\vec{d} = \text{normalize}(\vec{p}_{\text{source}} - \vec{p}_{\text{listener}})$ (unit vector from listener to source), $c = \max(1.0, \text{speedOfSound})$, and $k = \text{clamp}(\text{dopplerFactor}, 0, 4)$:

- $v_{L,\text{radial}} = (\vec{v}_{\text{listener}} \cdot \vec{d}) \cdot k$ (positive when listener moves toward source)
- $v_{S,\text{radial}} = (\vec{v}_{\text{source}} \cdot \vec{d}) \cdot k$ (positive when source moves away from listener)
- $\text{pitchScale} = \text{clamp}\left(\frac{\max(0.25 c,\, c + v_{L,\text{radial}})}{\max(0.25 c,\, c + v_{S,\text{radial}})}, 0.25, 4.0\right)$

Perpendicular motion yields zero radial velocity and `pitchScale == 1.0`.

## 5. Transform Snapshot Integration (No ECS in Callback)

- `AudioSource::syncFromTransform(worldTransform, velocity)` snapshots spatial coordinates on the **main thread**, evaluates `evaluateSpatialAudio()`, and pushes `(leftGain, rightGain, dopplerPitchScale)` over the lock-free SPSC `AudioCommandQueue` (`AudioCommandType::SetVoiceSpatial`).
- The audio callback never queries Flecs ECS, never accesses `World`, and never allocates memory.
