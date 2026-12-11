-- MixerTest.lua
-- Plays clips routed to Master/SFX/Ambient/Music buses for live mixer & effect inspection.

local started = false

function on_init(entity)
    if started then
        return
    end
    started = true
    audio.preload("projects/AudioTest/Assets/Audio/music/theme_48k_stereo.wav")
    audio.preload("projects/AudioTest/Assets/Audio/ambient/wind_loop_48k_mono.wav")
    audio.play("projects/AudioTest/Assets/Audio/music/theme_48k_stereo.wav", 0.65, 1.0, true)
    audio.play("projects/AudioTest/Assets/Audio/ambient/wind_loop_48k_mono.wav", 0.45, 1.0, true)
end

function on_update(entity, dt)
end
