# ANTERAY Audio Mixer (Milestone 13D)

This document specifies the multi-bus Audio Mixer, routing hierarchy, mute/solo semantics, and real-time-safe DSP effects implemented in **Milestone 13D**.

## 1. Bus Hierarchy & Routing

- **Capacity**: Fixed `kMaxAudioBuses = 32` pre-allocated slots (`AudioBusHandle` generational handles).
- **Master Bus**: Index `0` is always the built-in Master bus (`getMasterBus()`), cannot be destroyed, and has no parent.
- **User Buses**: `createBus(name, parent)` creates a sub-bus routed to `parent` (defaults to Master).
- **Cycle Prevention**: `setBusParent(bus, parent)` walks ancestors from `parent` to Master and rejects any cycle or self-parenting with `ErrorCode::InvalidArgument`.
- **Safe Bus Removal**: `destroyBus(bus)` reroutes any child buses and active voices to the destroyed bus's parent (or Master), clears effect slots, increments generation, and syncs the audio thread.

## 2. Gain Hierarchy & Solo/Mute Semantics

- **Gain Order (No Double Application)**:
  $$\text{output} = \text{clamp}\left(\sum_{\text{voices}} \text{voiceSample} \cdot \text{voiceGain} \cdot \text{spatialGain}_{L/R} \xrightarrow{\text{child effects + gain}} \dots \xrightarrow{\text{Master effects + masterGain}}, -1, 1\right)$$
  `masterVolume` is stored on the Master bus (`busMeta[0].gain`) so it is applied **once** at the Master stage.
- **Mute & Solo**:
  - Computed on the main thread in `syncBusesToAudioThread()`.
  - If any non-Master bus has `solo == true`, a sub-bus is audible iff `!muted && active` and it lies on a solo path (itself, an ancestor, or a descendant is soloed). Master remains audible unless explicitly muted/deactivated.

## 3. DSP Effects (`audio_effect.h`)

- Each bus supports up to `kMaxEffectsPerBus = 4` pre-allocated effect slots (`Gain`, `LowPass`, `HighPass`).
- **LowPass**: 1-pole IIR $y[n] = y[n-1] + \alpha_{\text{lp}}(x[n] - y[n-1])$, $\alpha_{\text{lp}} = \frac{\Delta t}{RC + \Delta t}$.
- **HighPass**: 1-pole IIR $y[n] = \alpha_{\text{hp}}(y[n-1] + x[n] - x[n-1])$, $\alpha_{\text{hp}} = \frac{RC}{RC + \Delta t}$.
- Stateful per-channel (`z1[2]`, `x1[2]`) filter memory lives inside `MixBusEffectSlot` (zero heap allocation, zero virtual dispatch).

## 4. Thread Ownership & Real-Time Safety

- `AudioCommandQueue<512>` preserves its Single-Producer (main thread) / Single-Consumer (audio thread) topology.
- Mixing processes in bounded chunks (`<= kMaxMixChunkFrames = 512`) using pre-allocated `MixBusState::stereoBuffer` arrays in leaf-to-root `depth` order (`maxDepth..1 -> Master 0`).
