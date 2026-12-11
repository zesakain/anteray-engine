/// @file scene_serializer.cpp
/// @brief High-reliability transactional serializer and deserializer implementation for .hikari
/// files.

#include "framework/scene_serializer.h"

#include "core/json.h"
#include "core/log.h"
#include "framework/audio_components.h"
#include "framework/character_animation.h"
#include "framework/character_components.h"
#include "framework/third_person_camera.h"
#include "physics/physics_components.h"
#include "render/camera_component.h"
#include "render/graphics_settings_serializer.h"
#include "render/irradiance_probe.h"
#include "render/light_components.h"
#include "render/mesh_component.h"
#include "render/post_process_types.h"
#include "script/script_components.h"
#include "world/components.h"
#include "world/hierarchy_systems.h"

#include <cmath>
#include <fstream>
#include <sstream>
#include <unordered_set>

namespace eng::framework {

namespace {

// In-memory staged entity representation for validation before mutating World
struct StagedTransform {
    Vec3 position{Vec3::zero()};
    Quat rotation{Quat::identity()};
    Vec3 scale{Vec3::one()};
    bool present{false};
};

struct StagedRigidBody {
    physics::MotionType motionType{physics::MotionType::Dynamic};
    uint16_t collisionLayer{physics::CollisionLayer::kMoving};
    bool present{false};
};

struct StagedCollider {
    physics::ColliderDesc desc{};
    bool present{false};
};

struct StagedScript {
    std::string scriptName;
    bool enabled{true};
    float updateInterval{0.0F};
    bool present{false};
};

struct StagedMesh {
    std::string assetPath;
    uint32_t submeshIndex{0};
    bool visible{true};
    bool castShadows{true};
    bool present{false};
};

struct StagedDirectionalLight {
    render::DirectionalLightComponent light{};
    bool present{false};
};

struct StagedPointLight {
    render::PointLightComponent light{};
    bool present{false};
};

struct StagedSpotLight {
    render::SpotLightComponent light{};
    bool present{false};
};

struct StagedCamera {
    render::CameraComponent camera{};
    bool present{false};
};

struct StagedPostProcess {
    render::PostProcessSettings settings{};
    bool present{false};
};

struct StagedIrradianceProbe {
    render::IrradianceProbeComponent probe{};
    bool present{false};
};

struct StagedCharacterConfig {
    CharacterConfigComponent config{};
    bool present{false};
};

struct StagedCharacterState {
    CharacterStateComponent state{};
    bool present{false};
};

struct StagedThirdPersonCamera {
    ThirdPersonCameraComponent cam{};
    bool present{false};
};

struct StagedCharacterAnimation {
    CharacterAnimationComponent anim{};
    bool present{false};
};

struct StagedAudioListener {
    AudioListenerComponent listener{};
    bool present{false};
};

struct StagedAudioSource {
    AudioSourceComponent source{};
    bool present{false};
};

struct StagedEntity {
    uint64_t stableId{0};
    uint64_t parentStableId{0};
    std::string name;
    StagedTransform transform{};
    StagedRigidBody rigidBody{};
    StagedCollider collider{};
    StagedScript script{};
    StagedMesh mesh{};
    StagedDirectionalLight directionalLight{};
    StagedPointLight pointLight{};
    StagedSpotLight spotLight{};
    StagedCamera camera{};
    StagedPostProcess postProcess{};
    StagedIrradianceProbe irradianceProbe{};
    bool hasCharacterTag{false};
    bool hasPlayerControlledTag{false};
    StagedCharacterConfig characterConfig{};
    StagedCharacterState characterState{};
    StagedThirdPersonCamera thirdPersonCamera{};
    StagedCharacterAnimation characterAnimation{};
    StagedAudioListener audioListener{};
    StagedAudioSource audioSource{};
};

const char* motionTypeToString(physics::MotionType type) noexcept {
    switch (type) {
    case physics::MotionType::Static:
        return "Static";
    case physics::MotionType::Kinematic:
        return "Kinematic";
    case physics::MotionType::Dynamic:
        return "Dynamic";
    default:
        return "Dynamic";
    }
}

std::optional<physics::MotionType> stringToMotionType(std::string_view str) noexcept {
    if (str == "Static" || str == "static") {
        return physics::MotionType::Static;
    }
    if (str == "Kinematic" || str == "kinematic") {
        return physics::MotionType::Kinematic;
    }
    if (str == "Dynamic" || str == "dynamic") {
        return physics::MotionType::Dynamic;
    }
    return std::nullopt;
}

const char* colliderTypeToString(physics::ColliderType type) noexcept {
    switch (type) {
    case physics::ColliderType::Box:
        return "Box";
    case physics::ColliderType::Sphere:
        return "Sphere";
    case physics::ColliderType::Capsule:
        return "Capsule";
    default:
        return "Box";
    }
}

std::optional<physics::ColliderType> stringToColliderType(std::string_view str) noexcept {
    if (str == "Box" || str == "box") {
        return physics::ColliderType::Box;
    }
    if (str == "Sphere" || str == "sphere") {
        return physics::ColliderType::Sphere;
    }
    if (str == "Capsule" || str == "capsule") {
        return physics::ColliderType::Capsule;
    }
    return std::nullopt;
}

core::JsonValue vec3ToJson(const Vec3& v) {
    core::JsonValue arr = core::JsonValue::makeArray();
    arr.pushBack(v.x);
    arr.pushBack(v.y);
    arr.pushBack(v.z);
    return arr;
}

core::JsonValue quatToJson(const Quat& q) {
    core::JsonValue arr = core::JsonValue::makeArray();
    arr.pushBack(q.x);
    arr.pushBack(q.y);
    arr.pushBack(q.z);
    arr.pushBack(q.w);
    return arr;
}

std::optional<Vec3> jsonToVec3(const core::JsonValue& val) {
    if (!val.isArray() || val.size() < 3) {
        return std::nullopt;
    }
    return Vec3(val[0].asFloat(), val[1].asFloat(), val[2].asFloat());
}

std::optional<Vec3> jsonToVec3(const core::JsonValue* val) {
    return (val != nullptr) ? jsonToVec3(*val) : std::nullopt;
}

std::optional<Quat> jsonToQuat(const core::JsonValue& val) {
    if (!val.isArray() || val.size() < 4) {
        return std::nullopt;
    }
    float x = val[0].asFloat();
    float y = val[1].asFloat();
    float z = val[2].asFloat();
    float w = val[3].asFloat();
    float lenSq = x * x + y * y + z * z + w * w;
    if (lenSq < 1e-8F) {
        return Quat::identity();
    }
    return Quat(x, y, z, w).normalized();
}

std::optional<Quat> jsonToQuat(const core::JsonValue* val) {
    return (val != nullptr) ? jsonToQuat(*val) : std::nullopt;
}

const char* toneMapOpToString(render::ToneMapOperator op) noexcept {
    switch (op) {
    case render::ToneMapOperator::AgX:
        return "AgX";
    case render::ToneMapOperator::AcesFitted:
        return "ACES";
    case render::ToneMapOperator::FilmicReinhard:
        return "Reinhard";
    case render::ToneMapOperator::Neutral:
        return "Neutral";
    case render::ToneMapOperator::Bypass:
        return "Bypass";
    default:
        return "AgX";
    }
}

std::optional<render::ToneMapOperator> stringToToneMapOp(std::string_view str) noexcept {
    if (str == "AgX" || str == "agx") {
        return render::ToneMapOperator::AgX;
    }
    if (str == "ACES" || str == "AcesFitted" || str == "aces") {
        return render::ToneMapOperator::AcesFitted;
    }
    if (str == "Reinhard" || str == "FilmicReinhard" || str == "reinhard") {
        return render::ToneMapOperator::FilmicReinhard;
    }
    if (str == "Neutral" || str == "neutral") {
        return render::ToneMapOperator::Neutral;
    }
    if (str == "Bypass" || str == "bypass") {
        return render::ToneMapOperator::Bypass;
    }
    return std::nullopt;
}

core::JsonValue postProcessToJson(const render::PostProcessSettings& pp) {
    core::JsonValue obj = core::JsonValue::makeObject();
    obj.set("enabled", pp.enabled);
    obj.set("exposure", pp.exposure);
    obj.set("toneMapOp", toneMapOpToString(pp.toneMapOp));
    obj.set("reinhardWhitePoint", pp.reinhardWhitePoint);
    obj.set("autoExposureEnabled", pp.autoExposureEnabled);
    obj.set("autoExposureMinEv", pp.autoExposureMinEv);
    obj.set("autoExposureMaxEv", pp.autoExposureMaxEv);
    obj.set("autoExposureSpeedUp", pp.autoExposureSpeedUp);
    obj.set("autoExposureSpeedDown", pp.autoExposureSpeedDown);
    obj.set("exposureCompensation", pp.exposureCompensation);
    obj.set("bloomEnabled", pp.bloomEnabled);
    obj.set("bloomThreshold", pp.bloomThreshold);
    obj.set("bloomKnee", pp.bloomKnee);
    obj.set("bloomIntensity", pp.bloomIntensity);
    obj.set("bloomFilterRadius", pp.bloomFilterRadius);
    obj.set("dofEnabled", pp.dofEnabled);
    obj.set("dofFocusDistance", pp.dofFocusDistance);
    obj.set("dofFocalLength", pp.dofFocalLength);
    obj.set("dofAperture", pp.dofAperture);
    obj.set("dofMaxBlurRadius", pp.dofMaxBlurRadius);
    obj.set("motionBlurEnabled", pp.motionBlurEnabled);
    obj.set("motionBlurIntensity", pp.motionBlurIntensity);
    obj.set("motionBlurSamples", static_cast<int>(pp.motionBlurSamples));
    obj.set("whiteBalance", pp.whiteBalance);
    obj.set("contrast", pp.contrast);
    obj.set("saturation", pp.saturation);
    obj.set("lutEnabled", pp.lutEnabled);
    obj.set("lutIntensity", pp.lutIntensity);
    obj.set("lutFilePath", pp.lutFilePath);
    obj.set("vignetteEnabled", pp.vignetteEnabled);
    obj.set("vignetteIntensity", pp.vignetteIntensity);
    obj.set("vignetteSmoothness", pp.vignetteSmoothness);
    obj.set("vignetteRoundness", pp.vignetteRoundness);
    obj.set("filmGrainEnabled", pp.filmGrainEnabled);
    obj.set("filmGrainIntensity", pp.filmGrainIntensity);
    return obj;
}

render::PostProcessSettings jsonToPostProcess(const core::JsonValue& obj) {
    render::PostProcessSettings pp{};
    pp.enabled = obj.getBool("enabled", pp.enabled);
    pp.exposure = obj.getFloat("exposure", pp.exposure);
    std::string_view opStr = obj.getString("toneMapOp", "AgX");
    if (auto opOpt = stringToToneMapOp(opStr)) {
        pp.toneMapOp = *opOpt;
    }
    pp.reinhardWhitePoint = obj.getFloat("reinhardWhitePoint", pp.reinhardWhitePoint);
    pp.autoExposureEnabled = obj.getBool("autoExposureEnabled", pp.autoExposureEnabled);
    pp.autoExposureMinEv = obj.getFloat("autoExposureMinEv", pp.autoExposureMinEv);
    pp.autoExposureMaxEv = obj.getFloat("autoExposureMaxEv", pp.autoExposureMaxEv);
    pp.autoExposureSpeedUp = obj.getFloat("autoExposureSpeedUp", pp.autoExposureSpeedUp);
    pp.autoExposureSpeedDown = obj.getFloat("autoExposureSpeedDown", pp.autoExposureSpeedDown);
    pp.exposureCompensation = obj.getFloat("exposureCompensation", pp.exposureCompensation);
    pp.bloomEnabled = obj.getBool("bloomEnabled", pp.bloomEnabled);
    pp.bloomThreshold = obj.getFloat("bloomThreshold", pp.bloomThreshold);
    pp.bloomKnee = obj.getFloat("bloomKnee", pp.bloomKnee);
    pp.bloomIntensity = obj.getFloat("bloomIntensity", pp.bloomIntensity);
    pp.bloomFilterRadius = obj.getFloat("bloomFilterRadius", pp.bloomFilterRadius);
    pp.dofEnabled = obj.getBool("dofEnabled", pp.dofEnabled);
    pp.dofFocusDistance = obj.getFloat("dofFocusDistance", pp.dofFocusDistance);
    pp.dofFocalLength = obj.getFloat("dofFocalLength", pp.dofFocalLength);
    pp.dofAperture = obj.getFloat("dofAperture", pp.dofAperture);
    pp.dofMaxBlurRadius = obj.getFloat("dofMaxBlurRadius", pp.dofMaxBlurRadius);
    pp.motionBlurEnabled = obj.getBool("motionBlurEnabled", pp.motionBlurEnabled);
    pp.motionBlurIntensity = obj.getFloat("motionBlurIntensity", pp.motionBlurIntensity);
    pp.motionBlurSamples = static_cast<uint32_t>(
        std::max(1, obj.getInt("motionBlurSamples", static_cast<int>(pp.motionBlurSamples))));
    pp.whiteBalance = obj.getFloat("whiteBalance", pp.whiteBalance);
    pp.contrast = obj.getFloat("contrast", pp.contrast);
    pp.saturation = obj.getFloat("saturation", pp.saturation);
    pp.lutEnabled = obj.getBool("lutEnabled", pp.lutEnabled);
    pp.lutIntensity = obj.getFloat("lutIntensity", pp.lutIntensity);
    if (obj.contains("lutFilePath")) {
        pp.lutFilePath = std::string(obj.getString("lutFilePath", pp.lutFilePath));
    }
    pp.vignetteEnabled = obj.getBool("vignetteEnabled", pp.vignetteEnabled);
    pp.vignetteIntensity = obj.getFloat("vignetteIntensity", pp.vignetteIntensity);
    pp.vignetteSmoothness = obj.getFloat("vignetteSmoothness", pp.vignetteSmoothness);
    pp.vignetteRoundness = obj.getFloat("vignetteRoundness", pp.vignetteRoundness);
    pp.filmGrainEnabled = obj.getBool("filmGrainEnabled", pp.filmGrainEnabled);
    pp.filmGrainIntensity = obj.getFloat("filmGrainIntensity", pp.filmGrainIntensity);
    return pp;
}

} // namespace

Result<std::string> SceneSerializer::serializeToString(
    world::World& world, const SceneMetadata& metadata, const SerializationOptions& options,
    const std::optional<render::PostProcessSettings>& postProcess,
    const std::optional<Vec3>& cameraPosition, const std::optional<Vec3>& cameraTarget,
    const std::optional<render::GraphicsSettings>& graphicsSettings) {
    using namespace eng::core;

    JsonValue root = JsonValue::makeObject();
    root.set("formatVersion", static_cast<int>(kSupportedFormatVersion));

    JsonValue metaObj = JsonValue::makeObject();
    metaObj.set("name", metadata.name.empty() ? "Untitled" : metadata.name);
    metaObj.set("generator", metadata.generator.empty() ? "ANTERAY ENGINE" : metadata.generator);
    metaObj.set("timestamp", metadata.timestamp);
    root.set("metadata", std::move(metaObj));

    auto entities = world.getAllEntities();
    JsonValue entityArray = JsonValue::makeArray();

    // Determine highest assigned stable ID to mint IDs for entities without StableIdComponent
    uint64_t maxId = 0;
    for (auto h : entities) {
        if (const auto* s = world.getComponent<StableIdComponent>(h)) {
            if (s->id > maxId) {
                maxId = s->id;
            }
        }
    }

    uint64_t nextAvailableId = maxId + 1;

    for (auto h : entities) {
        if (!world.isAlive(h)) {
            continue;
        }

        uint64_t stableId = 0;
        if (const auto* s = world.getComponent<StableIdComponent>(h)) {
            stableId = s->id;
        }
        if (stableId == 0) {
            stableId = nextAvailableId++;
            world.setComponent(h, StableIdComponent{stableId});
        }

        JsonValue entObj = JsonValue::makeObject();
        entObj.set("id", stableId);

        std::string_view name = world.getEntityName(h);
        if (!name.empty()) {
            entObj.set("name", name);
        }

        world::EntityHandle parent = world.getParent(h);
        if (parent.isValid() && world.isAlive(parent)) {
            uint64_t parentStableId = 0;
            if (const auto* ps = world.getComponent<StableIdComponent>(parent)) {
                parentStableId = ps->id;
            }
            if (parentStableId == 0) {
                parentStableId = nextAvailableId++;
                world.setComponent(parent, StableIdComponent{parentStableId});
            }
            entObj.set("parent", parentStableId);
        }

        JsonValue compsObj = JsonValue::makeObject();

        // 1. Transform / TransformComponent / PhysicsTransformComponent
        if (const auto* tc = world.getComponent<world::TransformComponent>(h)) {
            JsonValue tObj = JsonValue::makeObject();
            tObj.set("position", vec3ToJson(tc->transform.position));
            tObj.set("rotation", quatToJson(tc->transform.rotation));
            tObj.set("scale", vec3ToJson(tc->transform.scale));
            compsObj.set("Transform", std::move(tObj));
        } else if (const auto* pt = world.getComponent<physics::PhysicsTransformComponent>(h)) {
            JsonValue tObj = JsonValue::makeObject();
            tObj.set("position", vec3ToJson(pt->transform.position));
            tObj.set("rotation", quatToJson(pt->transform.rotation));
            tObj.set("scale", vec3ToJson(pt->transform.scale));
            compsObj.set("Transform", std::move(tObj));
        }

        // 2. RigidBodyComponent
        if (const auto* rb = world.getComponent<physics::RigidBodyComponent>(h)) {
            JsonValue rbObj = JsonValue::makeObject();
            rbObj.set("motionType", motionTypeToString(rb->motionType));
            rbObj.set("collisionLayer", static_cast<int>(rb->collisionLayer));
            compsObj.set("RigidBody", std::move(rbObj));
        }

        // 3. ColliderComponent
        if (const auto* col = world.getComponent<physics::ColliderComponent>(h)) {
            JsonValue colObj = JsonValue::makeObject();
            colObj.set("type", colliderTypeToString(col->desc.type));
            colObj.set("halfExtents", vec3ToJson(col->desc.halfExtents));
            colObj.set("radius", col->desc.radius);
            colObj.set("halfHeight", col->desc.halfHeight);
            colObj.set("offset", vec3ToJson(col->desc.offset));
            colObj.set("rotation", quatToJson(col->desc.rotation));
            compsObj.set("Collider", std::move(colObj));
        }

        // 4. ScriptComponent
        if (const auto* sc = world.getComponent<script::ScriptComponent>(h)) {
            JsonValue scObj = JsonValue::makeObject();
            scObj.set("scriptName", std::string(sc->scriptName));
            scObj.set("enabled", sc->enabled);
            scObj.set("updateInterval", sc->updateInterval);
            compsObj.set("Script", std::move(scObj));
        }

        // 5. MeshComponent
        if (const auto* mc = world.getComponent<render::MeshComponent>(h)) {
            JsonValue mcObj = JsonValue::makeObject();
            mcObj.set("assetPath", mc->assetPath);
            mcObj.set("submeshIndex", static_cast<int>(mc->submeshIndex));
            mcObj.set("visible", mc->visible);
            mcObj.set("castShadows", mc->castShadows);
            compsObj.set("Mesh", std::move(mcObj));
        }

        // 6. DirectionalLightComponent
        if (const auto* dl = world.getComponent<render::DirectionalLightComponent>(h)) {
            JsonValue dlObj = JsonValue::makeObject();
            dlObj.set("direction", vec3ToJson(dl->direction));
            dlObj.set("color", vec3ToJson(dl->color));
            dlObj.set("intensity", dl->intensity);
            dlObj.set("castShadows", dl->castShadows);
            dlObj.set("shadowBias", dl->shadowBias);
            dlObj.set("enabled", dl->enabled);
            compsObj.set("DirectionalLight", std::move(dlObj));
        }

        // 7. PointLightComponent
        if (const auto* pl = world.getComponent<render::PointLightComponent>(h)) {
            JsonValue plObj = JsonValue::makeObject();
            plObj.set("position", vec3ToJson(pl->position));
            plObj.set("color", vec3ToJson(pl->color));
            plObj.set("intensity", pl->intensity);
            plObj.set("range", pl->range);
            plObj.set("enabled", pl->enabled);
            compsObj.set("PointLight", std::move(plObj));
        }

        // 8. SpotLightComponent
        if (const auto* sl = world.getComponent<render::SpotLightComponent>(h)) {
            JsonValue slObj = JsonValue::makeObject();
            slObj.set("position", vec3ToJson(sl->position));
            slObj.set("direction", vec3ToJson(sl->direction));
            slObj.set("color", vec3ToJson(sl->color));
            slObj.set("intensity", sl->intensity);
            slObj.set("range", sl->range);
            slObj.set("innerConeAngle", sl->innerConeAngle);
            slObj.set("outerConeAngle", sl->outerConeAngle);
            slObj.set("castShadows", sl->castShadows);
            slObj.set("enabled", sl->enabled);
            compsObj.set("SpotLight", std::move(slObj));
        }

        // 9. CameraComponent
        if (const auto* cc = world.getComponent<render::CameraComponent>(h)) {
            JsonValue ccObj = JsonValue::makeObject();
            ccObj.set("fovDegrees", cc->fovDegrees);
            ccObj.set("nearPlane", cc->nearPlane);
            ccObj.set("farPlane", cc->farPlane);
            ccObj.set("isPrimary", cc->isPrimary);
            compsObj.set("Camera", std::move(ccObj));
        }

        // 10. PostProcessSettings
        if (const auto* pp = world.getComponent<render::PostProcessSettings>(h)) {
            compsObj.set("PostProcess", postProcessToJson(*pp));
        }

        // 11. IrradianceProbeComponent
        if (const auto* ip = world.getComponent<render::IrradianceProbeComponent>(h)) {
            JsonValue ipObj = JsonValue::makeObject();
            ipObj.set("position", vec3ToJson(ip->position));
            ipObj.set("radius", ip->radius);
            ipObj.set("boxMin", vec3ToJson(ip->boxMin));
            ipObj.set("boxMax", vec3ToJson(ip->boxMax));
            ipObj.set("intensity", ip->intensity);
            ipObj.set("enabled", ip->enabled);
            ipObj.set("useBoxBounds", ip->useBoxBounds);
            JsonValue shArr = JsonValue::makeArray();
            for (size_t i = 0; i < 9; ++i) {
                shArr.pushBack(vec3ToJson(ip->sh.coefficients[i]));
            }
            ipObj.set("sh", std::move(shArr));
            compsObj.set("IrradianceProbe", std::move(ipObj));
        }

        // 12. CharacterTag & PlayerControlledTag
        if (world.hasComponent<CharacterTag>(h)) {
            compsObj.set("CharacterTag", JsonValue::makeObject());
        }
        if (world.hasComponent<PlayerControlledTag>(h)) {
            compsObj.set("PlayerControlledTag", JsonValue::makeObject());
        }

        // 13. CharacterConfigComponent
        if (const auto* cc = world.getComponent<CharacterConfigComponent>(h)) {
            JsonValue ccObj = JsonValue::makeObject();
            ccObj.set("capsuleRadiusMeters", cc->capsuleRadiusMeters);
            ccObj.set("capsuleHalfHeightMeters", cc->capsuleHalfHeightMeters);
            ccObj.set("eyeHeightMeters", cc->eyeHeightMeters);
            ccObj.set("maxMoveSpeedMetersPerSec", cc->maxMoveSpeedMetersPerSec);
            ccObj.set("groundAccelerationMetersPerSecSq", cc->groundAccelerationMetersPerSecSq);
            ccObj.set("groundDecelerationMetersPerSecSq", cc->groundDecelerationMetersPerSecSq);
            ccObj.set("airAccelerationMetersPerSecSq", cc->airAccelerationMetersPerSecSq);
            ccObj.set("rotationSpeedRadiansPerSec", cc->rotationSpeedRadiansPerSec);
            ccObj.set("jumpSpeedMetersPerSec", cc->jumpSpeedMetersPerSec);
            ccObj.set("gravityMetersPerSecSq", cc->gravityMetersPerSecSq);
            ccObj.set("groundCheckDistanceMeters", cc->groundCheckDistanceMeters);
            ccObj.set("pushImpulseNewtonSeconds", cc->pushImpulseNewtonSeconds);
            ccObj.set("maxSlopeDegrees", cc->maxSlopeDegrees);
            ccObj.set("stepOffsetMeters", cc->stepOffsetMeters);
            ccObj.set("massKilograms", cc->massKilograms);
            compsObj.set("CharacterConfig", std::move(ccObj));
        }

        // 14. CharacterStateComponent
        if (const auto* cs = world.getComponent<CharacterStateComponent>(h)) {
            JsonValue csObj = JsonValue::makeObject();
            csObj.set("velocityMetersPerSec", vec3ToJson(cs->velocityMetersPerSec));
            csObj.set("groundNormal", vec3ToJson(cs->groundNormal));
            csObj.set("facingYawRadians", cs->facingYawRadians);
            csObj.set("isGrounded", cs->isGrounded);
            compsObj.set("CharacterState", std::move(csObj));
        }

        // 15. ThirdPersonCameraComponent
        if (const auto* tpc = world.getComponent<ThirdPersonCameraComponent>(h)) {
            uint64_t serializedTargetId = tpc->targetEntityId;
            if (serializedTargetId != 0) {
                world::EntityHandle targetHandle{serializedTargetId};
                if (const auto* targetStable =
                        world.getComponent<StableIdComponent>(targetHandle)) {
                    serializedTargetId = targetStable->id;
                }
            }
            JsonValue tpcObj = JsonValue::makeObject();
            tpcObj.set("targetEntityId", static_cast<int64_t>(serializedTargetId));
            tpcObj.set("yawRadians", tpc->yawRadians);
            tpcObj.set("pitchRadians", tpc->pitchRadians);
            tpcObj.set("minPitchRadians", tpc->minPitchRadians);
            tpcObj.set("maxPitchRadians", tpc->maxPitchRadians);
            tpcObj.set("distanceMeters", tpc->distanceMeters);
            tpcObj.set("minDistanceMeters", tpc->minDistanceMeters);
            tpcObj.set("heightOffsetMeters", tpc->heightOffsetMeters);
            tpcObj.set("collisionRadiusMeters", tpc->collisionRadiusMeters);
            tpcObj.set("followSmoothSpeed", tpc->followSmoothSpeed);
            compsObj.set("ThirdPersonCamera", std::move(tpcObj));
        }

        // 16. CharacterAnimationComponent
        if (const auto* ca = world.getComponent<CharacterAnimationComponent>(h)) {
            JsonValue caObj = JsonValue::makeObject();
            caObj.set("skeletonMeshPath", ca->skeletonMeshPath);
            caObj.set("animationLibraryPath", ca->animationLibraryPath);
            caObj.set("idleClip", ca->idleClip);
            caObj.set("walkClip", ca->walkClip);
            caObj.set("runClip", ca->runClip);
            caObj.set("jumpClip", ca->jumpClip);
            caObj.set("inAirClip", ca->inAirClip);
            caObj.set("landClip", ca->landClip);
            caObj.set("walkSpeedThreshold", ca->walkSpeedThreshold);
            caObj.set("runSpeedThreshold", ca->runSpeedThreshold);
            caObj.set("blendDurationSeconds", ca->blendDurationSeconds);
            caObj.set("landingDurationSeconds", ca->landingDurationSeconds);
            compsObj.set("CharacterAnimation", std::move(caObj));
        }

        // 17. AudioListenerComponent
        if (const auto* al = world.getComponent<AudioListenerComponent>(h)) {
            JsonValue alObj = JsonValue::makeObject();
            alObj.set("active", al->active);
            alObj.set("priority", static_cast<int64_t>(al->priority));
            alObj.set("estimateVelocity", al->estimateVelocity);
            compsObj.set("AudioListener", std::move(alObj));
        }

        // 18. AudioSourceComponent
        if (const auto* as = world.getComponent<AudioSourceComponent>(h)) {
            JsonValue asObj = JsonValue::makeObject();
            asObj.set("clipPath", std::string(as->clipPath.data()));
            asObj.set("busName", std::string(as->busName.data()));
            asObj.set("volume", as->volume);
            asObj.set("pitch", as->pitch);
            asObj.set("loop", as->loop);
            asObj.set("playOnStart", as->playOnStart);
            asObj.set("spatialized", as->spatialized);
            asObj.set("attenuationModel", static_cast<int64_t>(as->attenuationModel));
            asObj.set("referenceDistanceMeters", as->referenceDistanceMeters);
            asObj.set("maxDistanceMeters", as->maxDistanceMeters);
            asObj.set("rolloffFactor", as->rolloffFactor);
            asObj.set("dopplerEnabled", as->dopplerEnabled);
            asObj.set("dopplerFactor", as->dopplerFactor);
            asObj.set("enabled", as->enabled);
            compsObj.set("AudioSource", std::move(asObj));
        }

        entObj.set("components", std::move(compsObj));
        entityArray.pushBack(std::move(entObj));
    }

    root.set("entities", std::move(entityArray));

    // Resolve scene-level settings
    std::optional<render::PostProcessSettings> finalPp = postProcess;
    if (!finalPp.has_value()) {
        for (auto h : entities) {
            if (const auto* pp = world.getComponent<render::PostProcessSettings>(h)) {
                finalPp = *pp;
                break;
            }
        }
    }

    std::optional<Vec3> finalCamPos = cameraPosition;
    std::optional<Vec3> finalCamTarget = cameraTarget;
    if (!finalCamPos.has_value()) {
        for (auto h : entities) {
            if (const auto* cc = world.getComponent<render::CameraComponent>(h)) {
                if (cc->isPrimary) {
                    if (const auto* tc = world.getComponent<world::TransformComponent>(h)) {
                        finalCamPos = tc->transform.position;
                        const Mat4 rotMat = Mat4::fromRotation(tc->transform.rotation);
                        const Vec3 fwd = rotMat.transformPoint(Vec3(0.0F, 0.0F, -1.0F));
                        finalCamTarget = *finalCamPos + (fwd * 5.0F);
                        break;
                    }
                }
            }
        }
    }

    if (finalPp.has_value() || finalCamPos.has_value() || graphicsSettings.has_value()) {
        JsonValue settingsObj = JsonValue::makeObject();
        if (finalPp.has_value()) {
            settingsObj.set("postProcess", postProcessToJson(*finalPp));
        }
        if (graphicsSettings.has_value()) {
            settingsObj.set("graphics",
                            render::GraphicsSettingsSerializer::toJson(*graphicsSettings));
        }
        if (finalCamPos.has_value()) {
            JsonValue camObj = JsonValue::makeObject();
            camObj.set("position", vec3ToJson(*finalCamPos));
            if (finalCamTarget.has_value()) {
                camObj.set("target", vec3ToJson(*finalCamTarget));
            }
            settingsObj.set("camera", std::move(camObj));
        }
        root.set("settings", std::move(settingsObj));
    }

    return Result<std::string>::success(
        root.serialize(options.prettyPrint ? options.indentSpaces : 0));
}

Result<void>
SceneSerializer::serializeToFile(world::World& world, const std::filesystem::path& path,
                                 const SceneMetadata& metadata, const SerializationOptions& options,
                                 const std::optional<render::PostProcessSettings>& postProcess,
                                 const std::optional<Vec3>& cameraPosition,
                                 const std::optional<Vec3>& cameraTarget,
                                 const std::optional<render::GraphicsSettings>& graphicsSettings) {
    if (path.empty()) {
        return Result<void>::failure(Error(ErrorCode::InvalidArgument, "Empty scene file path"));
    }

    // 1. Serialize into memory buffer first
    auto strRes = serializeToString(world, metadata, options, postProcess, cameraPosition,
                                    cameraTarget, graphicsSettings);
    if (!strRes.hasValue()) {
        return Result<void>::failure(strRes.error());
    }

    // 2. Ensure target parent directory exists
    if (path.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            return Result<void>::failure(
                Error(ErrorCode::InvalidArgument, "Failed to create directory for scene save"));
        }
    }

    // 3. Atomic write: write to temporary file, flush, then rename
    std::filesystem::path tmpPath = path;
    tmpPath += ".tmp";

    {
        std::ofstream file(tmpPath, std::ios::out | std::ios::trunc);
        if (!file.is_open()) {
            return Result<void>::failure(
                Error(ErrorCode::InvalidArgument, "Failed to open temporary file for writing"));
        }
        file.write(strRes.value().data(), static_cast<std::streamsize>(strRes.value().size()));
        file.flush();
        if (!file.good()) {
            file.close();
            std::filesystem::remove(tmpPath);
            return Result<void>::failure(
                Error(ErrorCode::InvalidArgument, "I/O error during scene write"));
        }
    }

    // 4. Atomically rename temporary file to target path
    std::error_code renameEc;
    std::filesystem::rename(tmpPath, path, renameEc);
    if (renameEc) {
        // Fallback: remove target then rename
        std::filesystem::remove(path, renameEc);
        std::filesystem::rename(tmpPath, path, renameEc);
        if (renameEc) {
            std::filesystem::remove(tmpPath);
            return Result<void>::failure(Error(ErrorCode::InvalidArgument,
                                               "Failed to replace target scene file atomically"));
        }
    }

    ENG_LOG_INFO("Scene", "Scene successfully serialized to file");
    return Result<void>::success();
}

Result<DeserializationResult> SceneSerializer::deserializeFromString(world::World& world,
                                                                     std::string_view jsonText,
                                                                     bool clearWorldFirst) {
    using namespace eng::core;

    if (jsonText.empty()) {
        return Result<DeserializationResult>::failure(
            Error(ErrorCode::InvalidArgument, "Empty scene text supplied for deserialization"));
    }

    // 1. Parse JSON document
    auto parseRes = JsonValue::parse(jsonText);
    if (!parseRes.hasValue()) {
        return Result<DeserializationResult>::failure(
            Error(ErrorCode::InvalidArgument, "JSON parse error in scene file"));
    }

    const auto& root = parseRes.value();
    if (!root.isObject()) {
        return Result<DeserializationResult>::failure(
            Error(ErrorCode::InvalidArgument, "Root JSON value is not an object"));
    }

    // 2. Validate format version
    int version = root.getInt("formatVersion", 0);
    if (version == 0 || version > static_cast<int>(kSupportedFormatVersion)) {
        return Result<DeserializationResult>::failure(
            Error(ErrorCode::InvalidArgument, "Unsupported scene formatVersion in .hikari file"));
    }

    // 3. Validate entities array
    const auto* entityArray = root.getArray("entities");
    if (entityArray == nullptr) {
        return Result<DeserializationResult>::failure(
            Error(ErrorCode::InvalidArgument, "Missing or invalid 'entities' array in scene file"));
    }

    // 4. Staging and pre-validation (Transactional guarantee: World is not touched if any check
    // fails)
    SceneMetadata metadata{};
    if (const auto* metaVal = root.getObject("metadata")) {
        metadata.name = std::string(metaVal->getString("name", "Untitled"));
        metadata.generator = std::string(metaVal->getString("generator", "ANTERAY ENGINE"));
        metadata.timestamp = metaVal->getUInt64("timestamp", 0);
    }

    std::optional<render::PostProcessSettings> scenePostProcess;
    std::optional<render::GraphicsSettings> sceneGraphics;
    std::optional<Vec3> sceneCamPos;
    std::optional<Vec3> sceneCamTarget;
    if (const auto* settingsVal = root.getObject("settings")) {
        if (const auto* gfxVal = settingsVal->getObject("graphics")) {
            auto gfxRes = render::GraphicsSettingsSerializer::fromJson(*gfxVal);
            if (gfxRes.hasValue()) {
                sceneGraphics = gfxRes.value();
                scenePostProcess = sceneGraphics->postProcess;
            }
        }
        if (!scenePostProcess.has_value()) {
            if (const auto* ppVal = settingsVal->getObject("postProcess")) {
                scenePostProcess = jsonToPostProcess(*ppVal);
            }
        }
        if (const auto* camVal = settingsVal->getObject("camera")) {
            if (auto pos = jsonToVec3(camVal->find("position"))) {
                sceneCamPos = *pos;
            }
            if (auto tgt = jsonToVec3(camVal->find("target"))) {
                sceneCamTarget = *tgt;
            }
        }
    }

    std::vector<StagedEntity> stagedEntities;
    stagedEntities.reserve(entityArray->size());
    std::unordered_set<uint64_t> seenIds;
    std::vector<std::string> warnings;

    for (size_t i = 0; i < entityArray->size(); ++i) {
        const auto& entVal = (*entityArray)[i];
        if (!entVal.isObject()) {
            return Result<DeserializationResult>::failure(Error(
                ErrorCode::InvalidArgument, "Entity entry in 'entities' array is not an object"));
        }

        uint64_t stableId = entVal.getUInt64("id", 0);
        if (stableId == 0) {
            return Result<DeserializationResult>::failure(Error(
                ErrorCode::InvalidArgument, "Entity is missing required valid 'id' identifier"));
        }

        if (seenIds.contains(stableId)) {
            return Result<DeserializationResult>::failure(
                Error(ErrorCode::InvalidArgument, "Duplicate stable entity ID detected in scene"));
        }
        seenIds.insert(stableId);

        StagedEntity staged{};
        staged.stableId = stableId;
        staged.parentStableId = entVal.getUInt64("parent", 0);
        staged.name = std::string(entVal.getString("name", ""));

        const auto* compsObj = entVal.getObject("components");
        if (compsObj != nullptr) {
            for (const auto& compPair : compsObj->asObject()) {
                const std::string& compName = compPair.first;
                const JsonValue& compData = compPair.second;

                if (compName == "Transform") {
                    staged.transform.present = true;
                    if (auto pos = jsonToVec3(compData.find("position"))) {
                        staged.transform.position = *pos;
                    }
                    if (auto rot = jsonToQuat(compData.find("rotation"))) {
                        staged.transform.rotation = *rot;
                    }
                    if (auto scl = jsonToVec3(compData.find("scale"))) {
                        if (scl->x < 0.0001F || scl->y < 0.0001F || scl->z < 0.0001F) {
                            return Result<DeserializationResult>::failure(
                                Error(ErrorCode::InvalidArgument,
                                      "Transform scale must be strictly positive"));
                        }
                        staged.transform.scale = *scl;
                    }
                } else if (compName == "RigidBody") {
                    staged.rigidBody.present = true;
                    std::string_view mtStr = compData.getString("motionType", "Dynamic");
                    auto mtOpt = stringToMotionType(mtStr);
                    if (!mtOpt.has_value()) {
                        return Result<DeserializationResult>::failure(
                            Error(ErrorCode::InvalidArgument, "Invalid RigidBody motionType"));
                    }
                    staged.rigidBody.motionType = *mtOpt;
                    int layer = compData.getInt("collisionLayer", physics::CollisionLayer::kMoving);
                    if (layer < 0 || layer >= physics::CollisionLayer::kCount) {
                        return Result<DeserializationResult>::failure(Error(
                            ErrorCode::InvalidArgument, "RigidBody collisionLayer out of bounds"));
                    }
                    staged.rigidBody.collisionLayer = static_cast<uint16_t>(layer);
                } else if (compName == "Collider") {
                    staged.collider.present = true;
                    std::string_view typeStr = compData.getString("type", "Box");
                    auto typeOpt = stringToColliderType(typeStr);
                    if (!typeOpt.has_value()) {
                        return Result<DeserializationResult>::failure(
                            Error(ErrorCode::InvalidArgument, "Invalid Collider primitive type"));
                    }
                    staged.collider.desc.type = *typeOpt;
                    if (const auto* extNode = compData.find("halfExtents")) {
                        if (auto ext = jsonToVec3(*extNode)) {
                            staged.collider.desc.halfExtents = *ext;
                        }
                    }
                    staged.collider.desc.radius = compData.getFloat("radius", 0.5F);
                    staged.collider.desc.halfHeight = compData.getFloat("halfHeight", 0.5F);
                    if (const auto* offNode = compData.find("offset")) {
                        if (auto off = jsonToVec3(*offNode)) {
                            staged.collider.desc.offset = *off;
                        }
                    }
                    if (const auto* rotNode = compData.find("rotation")) {
                        if (auto rot = jsonToQuat(*rotNode)) {
                            staged.collider.desc.rotation = *rot;
                        }
                    }
                } else if (compName == "Script") {
                    staged.script.present = true;
                    staged.script.scriptName = std::string(compData.getString("scriptName", ""));
                    staged.script.enabled = compData.getBool("enabled", true);
                    staged.script.updateInterval = compData.getFloat("updateInterval", 0.0F);
                } else if (compName == "Mesh") {
                    staged.mesh.present = true;
                    staged.mesh.assetPath = std::string(compData.getString("assetPath", ""));
                    staged.mesh.submeshIndex =
                        static_cast<uint32_t>(compData.getInt("submeshIndex", 0));
                    staged.mesh.visible = compData.getBool("visible", true);
                    staged.mesh.castShadows = compData.getBool("castShadows", true);
                } else if (compName == "DirectionalLight") {
                    staged.directionalLight.present = true;
                    if (const auto* dNode = compData.find("direction")) {
                        if (auto dir = jsonToVec3(*dNode)) {
                            staged.directionalLight.light.direction = dir->normalized();
                        }
                    }
                    if (const auto* cNode = compData.find("color")) {
                        if (auto col = jsonToVec3(*cNode)) {
                            staged.directionalLight.light.color = *col;
                        }
                    }
                    staged.directionalLight.light.intensity = compData.getFloat("intensity", 2.5F);
                    staged.directionalLight.light.castShadows =
                        compData.getBool("castShadows", true);
                    staged.directionalLight.light.shadowBias =
                        compData.getFloat("shadowBias", 0.005F);
                    staged.directionalLight.light.enabled = compData.getBool("enabled", true);
                } else if (compName == "PointLight") {
                    staged.pointLight.present = true;
                    if (auto pos = jsonToVec3(compData.find("position"))) {
                        staged.pointLight.light.position = *pos;
                    }
                    if (auto col = jsonToVec3(compData.find("color"))) {
                        staged.pointLight.light.color = *col;
                    }
                    staged.pointLight.light.intensity = compData.getFloat("intensity", 10.0F);
                    staged.pointLight.light.range = compData.getFloat("range", 10.0F);
                    staged.pointLight.light.enabled = compData.getBool("enabled", true);
                } else if (compName == "SpotLight") {
                    staged.spotLight.present = true;
                    if (auto pos = jsonToVec3(compData.find("position"))) {
                        staged.spotLight.light.position = *pos;
                    }
                    if (auto dir = jsonToVec3(compData.find("direction"))) {
                        staged.spotLight.light.direction = dir->normalized();
                    }
                    if (auto col = jsonToVec3(compData.find("color"))) {
                        staged.spotLight.light.color = *col;
                    }
                    staged.spotLight.light.intensity = compData.getFloat("intensity", 15.0F);
                    staged.spotLight.light.range = compData.getFloat("range", 15.0F);
                    staged.spotLight.light.innerConeAngle =
                        compData.getFloat("innerConeAngle", 0.35F);
                    staged.spotLight.light.outerConeAngle =
                        compData.getFloat("outerConeAngle", 0.55F);
                    staged.spotLight.light.castShadows = compData.getBool("castShadows", false);
                    staged.spotLight.light.enabled = compData.getBool("enabled", true);
                } else if (compName == "Camera") {
                    staged.camera.present = true;
                    staged.camera.camera.fovDegrees = compData.getFloat("fovDegrees", 60.0F);
                    staged.camera.camera.nearPlane = compData.getFloat("nearPlane", 0.1F);
                    staged.camera.camera.farPlane = compData.getFloat("farPlane", 1000.0F);
                    staged.camera.camera.isPrimary = compData.getBool("isPrimary", true);
                } else if (compName == "PostProcess") {
                    staged.postProcess.present = true;
                    staged.postProcess.settings = jsonToPostProcess(compData);
                } else if (compName == "IrradianceProbe") {
                    staged.irradianceProbe.present = true;
                    if (auto pos = jsonToVec3(compData.find("position"))) {
                        staged.irradianceProbe.probe.position = *pos;
                    }
                    staged.irradianceProbe.probe.radius = compData.getFloat("radius", 10.0F);
                    if (auto bMin = jsonToVec3(compData.find("boxMin"))) {
                        staged.irradianceProbe.probe.boxMin = *bMin;
                    }
                    if (auto bMax = jsonToVec3(compData.find("boxMax"))) {
                        staged.irradianceProbe.probe.boxMax = *bMax;
                    }
                    staged.irradianceProbe.probe.intensity = compData.getFloat("intensity", 1.0F);
                    staged.irradianceProbe.probe.enabled = compData.getBool("enabled", true);
                    staged.irradianceProbe.probe.useBoxBounds =
                        compData.getBool("useBoxBounds", false);
                    if (const auto* shNode = compData.find("sh");
                        shNode != nullptr && shNode->isArray()) {
                        for (size_t shIdx = 0; shIdx < 9 && shIdx < shNode->size(); ++shIdx) {
                            if (auto coef = jsonToVec3((*shNode)[shIdx])) {
                                staged.irradianceProbe.probe.sh.coefficients[shIdx] = *coef;
                            }
                        }
                    }
                } else if (compName == "CharacterTag") {
                    staged.hasCharacterTag = true;
                } else if (compName == "PlayerControlledTag") {
                    staged.hasPlayerControlledTag = true;
                } else if (compName == "CharacterConfig") {
                    staged.characterConfig.present = true;
                    auto& cfg = staged.characterConfig.config;
                    cfg.capsuleRadiusMeters =
                        compData.getFloat("capsuleRadiusMeters", cfg.capsuleRadiusMeters);
                    cfg.capsuleHalfHeightMeters =
                        compData.getFloat("capsuleHalfHeightMeters", cfg.capsuleHalfHeightMeters);
                    cfg.eyeHeightMeters = compData.getFloat("eyeHeightMeters", cfg.eyeHeightMeters);
                    cfg.maxMoveSpeedMetersPerSec =
                        compData.getFloat("maxMoveSpeedMetersPerSec", cfg.maxMoveSpeedMetersPerSec);
                    cfg.groundAccelerationMetersPerSecSq = compData.getFloat(
                        "groundAccelerationMetersPerSecSq", cfg.groundAccelerationMetersPerSecSq);
                    cfg.groundDecelerationMetersPerSecSq = compData.getFloat(
                        "groundDecelerationMetersPerSecSq", cfg.groundDecelerationMetersPerSecSq);
                    cfg.airAccelerationMetersPerSecSq = compData.getFloat(
                        "airAccelerationMetersPerSecSq", cfg.airAccelerationMetersPerSecSq);
                    cfg.rotationSpeedRadiansPerSec = compData.getFloat(
                        "rotationSpeedRadiansPerSec", cfg.rotationSpeedRadiansPerSec);
                    cfg.jumpSpeedMetersPerSec =
                        compData.getFloat("jumpSpeedMetersPerSec", cfg.jumpSpeedMetersPerSec);
                    cfg.gravityMetersPerSecSq =
                        compData.getFloat("gravityMetersPerSecSq", cfg.gravityMetersPerSecSq);
                    cfg.groundCheckDistanceMeters = compData.getFloat(
                        "groundCheckDistanceMeters", cfg.groundCheckDistanceMeters);
                    cfg.pushImpulseNewtonSeconds =
                        compData.getFloat("pushImpulseNewtonSeconds", cfg.pushImpulseNewtonSeconds);
                    cfg.maxSlopeDegrees = compData.getFloat("maxSlopeDegrees", cfg.maxSlopeDegrees);
                    cfg.stepOffsetMeters =
                        compData.getFloat("stepOffsetMeters", cfg.stepOffsetMeters);
                    cfg.massKilograms = compData.getFloat("massKilograms", cfg.massKilograms);
                    if (!cfg.isValid()) {
                        return Result<DeserializationResult>::failure(
                            Error(ErrorCode::InvalidArgument,
                                  "Invalid CharacterConfig values on entity " +
                                      std::to_string(stableId)));
                    }
                } else if (compName == "CharacterState") {
                    staged.characterState.present = true;
                    auto& st = staged.characterState.state;
                    if (const auto* vNode = compData.find("velocityMetersPerSec")) {
                        if (auto vel = jsonToVec3(*vNode)) {
                            st.velocityMetersPerSec = *vel;
                        }
                    }
                    if (const auto* gNode = compData.find("groundNormal")) {
                        if (auto gn = jsonToVec3(*gNode)) {
                            st.groundNormal = *gn;
                        }
                    }
                    st.facingYawRadians =
                        compData.getFloat("facingYawRadians", st.facingYawRadians);
                    st.isGrounded = compData.getBool("isGrounded", st.isGrounded);
                } else if (compName == "ThirdPersonCamera") {
                    staged.thirdPersonCamera.present = true;
                    auto& tpc = staged.thirdPersonCamera.cam;
                    tpc.targetEntityId = static_cast<uint64_t>(compData.getInt64(
                        "targetEntityId", static_cast<int64_t>(tpc.targetEntityId)));
                    tpc.yawRadians = compData.getFloat("yawRadians", tpc.yawRadians);
                    tpc.pitchRadians = compData.getFloat("pitchRadians", tpc.pitchRadians);
                    tpc.minPitchRadians = compData.getFloat("minPitchRadians", tpc.minPitchRadians);
                    tpc.maxPitchRadians = compData.getFloat("maxPitchRadians", tpc.maxPitchRadians);
                    tpc.distanceMeters = compData.getFloat("distanceMeters", tpc.distanceMeters);
                    tpc.minDistanceMeters =
                        compData.getFloat("minDistanceMeters", tpc.minDistanceMeters);
                    tpc.heightOffsetMeters =
                        compData.getFloat("heightOffsetMeters", tpc.heightOffsetMeters);
                    tpc.collisionRadiusMeters =
                        compData.getFloat("collisionRadiusMeters", tpc.collisionRadiusMeters);
                    tpc.followSmoothSpeed =
                        compData.getFloat("followSmoothSpeed", tpc.followSmoothSpeed);
                } else if (compName == "CharacterAnimation") {
                    staged.characterAnimation.present = true;
                    auto& ca = staged.characterAnimation.anim;
                    ca.skeletonMeshPath =
                        compData.getString("skeletonMeshPath", ca.skeletonMeshPath);
                    ca.animationLibraryPath =
                        compData.getString("animationLibraryPath", ca.animationLibraryPath);
                    ca.idleClip = compData.getString("idleClip", ca.idleClip);
                    ca.walkClip = compData.getString("walkClip", ca.walkClip);
                    ca.runClip = compData.getString("runClip", ca.runClip);
                    ca.jumpClip = compData.getString("jumpClip", ca.jumpClip);
                    ca.inAirClip = compData.getString("inAirClip", ca.inAirClip);
                    ca.landClip = compData.getString("landClip", ca.landClip);
                    ca.walkSpeedThreshold =
                        compData.getFloat("walkSpeedThreshold", ca.walkSpeedThreshold);
                    ca.runSpeedThreshold =
                        compData.getFloat("runSpeedThreshold", ca.runSpeedThreshold);
                    ca.blendDurationSeconds =
                        compData.getFloat("blendDurationSeconds", ca.blendDurationSeconds);
                    ca.landingDurationSeconds =
                        compData.getFloat("landingDurationSeconds", ca.landingDurationSeconds);
                } else if (compName == "AudioListener") {
                    staged.audioListener.present = true;
                    auto& al = staged.audioListener.listener;
                    al.active = compData.getBool("active", al.active);
                    al.priority = static_cast<int32_t>(
                        compData.getInt64("priority", static_cast<int64_t>(al.priority)));
                    al.estimateVelocity = compData.getBool("estimateVelocity", al.estimateVelocity);
                } else if (compName == "AudioSource") {
                    staged.audioSource.present = true;
                    auto& as = staged.audioSource.source;
                    as.setClipPath(compData.getString("clipPath", ""));
                    as.setBusName(compData.getString("busName", ""));
                    as.volume = compData.getFloat("volume", as.volume);
                    as.pitch = compData.getFloat("pitch", as.pitch);
                    as.loop = compData.getBool("loop", as.loop);
                    as.playOnStart = compData.getBool("playOnStart", as.playOnStart);
                    as.spatialized = compData.getBool("spatialized", as.spatialized);
                    const int64_t atten = compData.getInt64(
                        "attenuationModel", static_cast<int64_t>(as.attenuationModel));
                    if (atten >= 0 && atten <= 2) {
                        as.attenuationModel = static_cast<audio::AttenuationModel>(atten);
                    }
                    as.referenceDistanceMeters =
                        compData.getFloat("referenceDistanceMeters", as.referenceDistanceMeters);
                    as.maxDistanceMeters =
                        compData.getFloat("maxDistanceMeters", as.maxDistanceMeters);
                    as.rolloffFactor = compData.getFloat("rolloffFactor", as.rolloffFactor);
                    as.dopplerEnabled = compData.getBool("dopplerEnabled", as.dopplerEnabled);
                    as.dopplerFactor = compData.getFloat("dopplerFactor", as.dopplerFactor);
                    as.enabled = compData.getBool("enabled", as.enabled);
                } else {
                    warnings.push_back("Unknown component '" + compName + "' skipped on entity " +
                                       std::to_string(stableId));
                }
            }
        }

        stagedEntities.push_back(std::move(staged));
    }

    // 5. Commit transaction into World (guaranteed zero validation failures from here)
    if (clearWorldFirst) {
        world.clearUserEntities();
    }

    std::unordered_map<uint64_t, world::EntityHandle> stableIdToHandle;
    stableIdToHandle.reserve(stagedEntities.size());

    for (const auto& staged : stagedEntities) {
        world::EntityHandle h =
            staged.name.empty() ? world.createEntity() : world.createEntity(staged.name);
        world.setComponent(h, StableIdComponent{staged.stableId});
        stableIdToHandle[staged.stableId] = h;

        if (staged.transform.present) {
            Transform tr(staged.transform.position, staged.transform.rotation,
                         staged.transform.scale);
            world.setComponent(h, world::TransformComponent{tr});
            world.setComponent(h, physics::PhysicsTransformComponent{.transform = tr});
        }

        if (staged.rigidBody.present) {
            world.setComponent(h, physics::RigidBodyComponent{
                                      .bodyHandle = {},
                                      .motionType = staged.rigidBody.motionType,
                                      .collisionLayer = staged.rigidBody.collisionLayer,
                                  });
        }

        if (staged.collider.present) {
            world.setComponent(h, physics::ColliderComponent{
                                      .desc = staged.collider.desc,
                                  });
        }

        if (staged.script.present) {
            script::ScriptComponent sc{};
            const size_t len = std::min(staged.script.scriptName.size(), sizeof(sc.scriptName) - 1);
            for (size_t k = 0; k < len; ++k) {
                sc.scriptName[k] = staged.script.scriptName[k];
            }
            sc.scriptName[len] = '\0';
            sc.enabled = staged.script.enabled;
            sc.updateInterval = staged.script.updateInterval;
            sc.timeSinceLastUpdate = 0.0F;
            world.setComponent(h, sc);
        }

        if (staged.mesh.present) {
            render::MeshComponent mc{};
            mc.assetPath = staged.mesh.assetPath;
            mc.meshAsset = render::makeAssetIdFromPath(mc.assetPath);
            mc.submeshIndex = staged.mesh.submeshIndex;
            mc.visible = staged.mesh.visible;
            mc.castShadows = staged.mesh.castShadows;
            world.setComponent(h, mc);
        }

        if (staged.directionalLight.present) {
            world.setComponent(h, staged.directionalLight.light);
        }

        if (staged.pointLight.present) {
            world.setComponent(h, staged.pointLight.light);
        }

        if (staged.spotLight.present) {
            world.setComponent(h, staged.spotLight.light);
        }

        if (staged.camera.present) {
            world.setComponent(h, staged.camera.camera);
            if (!sceneCamPos.has_value() && staged.camera.camera.isPrimary &&
                staged.transform.present) {
                sceneCamPos = staged.transform.position;
                const Mat4 rotMat = Mat4::fromRotation(staged.transform.rotation);
                const Vec3 fwd = rotMat.transformPoint(Vec3(0.0F, 0.0F, -1.0F));
                sceneCamTarget = staged.transform.position + (fwd * 5.0F);
            }
        }

        if (staged.postProcess.present) {
            world.setComponent(h, staged.postProcess.settings);
            if (!scenePostProcess.has_value()) {
                scenePostProcess = staged.postProcess.settings;
            }
        }

        if (staged.irradianceProbe.present) {
            world.setComponent(h, staged.irradianceProbe.probe);
        }

        if (staged.hasCharacterTag) {
            world.addTag<CharacterTag>(h);
            if (world.getComponent<CharacterMovementIntentComponent>(h) == nullptr) {
                world.setComponent(h, CharacterMovementIntentComponent{});
            }
        }
        if (staged.hasPlayerControlledTag) {
            world.addTag<PlayerControlledTag>(h);
        }

        if (staged.characterConfig.present) {
            world.setComponent(h, staged.characterConfig.config);
        }

        if (staged.characterState.present) {
            world.setComponent(h, staged.characterState.state);
        }

        if (staged.thirdPersonCamera.present) {
            world.setComponent(h, staged.thirdPersonCamera.cam);
        }

        if (staged.characterAnimation.present) {
            world.setComponent(h, staged.characterAnimation.anim);
        }

        if (staged.audioListener.present) {
            world.setComponent(h, staged.audioListener.listener);
        }

        if (staged.audioSource.present) {
            world.setComponent(h, staged.audioSource.source);
        }
    }

    // 6. Establish parent-child hierarchy & remap entity references
    for (const auto& staged : stagedEntities) {
        if (staged.parentStableId != 0) {
            auto it = stableIdToHandle.find(staged.parentStableId);
            if (it != stableIdToHandle.end()) {
                world::EntityHandle childHandle = stableIdToHandle[staged.stableId];
                world.setParent(childHandle, it->second, false);
            }
        }
        if (staged.thirdPersonCamera.present && staged.thirdPersonCamera.cam.targetEntityId != 0) {
            auto it = stableIdToHandle.find(staged.thirdPersonCamera.cam.targetEntityId);
            if (it != stableIdToHandle.end()) {
                world::EntityHandle camHandle = stableIdToHandle[staged.stableId];
                if (auto* tpc = world.getMutableComponent<ThirdPersonCameraComponent>(camHandle)) {
                    tpc->targetEntityId = it->second.id;
                }
            }
        }
    }

    // 7. Propagate hierarchy transforms to initialize WorldTransformComponent
    world::updateHierarchyTransforms(world);

    ENG_LOG_INFO("Scene", "Deserialization completed successfully");

    return Result<DeserializationResult>::success(DeserializationResult{
        .entitiesLoaded = stagedEntities.size(),
        .warnings = std::move(warnings),
        .metadata = std::move(metadata),
        .postProcessSettings = scenePostProcess,
        .graphicsSettings = sceneGraphics,
        .cameraPosition = sceneCamPos,
        .cameraTarget = sceneCamTarget,
    });
}

Result<DeserializationResult>
SceneSerializer::deserializeFromFile(world::World& world, const std::filesystem::path& path,
                                     bool clearWorldFirst) {
    if (path.empty() || !std::filesystem::exists(path)) {
        return Result<DeserializationResult>::failure(
            Error(ErrorCode::InvalidArgument, "Scene file does not exist on disk"));
    }

    std::ifstream file(path, std::ios::in | std::ios::binary);
    if (!file.is_open()) {
        return Result<DeserializationResult>::failure(
            Error(ErrorCode::InvalidArgument, "Failed to open scene file for reading"));
    }

    std::stringstream buffer;
    buffer << file.rdbuf();
    std::string content = buffer.str();

    return deserializeFromString(world, content, clearWorldFirst);
}

} // namespace eng::framework
