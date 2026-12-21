-- AudioTest.lua
-- Demonstrates Lua-driven playback, pause/resume, stop, pitch/volume, looping,
-- spatial parameters, and control-thread event callbacks.

local state = {
    initialized = false,
    elapsed = 0.0,
    voice = nil,
    startedCount = 0,
    finishedCount = 0,
    stoppedCount = 0,
    errorCount = 0
}

function on_audio_started(v)
    state.startedCount = state.startedCount + 1
end

function on_audio_finished(v)
    state.finishedCount = state.finishedCount + 1
end

function on_audio_stopped(v)
    state.stoppedCount = state.stoppedCount + 1
end

function on_audio_error(v, err)
    state.errorCount = state.errorCount + 1
end

function on_init(entity)
    if state.initialized then
        return
    end
    state.initialized = true
    audio.preload("projects/AudioTest/Assets/Audio/sfx/click_48k_mono.wav")
    audio.preload("projects/AudioTest/Assets/Audio/spatial/beacon_48k_mono.wav")
    audio.set_listener(Vec3(0.0, 1.5, 0.0), Vec3(0.0, 0.0, -1.0), Vec3(0.0, 1.0, 0.0))
    state.voice = audio.play("projects/AudioTest/Assets/Audio/spatial/beacon_48k_mono.wav", 0.75, 1.0, true)
end

function on_update(entity, dt)
    state.elapsed = state.elapsed + dt
    if state.voice ~= nil and audio.is_playing(state.voice) then
        local x = math.sin(state.elapsed * 1.5) * 6.0
        audio.set_spatial(state.voice, Vec3(x, 1.5, -4.0), Vec3(math.cos(state.elapsed * 1.5) * 9.0, 0.0, 0.0))
    end
end
