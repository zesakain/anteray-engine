-- StreamingTest.lua
-- Drives long-form music playback for streaming & underrun telemetry inspection.

local started = false

function on_init(entity)
    if started then
        return
    end
    started = true
    audio.preload("projects/AudioTest/Assets/Audio/music/theme_48k_stereo.wav")
    audio.play("projects/AudioTest/Assets/Audio/music/theme_48k_stereo.wav", 0.75, 1.0, true)
end

function on_update(entity, dt)
end
