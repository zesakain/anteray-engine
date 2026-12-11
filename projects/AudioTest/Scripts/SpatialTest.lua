-- SpatialTest.lua
-- Orbits a spatial beacon around the listener to demonstrate left/right panning,
-- distance attenuation, and radial Doppler pitch shift.

local t = 0.0
local beaconVoice = nil

function on_init(entity)
    audio.preload("projects/AudioTest/Assets/Audio/spatial/beacon_48k_mono.wav")
    audio.set_listener(Vec3(0.0, 1.5, 0.0), Vec3(0.0, 0.0, -1.0), Vec3(0.0, 1.0, 0.0))
    beaconVoice = audio.play("projects/AudioTest/Assets/Audio/spatial/beacon_48k_mono.wav", 0.85, 1.0, true)
end

function on_update(entity, dt)
    t = t + dt
    if beaconVoice ~= nil and audio.is_playing(beaconVoice) then
        local radius = 8.0
        local x = math.cos(t * 0.8) * radius
        local z = math.sin(t * 0.8) * radius - 4.0
        local vx = -math.sin(t * 0.8) * radius * 0.8
        local vz = math.cos(t * 0.8) * radius * 0.8
        audio.set_spatial(beaconVoice, Vec3(x, 1.5, z), Vec3(vx, 0.0, vz), 1.0, 35.0, 1.0)
    end
end
