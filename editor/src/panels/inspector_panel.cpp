/// @file inspector_panel.cpp
/// @brief Entity inspector and component editor implementation with professional property grid.

#include "panels/inspector_panel.h"

#include "audio/audio_system.h"
#include "core/log.h"
#include "core/time/cpu_profiler.h"
#include "editor/audio_editor_service.h"
#include "editor/editor_theme.h"
#include "editor/selection_model.h"
#include "editor/ui_helpers.h"
#include "framework/audio_components.h"
#include "framework/character_animation.h"
#include "framework/character_components.h"
#include "framework/third_person_camera.h"
#include "imgui_utils.h"
#include "physics/physics_components.h"
#include "render/asset_manager.h"
#include "render/camera_component.h"
#include "render/light_components.h"
#include "render/mesh_component.h"
#include "render/scene_renderer.h"
#include "script/script_components.h"
#include "world/hierarchy_systems.h"
#include "world/world.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <imgui.h>

namespace eng::editor {

namespace {

inline Transform getEntityLocalTransform(flecs::entity e) {
    if (e.has<world::TransformComponent>()) {
        return e.get<world::TransformComponent>()->transform;
    }
    if (e.has<physics::PhysicsTransformComponent>()) {
        return e.get<physics::PhysicsTransformComponent>()->transform;
    }
    return Transform::identity();
}

inline void setEntityLocalTransform(world::World* world, flecs::entity e, const Transform& tr) {
    if (e.has<world::TransformComponent>()) {
        auto* tc = e.get_mut<world::TransformComponent>();
        tc->transform = tr;
        tc->isDirty = true;
        e.modified<world::TransformComponent>();
    } else {
        e.set<world::TransformComponent>(world::TransformComponent{tr});
    }
    if (e.has<physics::PhysicsTransformComponent>()) {
        auto* ptc = e.get_mut<physics::PhysicsTransformComponent>();
        ptc->transform = tr;
        e.modified<physics::PhysicsTransformComponent>();
    }
    if (world != nullptr) {
        world->setTransformDirty(true);
    }
}

inline void resetEntityTransform(world::World* world, flecs::entity e) {
    setEntityLocalTransform(world, e, Transform::identity());
}

inline void removeEntityTransform(world::World* world, flecs::entity e) {
    if (e.has<world::TransformComponent>()) {
        e.remove<world::TransformComponent>();
    }
    if (e.has<world::WorldTransformComponent>()) {
        e.remove<world::WorldTransformComponent>();
    }
    if (e.has<physics::PhysicsTransformComponent>()) {
        e.remove<physics::PhysicsTransformComponent>();
    }
    if (world != nullptr) {
        world->setTransformDirty(true);
    }
}

void quatToEulerDegrees(const Quat& qIn, float outEuler[3]) {
    Quat q = qIn.normalized();
    constexpr float kRadToDeg = 57.29577951308232F;

    // Pitch (X-axis rotation)
    float sinp = 2.0F * ((q.w * q.x) - (q.y * q.z));
    if (std::abs(sinp) >= 1.0F) {
        outEuler[0] = std::copysign(90.0F, sinp);
    } else {
        outEuler[0] = std::asin(sinp) * kRadToDeg;
    }

    // Yaw (Y-axis rotation)
    float siny_cosp = 2.0F * ((q.w * q.y) + (q.x * q.z));
    float cosy_cosp = 1.0F - (2.0F * ((q.x * q.x) + (q.y * q.y)));
    outEuler[1] = std::atan2(siny_cosp, cosy_cosp) * kRadToDeg;

    // Roll (Z-axis rotation)
    float sinr_cosp = 2.0F * ((q.w * q.z) + (q.x * q.y));
    float cosr_cosp = 1.0F - (2.0F * ((q.x * q.x) + (q.z * q.z)));
    outEuler[2] = std::atan2(sinr_cosp, cosr_cosp) * kRadToDeg;
}

Quat eulerDegreesToQuat(const float euler[3]) {
    constexpr float kDegToRad = 0.017453292519943295F;
    Quat qx = Quat::fromAxisAngle(Vec3(1.0F, 0.0F, 0.0F), euler[0] * kDegToRad);
    Quat qy = Quat::fromAxisAngle(Vec3(0.0F, 1.0F, 0.0F), euler[1] * kDegToRad);
    Quat qz = Quat::fromAxisAngle(Vec3(0.0F, 0.0F, 1.0F), euler[2] * kDegToRad);
    return (qy * qx * qz).normalized();
}

struct Vec3MixedState {
    bool x{false};
    bool y{false};
    bool z{false};
};

bool drawVec3Property(const char* label, float values[3], float resetValue = 0.0F,
                      float speed = 0.1F, float minValue = -1e9F, float maxValue = 1e9F,
                      Vec3MixedState mixed = {}, bool* outModX = nullptr, bool* outModY = nullptr,
                      bool* outModZ = nullptr) {
    const bool mixedArr[3] = {mixed.x, mixed.y, mixed.z};
    return drawVec3Control(label, values, resetValue, speed, minValue, maxValue, mixedArr, outModX,
                           outModY, outModZ);
}

} // namespace

void InspectorPanel::draw(EditorContext& ctx) {
    ENG_CPU_PROFILE_SCOPE(InspectorPanel);
    if (!isOpen_) {
        return;
    }

    if (ImGui::Begin(getDisplayName().data(), &isOpen_)) {
        // Filter alive selected entities
        std::vector<world::EntityHandle> selected;
        if (ctx.world != nullptr && ctx.selection != nullptr) {
            for (auto h : ctx.selection->getSelectedEntities()) {
                if (h.isValid() && ctx.world->isAlive(h)) {
                    selected.push_back(h);
                }
            }
        }

        if (selected.size() > 1) {
            flecs::world& ecs = ctx.world->getRawWorld();

            // Multi-selection Header
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0F, 4.0F));
            ImGui::TextDisabled("Multi-Selection");
            ImGui::SameLine();
            ImGui::Text("%zu Entities Selected", selected.size());
            ImGui::PopStyleVar();

            ImGui::Separator();
            ImGui::Spacing();

            // Collapsible entities list
            if (ImGui::CollapsingHeader("Selected Entities List")) {
                ImGui::BeginChild("MultiSelectionList", ImVec2(0.0F, 110.0F), true);
                for (auto h : selected) {
                    std::string_view nameSv =
                        ctx.world != nullptr ? ctx.world->getEntityName(h) : "";
                    char fallbackName[64];
                    const char* entityName = nullptr;
                    if (!nameSv.empty()) {
                        const size_t copyLen = std::min(nameSv.size(), sizeof(fallbackName) - 1);
                        std::memcpy(fallbackName, nameSv.data(), copyLen);
                        fallbackName[copyLen] = '\0';
                        entityName = fallbackName;
                    } else {
                        std::snprintf(fallbackName, sizeof(fallbackName), "Entity #%llu",
                                      static_cast<unsigned long long>(h.id));
                        entityName = fallbackName;
                    }
                    ImGui::BulletText("%s (#%llu)", entityName,
                                      static_cast<unsigned long long>(h.id));
                }
                ImGui::EndChild();
                ImGui::Spacing();
            }

            // Common components detection
            bool allHaveTransform = true;
            bool allHaveRigidBody = true;
            bool allHaveCollider = true;
            bool allHaveScript = true;

            for (auto h : selected) {
                flecs::entity e = ecs.entity(h.id);
                if (!e.has<world::TransformComponent>() &&
                    !e.has<physics::PhysicsTransformComponent>()) {
                    allHaveTransform = false;
                }
                if (!e.has<physics::RigidBodyComponent>()) {
                    allHaveRigidBody = false;
                }
                if (!e.has<physics::ColliderComponent>()) {
                    allHaveCollider = false;
                }
                if (!e.has<script::ScriptComponent>()) {
                    allHaveScript = false;
                }
            }

            // 1. Multi-Selection Transform Card
            if (allHaveTransform) {
                bool removeMultiTransform = false;
                bool headerOpen =
                    ImGui::CollapsingHeader("Transform##Multi", ImGuiTreeNodeFlags_DefaultOpen);
                if (ImGui::BeginPopupContextItem("TransformMultiCtx")) {
                    if (ImGui::MenuItem("Reset Transform for All")) {
                        for (auto h : selected) {
                            resetEntityTransform(ctx.world, ecs.entity(h.id));
                        }
                    }
                    ImGui::Separator();
                    if (ImGui::MenuItem("Remove Component from All")) {
                        removeMultiTransform = true;
                    }
                    ImGui::EndPopup();
                }

                if (headerOpen) {
                    Transform firstTr = getEntityLocalTransform(ecs.entity(selected[0].id));
                    Vec3 firstPos = firstTr.position;
                    Quat firstRot = firstTr.rotation;
                    Vec3 firstScl = firstTr.scale;

                    Vec3MixedState mixedPos{false, false, false};
                    Vec3MixedState mixedRot{false, false, false};
                    Vec3MixedState mixedScl{false, false, false};

                    float firstRotEuler[3];
                    quatToEulerDegrees(firstRot, firstRotEuler);

                    for (size_t i = 1; i < selected.size(); ++i) {
                        Transform tcTr = getEntityLocalTransform(ecs.entity(selected[i].id));
                        if (std::abs(tcTr.position.x - firstPos.x) > 1e-4F) {
                            mixedPos.x = true;
                        }
                        if (std::abs(tcTr.position.y - firstPos.y) > 1e-4F) {
                            mixedPos.y = true;
                        }
                        if (std::abs(tcTr.position.z - firstPos.z) > 1e-4F) {
                            mixedPos.z = true;
                        }

                        float euler[3];
                        quatToEulerDegrees(tcTr.rotation, euler);
                        if (std::abs(euler[0] - firstRotEuler[0]) > 0.1F) {
                            mixedRot.x = true;
                        }
                        if (std::abs(euler[1] - firstRotEuler[1]) > 0.1F) {
                            mixedRot.y = true;
                        }
                        if (std::abs(euler[2] - firstRotEuler[2]) > 0.1F) {
                            mixedRot.z = true;
                        }

                        if (std::abs(tcTr.scale.x - firstScl.x) > 1e-4F) {
                            mixedScl.x = true;
                        }
                        if (std::abs(tcTr.scale.y - firstScl.y) > 1e-4F) {
                            mixedScl.y = true;
                        }
                        if (std::abs(tcTr.scale.z - firstScl.z) > 1e-4F) {
                            mixedScl.z = true;
                        }
                    }

                    float posVals[3] = {firstPos.x, firstPos.y, firstPos.z};
                    bool modPosX = false;
                    bool modPosY = false;
                    bool modPosZ = false;
                    if (drawVec3Property("Position", posVals, 0.0F, 0.05F, -1e9F, 1e9F, mixedPos,
                                         &modPosX, &modPosY, &modPosZ)) {
                        for (auto h : selected) {
                            auto e = ecs.entity(h.id);
                            Transform tr = getEntityLocalTransform(e);
                            if (modPosX) {
                                tr.position.x = posVals[0];
                            }
                            if (modPosY) {
                                tr.position.y = posVals[1];
                            }
                            if (modPosZ) {
                                tr.position.z = posVals[2];
                            }
                            setEntityLocalTransform(ctx.world, e, tr);
                        }
                        ctx.markDirty();
                    }

                    float rotVals[3] = {firstRotEuler[0], firstRotEuler[1], firstRotEuler[2]};
                    bool modRotX = false;
                    bool modRotY = false;
                    bool modRotZ = false;
                    if (drawVec3Property("Rotation", rotVals, 0.0F, 0.5F, -1e9F, 1e9F, mixedRot,
                                         &modRotX, &modRotY, &modRotZ)) {
                        for (auto h : selected) {
                            auto e = ecs.entity(h.id);
                            Transform tr = getEntityLocalTransform(e);
                            float curEuler[3];
                            quatToEulerDegrees(tr.rotation, curEuler);
                            if (modRotX) {
                                curEuler[0] = rotVals[0];
                            }
                            if (modRotY) {
                                curEuler[1] = rotVals[1];
                            }
                            if (modRotZ) {
                                curEuler[2] = rotVals[2];
                            }
                            tr.rotation = eulerDegreesToQuat(curEuler);
                            setEntityLocalTransform(ctx.world, e, tr);
                        }
                        ctx.markDirty();
                    }

                    float sclVals[3] = {firstScl.x, firstScl.y, firstScl.z};
                    bool modSclX = false;
                    bool modSclY = false;
                    bool modSclZ = false;
                    if (drawVec3Property("Scale", sclVals, 1.0F, 0.05F, 0.001F, 1000.0F, mixedScl,
                                         &modSclX, &modSclY, &modSclZ)) {
                        for (auto h : selected) {
                            auto e = ecs.entity(h.id);
                            Transform tr = getEntityLocalTransform(e);
                            if (modSclX) {
                                tr.scale.x = std::max(0.001F, sclVals[0]);
                            }
                            if (modSclY) {
                                tr.scale.y = std::max(0.001F, sclVals[1]);
                            }
                            if (modSclZ) {
                                tr.scale.z = std::max(0.001F, sclVals[2]);
                            }
                            setEntityLocalTransform(ctx.world, e, tr);
                        }
                        ctx.markDirty();
                    }

                    ImGui::Spacing();
                    if (ImGui::SmallButton("Remove Transform from All")) {
                        removeMultiTransform = true;
                    }
                }
                if (removeMultiTransform) {
                    for (auto h : selected) {
                        removeEntityTransform(ctx.world, ecs.entity(h.id));
                    }
                    ctx.markDirty();
                }
            }

            // 2. Multi-Selection Rigid Body Card
            if (allHaveRigidBody) {
                bool removeMultiRb = false;
                bool headerOpen =
                    ImGui::CollapsingHeader("Rigid Body##Multi", ImGuiTreeNodeFlags_DefaultOpen);
                if (ImGui::BeginPopupContextItem("RigidBodyMultiCtx")) {
                    if (ImGui::MenuItem("Reset to Dynamic for All")) {
                        for (auto h : selected) {
                            ecs.entity(h.id).set<physics::RigidBodyComponent>({
                                .bodyHandle = {},
                                .motionType = physics::MotionType::Dynamic,
                                .collisionLayer = physics::CollisionLayer::kMoving,
                            });
                        }
                        ctx.markDirty();
                    }
                    ImGui::Separator();
                    if (ImGui::MenuItem("Remove Component from All")) {
                        removeMultiRb = true;
                    }
                    ImGui::EndPopup();
                }

                if (headerOpen) {
                    auto* firstRb = ecs.entity(selected[0].id).get<physics::RigidBodyComponent>();
                    bool sameMotion = true;
                    bool sameLayer = true;
                    for (size_t i = 1; i < selected.size(); ++i) {
                        auto* rb = ecs.entity(selected[i].id).get<physics::RigidBodyComponent>();
                        if (rb->motionType != firstRb->motionType) {
                            sameMotion = false;
                        }
                        if (rb->collisionLayer != firstRb->collisionLayer) {
                            sameLayer = false;
                        }
                    }

                    ImGui::Columns(2, nullptr, false);
                    ImGui::SetColumnWidth(0, ThemeMetrics::kPropertyLabelWidth);
                    ImGui::TextDisabled("Motion Type");
                    ImGui::NextColumn();

                    int motionIdx =
                        sameMotion ? ((firstRb->motionType == physics::MotionType::Static)      ? 0
                                      : (firstRb->motionType == physics::MotionType::Kinematic) ? 1
                                                                                                : 2)
                                   : 3;
                    const char* motions[] = {"Static", "Kinematic", "Dynamic", "--- (Mixed)"};
                    ImGui::SetNextItemWidth(-1.0F);
                    if (ImGui::Combo("##MotionTypeComboMulti", &motionIdx, motions,
                                     sameMotion ? 3 : 4)) {
                        if (motionIdx < 3) {
                            auto newMotion = (motionIdx == 0)   ? physics::MotionType::Static
                                             : (motionIdx == 1) ? physics::MotionType::Kinematic
                                                                : physics::MotionType::Dynamic;
                            for (auto h : selected) {
                                auto* rb = ecs.entity(h.id).get_mut<physics::RigidBodyComponent>();
                                rb->motionType = newMotion;
                                ecs.entity(h.id).modified<physics::RigidBodyComponent>();
                            }
                            ctx.markDirty();
                        }
                    }
                    ImGui::Columns(1);

                    ImGui::Columns(2, nullptr, false);
                    ImGui::SetColumnWidth(0, ThemeMetrics::kPropertyLabelWidth);
                    ImGui::TextDisabled("Collision Layer");
                    ImGui::NextColumn();

                    int layerIdx =
                        sameLayer ? std::min(static_cast<int>(firstRb->collisionLayer), 3) : 4;
                    const char* layers[] = {"0: Static Geometry", "1: Moving Dynamics", "2: Player",
                                            "3: Trigger Volumes", "--- (Mixed)"};
                    ImGui::SetNextItemWidth(-1.0F);
                    if (ImGui::Combo("##CollisionLayerComboMulti", &layerIdx, layers,
                                     sameLayer ? 4 : 5)) {
                        if (layerIdx < 4) {
                            for (auto h : selected) {
                                auto* rb = ecs.entity(h.id).get_mut<physics::RigidBodyComponent>();
                                rb->collisionLayer = static_cast<uint16_t>(layerIdx);
                                ecs.entity(h.id).modified<physics::RigidBodyComponent>();
                            }
                            ctx.markDirty();
                        }
                    }
                    ImGui::Columns(1);

                    ImGui::Spacing();
                    if (ImGui::SmallButton("Remove Rigid Body from All")) {
                        removeMultiRb = true;
                    }
                }
                if (removeMultiRb) {
                    for (auto h : selected) {
                        ecs.entity(h.id).remove<physics::RigidBodyComponent>();
                    }
                    ctx.markDirty();
                }
            }

            // 3. Multi-Selection Collider Card
            if (allHaveCollider) {
                bool removeMultiCollider = false;
                bool headerOpen =
                    ImGui::CollapsingHeader("Collider##Multi", ImGuiTreeNodeFlags_DefaultOpen);
                if (ImGui::BeginPopupContextItem("ColliderMultiCtx")) {
                    if (ImGui::MenuItem("Reset to Default Box for All")) {
                        for (auto h : selected) {
                            ecs.entity(h.id).set<physics::ColliderComponent>({
                                .desc = physics::ColliderDesc::makeBox(Vec3(0.5F, 0.5F, 0.5F)),
                            });
                        }
                        ctx.markDirty();
                    }
                    ImGui::Separator();
                    if (ImGui::MenuItem("Remove Component from All")) {
                        removeMultiCollider = true;
                    }
                    ImGui::EndPopup();
                }

                if (headerOpen) {
                    auto* firstCc = ecs.entity(selected[0].id).get<physics::ColliderComponent>();
                    bool sameShape = true;
                    for (size_t i = 1; i < selected.size(); ++i) {
                        auto* cc = ecs.entity(selected[i].id).get<physics::ColliderComponent>();
                        if (cc->desc.type != firstCc->desc.type) {
                            sameShape = false;
                        }
                    }

                    ImGui::Columns(2, nullptr, false);
                    ImGui::SetColumnWidth(0, ThemeMetrics::kPropertyLabelWidth);
                    ImGui::TextDisabled("Shape");
                    ImGui::NextColumn();

                    int shapeIdx =
                        sameShape ? ((firstCc->desc.type == physics::ColliderType::Box)      ? 0
                                     : (firstCc->desc.type == physics::ColliderType::Sphere) ? 1
                                                                                             : 2)
                                  : 3;
                    const char* shapes[] = {"Box", "Sphere", "Capsule", "--- (Mixed)"};
                    ImGui::SetNextItemWidth(-1.0F);
                    if (ImGui::Combo("##ColliderShapeComboMulti", &shapeIdx, shapes,
                                     sameShape ? 3 : 4)) {
                        if (shapeIdx < 3) {
                            auto newType = (shapeIdx == 0)   ? physics::ColliderType::Box
                                           : (shapeIdx == 1) ? physics::ColliderType::Sphere
                                                             : physics::ColliderType::Capsule;
                            for (auto h : selected) {
                                auto* cc = ecs.entity(h.id).get_mut<physics::ColliderComponent>();
                                cc->desc.type = newType;
                                ecs.entity(h.id).modified<physics::ColliderComponent>();
                            }
                            ctx.markDirty();
                        }
                    }
                    ImGui::Columns(1);

                    ImGui::Spacing();
                    if (ImGui::SmallButton("Remove Collider from All")) {
                        removeMultiCollider = true;
                    }
                }
                if (removeMultiCollider) {
                    for (auto h : selected) {
                        ecs.entity(h.id).remove<physics::ColliderComponent>();
                    }
                    ctx.markDirty();
                }
            }

            // 4. Multi-Selection Script Card
            if (allHaveScript) {
                bool removeMultiScript = false;
                bool headerOpen = ImGui::CollapsingHeader("Script Component##Multi",
                                                          ImGuiTreeNodeFlags_DefaultOpen);
                if (ImGui::BeginPopupContextItem("ScriptMultiCtx")) {
                    if (ImGui::MenuItem("Clear Routine for All")) {
                        for (auto h : selected) {
                            auto* sc = ecs.entity(h.id).get_mut<script::ScriptComponent>();
                            sc->scriptName[0] = '\0';
                            ecs.entity(h.id).modified<script::ScriptComponent>();
                        }
                        ctx.markDirty();
                    }
                    ImGui::Separator();
                    if (ImGui::MenuItem("Remove Component from All")) {
                        removeMultiScript = true;
                    }
                    ImGui::EndPopup();
                }

                if (headerOpen) {
                    auto* firstSc = ecs.entity(selected[0].id).get<script::ScriptComponent>();
                    bool sameRoutine = true;
                    bool sameEnabled = true;
                    for (size_t i = 1; i < selected.size(); ++i) {
                        auto* sc = ecs.entity(selected[i].id).get<script::ScriptComponent>();
                        if (std::strcmp(sc->scriptName, firstSc->scriptName) != 0) {
                            sameRoutine = false;
                        }
                        if (sc->enabled != firstSc->enabled) {
                            sameEnabled = false;
                        }
                    }

                    // Routine Name
                    char scriptBuf[64];
                    std::strncpy(scriptBuf, sameRoutine ? firstSc->scriptName : "",
                                 sizeof(scriptBuf) - 1);
                    scriptBuf[sizeof(scriptBuf) - 1] = '\0';

                    ImGui::Columns(2, nullptr, false);
                    ImGui::SetColumnWidth(0, ThemeMetrics::kPropertyLabelWidth);
                    ImGui::TextDisabled("Routine");
                    ImGui::NextColumn();
                    ImGui::SetNextItemWidth(-1.0F);
                    if (ImGui::InputTextWithHint("##ScriptRoutineInputMulti",
                                                 sameRoutine ? "e.g. on_update"
                                                             : "--- (Mixed Values) ---",
                                                 scriptBuf, sizeof(scriptBuf))) {
                        for (auto h : selected) {
                            auto* sc = ecs.entity(h.id).get_mut<script::ScriptComponent>();
                            std::strncpy(sc->scriptName, scriptBuf, sizeof(sc->scriptName) - 1);
                            sc->scriptName[sizeof(sc->scriptName) - 1] = '\0';
                            ecs.entity(h.id).modified<script::ScriptComponent>();
                        }
                        ctx.markDirty();
                    }
                    ImGui::Columns(1);

                    // Status
                    ImGui::Columns(2, nullptr, false);
                    ImGui::SetColumnWidth(0, ThemeMetrics::kPropertyLabelWidth);
                    ImGui::TextDisabled("Status");
                    ImGui::NextColumn();
                    bool enabled = sameEnabled ? firstSc->enabled : false;
                    if (ImGui::Checkbox("Enabled##ScriptActiveMulti", &enabled)) {
                        for (auto h : selected) {
                            auto* sc = ecs.entity(h.id).get_mut<script::ScriptComponent>();
                            sc->enabled = enabled;
                            ecs.entity(h.id).modified<script::ScriptComponent>();
                        }
                        ctx.markDirty();
                    }
                    ImGui::SameLine();
                    const auto& theme = getActiveThemeColors();
                    if (!sameEnabled) {
                        ImGui::TextColored(toImVec4(theme.statusWarning), "[Mixed]");
                    } else if (!enabled) {
                        ImGui::TextColored(toImVec4(theme.statusError), "[Disabled]");
                    } else {
                        ImGui::TextColored(toImVec4(theme.statusSuccess), "[Active]");
                    }
                    ImGui::Columns(1);

                    ImGui::Spacing();
                    if (ImGui::SmallButton("Remove Script Component from All")) {
                        removeMultiScript = true;
                    }
                }
                if (removeMultiScript) {
                    for (auto h : selected) {
                        ecs.entity(h.id).remove<script::ScriptComponent>();
                    }
                    ctx.markDirty();
                }
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            // Batch Add Component Dropdown Button
            if (ImGui::Button("+ Add Component (To All)", ImVec2(-1.0F, 28.0F))) {
                ImGui::OpenPopup("AddMultiComponentPopup");
            }
            if (ImGui::BeginPopup("AddMultiComponentPopup")) {
                ImGui::TextDisabled("Physics");
                if (ImGui::MenuItem("Transform", nullptr, false, !allHaveTransform)) {
                    for (auto h : selected) {
                        auto e = ecs.entity(h.id);
                        if (!e.has<world::TransformComponent>()) {
                            e.set<world::TransformComponent>({});
                        }
                        if (!e.has<physics::PhysicsTransformComponent>()) {
                            e.set<physics::PhysicsTransformComponent>({});
                        }
                    }
                    ctx.markDirty();
                }
                if (ImGui::MenuItem("Rigid Body", nullptr, false, !allHaveRigidBody)) {
                    for (auto h : selected) {
                        auto e = ecs.entity(h.id);
                        if (!e.has<physics::RigidBodyComponent>()) {
                            e.set<physics::RigidBodyComponent>({
                                .bodyHandle = {},
                                .motionType = physics::MotionType::Dynamic,
                                .collisionLayer = physics::CollisionLayer::kMoving,
                            });
                        }
                    }
                    ctx.markDirty();
                }
                if (ImGui::MenuItem("Collider", nullptr, false, !allHaveCollider)) {
                    for (auto h : selected) {
                        auto e = ecs.entity(h.id);
                        if (!e.has<physics::ColliderComponent>()) {
                            e.set<physics::ColliderComponent>({
                                .desc = physics::ColliderDesc::makeBox(Vec3(0.5F, 0.5F, 0.5F)),
                            });
                        }
                    }
                    ctx.markDirty();
                }

                ImGui::Separator();
                ImGui::TextDisabled("Scripting");
                if (ImGui::MenuItem("Script Component", nullptr, false, !allHaveScript)) {
                    for (auto h : selected) {
                        auto e = ecs.entity(h.id);
                        if (!e.has<script::ScriptComponent>()) {
                            e.set<script::ScriptComponent>({
                                .scriptName = "",
                                .enabled = true,
                                .updateInterval = 0.0f,
                                .timeSinceLastUpdate = 0.0f,
                            });
                        }
                    }
                    ctx.markDirty();
                }
                ImGui::EndPopup();
            }

            ImGui::Spacing();
            if (ImGui::Button("Clear Selection", ImVec2(-1.0F, 24.0F))) {
                ctx.selection->clear();
                ctx.selectedEntityId = 0;
            }

            ImGui::Spacing();
            const auto& theme = getActiveThemeColors();
            ImGui::PushStyleColor(ImGuiCol_Button, toImVec4(theme.transportStop));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                  toImVec4(theme.transportStop.withAlpha(0.85F)));
            ImGui::PushStyleColor(ImGuiCol_Text, toImVec4(theme.textInverse));
            char deleteBtnBuf[64];
            std::snprintf(deleteBtnBuf, sizeof(deleteBtnBuf), "Delete Selected Entities (%zu)",
                          selected.size());
            if (ImGui::Button(deleteBtnBuf, ImVec2(-1.0F, ThemeMetrics::kButtonHeightStandard))) {
                for (auto h : selected) {
                    ctx.world->destroyEntity(h);
                }
                ctx.selection->clear();
                ctx.selectedEntityId = 0;
                ctx.markDirty();
            }
            ImGui::PopStyleColor(3);
        } else if (ctx.world != nullptr && (selected.size() == 1 || ctx.selectedEntityId != 0)) {
            uint64_t targetId = (selected.size() == 1) ? selected[0].id : ctx.selectedEntityId;
            ctx.selectedEntityId = targetId;
            world::EntityHandle selectedHandle(targetId);
            if (ctx.world->isAlive(selectedHandle)) {
                flecs::world& ecs = ctx.world->getRawWorld();
                flecs::entity e = ecs.entity(targetId);

                // Entity Header
                const auto& theme = getActiveThemeColors();
                if (ctx.isRuntimeActive) {
                    drawStatusPill("RUNTIME SIMULATION ENTITY", theme.statusSuccess);
                    ImGui::SameLine();
                    ImGui::TextDisabled("(Ephemeral)");
                }
                std::string_view nameSv =
                    ctx.world != nullptr ? ctx.world->getEntityName(world::EntityHandle(e.id()))
                                         : "";
                char nameBuf[64];
                if (!nameSv.empty()) {
                    const size_t copyLen = std::min(nameSv.size(), sizeof(nameBuf) - 1);
                    std::memcpy(nameBuf, nameSv.data(), copyLen);
                    nameBuf[copyLen] = '\0';
                } else {
                    std::snprintf(nameBuf, sizeof(nameBuf), "Unnamed Entity");
                }

                const char* entityIcon =
                    e.has<render::MeshComponent>()
                        ? EditorIcons::kMesh
                        : (e.has<physics::RigidBodyComponent>() ? EditorIcons::kPhysics
                                                                : EditorIcons::kFile);

                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0F, 4.0F));
                ImGui::AlignTextToFramePadding();
                ImGui::Text("%s", entityIcon);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 75.0F);
                if (ImGui::InputText("##EntityNameInput", nameBuf, sizeof(nameBuf),
                                     ImGuiInputTextFlags_EnterReturnsTrue) ||
                    ImGui::IsItemDeactivatedAfterEdit()) {
                    ctx.world->setEntityName(world::EntityHandle(e.id()), nameBuf);
                    ctx.markDirty();
                }
                ImGui::SameLine();
                char idBuf[32];
                std::snprintf(idBuf, sizeof(idBuf), "#%llu",
                              static_cast<unsigned long long>(e.id()));
                drawBadge(idBuf, theme.surfaceElevated, theme.textSecondary);
                ImGui::PopStyleVar();

                // Component Chips Tag List
                ImGui::Spacing();
                ImGui::TextColored(toImVec4(theme.textMuted), "Components:");
                ImGui::SameLine();
                if (e.has<world::TransformComponent>() ||
                    e.has<physics::PhysicsTransformComponent>()) {
                    drawBadge("Transform", theme.accentPrimary);
                    ImGui::SameLine();
                }
                if (e.has<physics::RigidBodyComponent>()) {
                    drawBadge("RigidBody", theme.badgePhysics);
                    ImGui::SameLine();
                }
                if (e.has<physics::ColliderComponent>()) {
                    drawBadge("Collider", theme.statusWarning);
                    ImGui::SameLine();
                }
                if (e.has<render::MeshComponent>()) {
                    drawBadge("Mesh", theme.badgeGlb);
                    ImGui::SameLine();
                }
                if (e.has<script::ScriptComponent>()) {
                    drawBadge("Script", theme.badgeScript);
                    ImGui::SameLine();
                }
                ImGui::NewLine();

                ImGui::Separator();
                ImGui::Spacing();

                // 1. Transform Component Card
                bool removeTransform = false;
                if (e.has<world::TransformComponent>() ||
                    e.has<physics::PhysicsTransformComponent>()) {
                    bool headerOpen =
                        ImGui::CollapsingHeader("Transform", ImGuiTreeNodeFlags_DefaultOpen);
                    if (ImGui::BeginPopupContextItem("TransformHeaderCtx")) {
                        if (ImGui::MenuItem("Reset Transform")) {
                            resetEntityTransform(ctx.world, e);
                            if (ctx.world != nullptr) {
                                world::updateHierarchyTransforms(*ctx.world);
                            }
                            ctx.markDirty();
                        }
                        ImGui::Separator();
                        if (ImGui::MenuItem("Remove Component")) {
                            removeTransform = true;
                        }
                        ImGui::EndPopup();
                    }

                    if (headerOpen) {
                        Transform curTr = getEntityLocalTransform(e);
                        bool changed = false;

                        // Position
                        float pos[3] = {curTr.position.x, curTr.position.y, curTr.position.z};
                        if (drawVec3Property("Position", pos, 0.0F, 0.05F)) {
                            curTr.position = Vec3(pos[0], pos[1], pos[2]);
                            changed = true;
                        }

                        // Display Euler angles in degrees
                        float rot[3]{0.0F, 0.0F, 0.0F};
                        quatToEulerDegrees(curTr.rotation, rot);
                        if (drawVec3Property("Rotation", rot, 0.0F, 0.5F)) {
                            curTr.rotation = eulerDegreesToQuat(rot);
                            changed = true;
                        }

                        // Scale with minimum positive threshold
                        float scl[3] = {curTr.scale.x, curTr.scale.y, curTr.scale.z};
                        if (drawVec3Property("Scale", scl, 1.0F, 0.05F, 0.001F, 1000.0F)) {
                            if (scl[0] < 0.001F) {
                                scl[0] = 0.001F;
                            }
                            if (scl[1] < 0.001F) {
                                scl[1] = 0.001F;
                            }
                            if (scl[2] < 0.001F) {
                                scl[2] = 0.001F;
                            }
                            curTr.scale = Vec3(scl[0], scl[1], scl[2]);
                            changed = true;
                        }

                        if (changed) {
                            setEntityLocalTransform(ctx.world, e, curTr);
                            if (ctx.world != nullptr) {
                                world::updateHierarchyTransforms(*ctx.world);
                            }
                            ctx.markDirty();
                        }

                        ImGui::Spacing();
                        if (ImGui::SmallButton("Remove Transform")) {
                            removeTransform = true;
                        }
                    }
                }
                if (removeTransform) {
                    removeEntityTransform(ctx.world, e);
                    if (ctx.world != nullptr) {
                        world::updateHierarchyTransforms(*ctx.world);
                    }
                    ctx.markDirty();
                }

                // 2. Rigid Body Component Card
                bool removeRigidBody = false;
                if (e.has<physics::RigidBodyComponent>()) {
                    bool headerOpen =
                        ImGui::CollapsingHeader("Rigid Body", ImGuiTreeNodeFlags_DefaultOpen);
                    if (ImGui::BeginPopupContextItem("RigidBodyHeaderCtx")) {
                        if (ImGui::MenuItem("Reset to Dynamic")) {
                            e.set<physics::RigidBodyComponent>({
                                .bodyHandle = {},
                                .motionType = physics::MotionType::Dynamic,
                                .collisionLayer = physics::CollisionLayer::kMoving,
                            });
                        }
                        ImGui::Separator();
                        if (ImGui::MenuItem("Remove Component")) {
                            removeRigidBody = true;
                        }
                        ImGui::EndPopup();
                    }

                    if (headerOpen) {
                        auto* rb = e.get_mut<physics::RigidBodyComponent>();

                        ImGui::Columns(2, nullptr, false);
                        ImGui::SetColumnWidth(0, ThemeMetrics::kPropertyLabelWidth);
                        ImGui::TextDisabled("Motion Type");
                        ImGui::NextColumn();

                        int motionIdx = (rb->motionType == physics::MotionType::Static)      ? 0
                                        : (rb->motionType == physics::MotionType::Kinematic) ? 1
                                                                                             : 2;
                        const char* motions[] = {"Static", "Kinematic", "Dynamic"};
                        ImGui::SetNextItemWidth(-1.0F);
                        if (ImGui::Combo("##MotionTypeCombo", &motionIdx, motions, 3)) {
                            rb->motionType = (motionIdx == 0)   ? physics::MotionType::Static
                                             : (motionIdx == 1) ? physics::MotionType::Kinematic
                                                                : physics::MotionType::Dynamic;
                            e.modified<physics::RigidBodyComponent>();
                            ctx.markDirty();
                        }
                        ImGui::Columns(1);

                        ImGui::Columns(2, nullptr, false);
                        ImGui::SetColumnWidth(0, ThemeMetrics::kPropertyLabelWidth);
                        ImGui::TextDisabled("Collision Layer");
                        ImGui::NextColumn();

                        const char* layers[] = {"0: Static Geometry", "1: Moving Dynamics",
                                                "2: Player", "3: Trigger Volumes"};
                        int layerIdx = std::min(static_cast<int>(rb->collisionLayer), 3);
                        ImGui::SetNextItemWidth(-1.0F);
                        if (ImGui::Combo("##CollisionLayerCombo", &layerIdx, layers, 4)) {
                            rb->collisionLayer = static_cast<uint16_t>(layerIdx);
                            e.modified<physics::RigidBodyComponent>();
                            ctx.markDirty();
                        }
                        ImGui::Columns(1);

                        ImGui::Spacing();
                        if (ImGui::SmallButton("Remove Rigid Body")) {
                            removeRigidBody = true;
                        }
                    }
                }
                if (removeRigidBody) {
                    e.remove<physics::RigidBodyComponent>();
                    ctx.markDirty();
                }

                // 3. Collider Component Card
                bool removeCollider = false;
                if (e.has<physics::ColliderComponent>()) {
                    bool headerOpen =
                        ImGui::CollapsingHeader("Collider", ImGuiTreeNodeFlags_DefaultOpen);
                    if (ImGui::BeginPopupContextItem("ColliderHeaderCtx")) {
                        if (ImGui::MenuItem("Reset to Default Box")) {
                            e.set<physics::ColliderComponent>({
                                .desc = physics::ColliderDesc::makeBox(Vec3(0.5F, 0.5F, 0.5F)),
                            });
                        }
                        ImGui::Separator();
                        if (ImGui::MenuItem("Remove Component")) {
                            removeCollider = true;
                        }
                        ImGui::EndPopup();
                    }

                    if (headerOpen) {
                        auto* cc = e.get_mut<physics::ColliderComponent>();
                        bool changed = false;

                        // Collider Type Combo
                        ImGui::Columns(2, nullptr, false);
                        ImGui::SetColumnWidth(0, ThemeMetrics::kPropertyLabelWidth);
                        ImGui::TextDisabled("Shape");
                        ImGui::NextColumn();

                        int shapeIdx = (cc->desc.type == physics::ColliderType::Box)      ? 0
                                       : (cc->desc.type == physics::ColliderType::Sphere) ? 1
                                                                                          : 2;
                        const char* shapes[] = {"Box", "Sphere", "Capsule"};
                        ImGui::SetNextItemWidth(-1.0F);
                        if (ImGui::Combo("##ColliderShapeCombo", &shapeIdx, shapes, 3)) {
                            cc->desc.type = (shapeIdx == 0)   ? physics::ColliderType::Box
                                            : (shapeIdx == 1) ? physics::ColliderType::Sphere
                                                              : physics::ColliderType::Capsule;
                            changed = true;
                        }
                        ImGui::Columns(1);

                        // Shape-specific parameters
                        if (cc->desc.type == physics::ColliderType::Box) {
                            float ext[3] = {cc->desc.halfExtents.x, cc->desc.halfExtents.y,
                                            cc->desc.halfExtents.z};
                            if (drawVec3Property("Half Extents", ext, 0.5F, 0.05F, 0.01F,
                                                 1000.0F)) {
                                if (ext[0] < 0.01F) {
                                    ext[0] = 0.01F;
                                }
                                if (ext[1] < 0.01F) {
                                    ext[1] = 0.01F;
                                }
                                if (ext[2] < 0.01F) {
                                    ext[2] = 0.01F;
                                }
                                cc->desc.halfExtents = Vec3(ext[0], ext[1], ext[2]);
                                changed = true;
                            }
                        } else if (cc->desc.type == physics::ColliderType::Sphere) {
                            ImGui::Columns(2, nullptr, false);
                            ImGui::SetColumnWidth(0, ThemeMetrics::kPropertyLabelWidth);
                            ImGui::TextDisabled("Radius");
                            ImGui::NextColumn();
                            ImGui::SetNextItemWidth(-1.0F);
                            float radius = cc->desc.radius;
                            if (ImGui::DragFloat("##ColliderRadius", &radius, 0.05F, 0.01F, 1000.0F,
                                                 "%.2f m")) {
                                if (radius < 0.01F) {
                                    radius = 0.01F;
                                }
                                cc->desc.radius = radius;
                                changed = true;
                            }
                            ImGui::Columns(1);
                        } else if (cc->desc.type == physics::ColliderType::Capsule) {
                            ImGui::Columns(2, nullptr, false);
                            ImGui::SetColumnWidth(0, ThemeMetrics::kPropertyLabelWidth);
                            ImGui::TextDisabled("Radius");
                            ImGui::NextColumn();
                            ImGui::SetNextItemWidth(-1.0F);
                            float radius = cc->desc.radius;
                            if (ImGui::DragFloat("##CapsuleRadius", &radius, 0.05F, 0.01F, 1000.0F,
                                                 "%.2f m")) {
                                if (radius < 0.01F) {
                                    radius = 0.01F;
                                }
                                cc->desc.radius = radius;
                                changed = true;
                            }
                            ImGui::Columns(1);

                            ImGui::Columns(2, nullptr, false);
                            ImGui::SetColumnWidth(0, ThemeMetrics::kPropertyLabelWidth);
                            ImGui::TextDisabled("Half Height");
                            ImGui::NextColumn();
                            ImGui::SetNextItemWidth(-1.0F);
                            float halfH = cc->desc.halfHeight;
                            if (ImGui::DragFloat("##CapsuleHalfH", &halfH, 0.05F, 0.01F, 1000.0F,
                                                 "%.2f m")) {
                                if (halfH < 0.01F) {
                                    halfH = 0.01F;
                                }
                                cc->desc.halfHeight = halfH;
                                changed = true;
                            }
                            ImGui::Columns(1);
                        }

                        // Local Center Offset
                        float offset[3] = {cc->desc.offset.x, cc->desc.offset.y, cc->desc.offset.z};
                        if (drawVec3Property("Center Offset", offset, 0.0F, 0.05F)) {
                            cc->desc.offset = Vec3(offset[0], offset[1], offset[2]);
                            changed = true;
                        }

                        if (changed) {
                            e.modified<physics::ColliderComponent>();
                            ctx.markDirty();
                        }

                        ImGui::Spacing();
                        if (ImGui::SmallButton("Remove Collider")) {
                            removeCollider = true;
                        }
                    }
                }
                if (removeCollider) {
                    e.remove<physics::ColliderComponent>();
                    ctx.markDirty();
                }

                // 4. Script Component Card
                bool removeScript = false;
                if (e.has<script::ScriptComponent>()) {
                    bool headerOpen =
                        ImGui::CollapsingHeader("Script Component", ImGuiTreeNodeFlags_DefaultOpen);
                    if (ImGui::BeginPopupContextItem("ScriptHeaderCtx")) {
                        if (ImGui::MenuItem("Clear Routine")) {
                            auto* sc = e.get_mut<script::ScriptComponent>();
                            sc->scriptName[0] = '\0';
                            e.modified<script::ScriptComponent>();
                            ctx.markDirty();
                        }
                        ImGui::Separator();
                        if (ImGui::MenuItem("Remove Component")) {
                            removeScript = true;
                        }
                        ImGui::EndPopup();
                    }

                    if (headerOpen) {
                        auto* sc = e.get_mut<script::ScriptComponent>();

                        // Script Routine Name Input
                        char scriptBuf[64];
                        std::strncpy(scriptBuf, sc->scriptName, sizeof(scriptBuf) - 1);
                        scriptBuf[sizeof(scriptBuf) - 1] = '\0';

                        ImGui::Columns(2, nullptr, false);
                        ImGui::SetColumnWidth(0, ThemeMetrics::kPropertyLabelWidth);
                        ImGui::TextDisabled("Routine");
                        ImGui::NextColumn();
                        ImGui::SetNextItemWidth(-1.0F);
                        if (ImGui::InputTextWithHint("##ScriptRoutineInput", "e.g. on_update",
                                                     scriptBuf, sizeof(scriptBuf))) {
                            std::strncpy(sc->scriptName, scriptBuf, sizeof(sc->scriptName) - 1);
                            sc->scriptName[sizeof(sc->scriptName) - 1] = '\0';
                            e.modified<script::ScriptComponent>();
                            ctx.markDirty();
                        }
                        ImGui::Columns(1);

                        // Script Enabled Checkbox and State Badge
                        ImGui::Columns(2, nullptr, false);
                        ImGui::SetColumnWidth(0, ThemeMetrics::kPropertyLabelWidth);
                        ImGui::TextDisabled("Status");
                        ImGui::NextColumn();
                        bool enabled = sc->enabled;
                        if (ImGui::Checkbox("Enabled##ScriptActive", &enabled)) {
                            sc->enabled = enabled;
                            e.modified<script::ScriptComponent>();
                            ctx.markDirty();
                        }
                        ImGui::SameLine();
                        if (!sc->enabled) {
                            ImGui::TextColored(toImVec4(theme.statusError), "[Disabled]");
                        } else if (sc->scriptName[0] == '\0') {
                            ImGui::TextColored(toImVec4(theme.statusWarning), "[Unassigned]");
                        } else {
                            ImGui::TextColored(toImVec4(theme.statusSuccess), "[Active]");
                        }
                        ImGui::Columns(1);

                        // Update Interval
                        ImGui::Columns(2, nullptr, false);
                        ImGui::SetColumnWidth(0, ThemeMetrics::kPropertyLabelWidth);
                        ImGui::TextDisabled("Interval");
                        ImGui::NextColumn();
                        ImGui::SetNextItemWidth(-1.0F);
                        float interval = sc->updateInterval;
                        if (ImGui::DragFloat("##ScriptInterval", &interval, 0.01F, 0.0F, 10.0F,
                                             "%.3f s")) {
                            if (interval < 0.0F) {
                                interval = 0.0F;
                            }
                            sc->updateInterval = interval;
                            e.modified<script::ScriptComponent>();
                            ctx.markDirty();
                        }
                        ImGui::Columns(1);

                        ImGui::Spacing();
                        if (ImGui::SmallButton("Remove Script Component")) {
                            removeScript = true;
                        }
                    }
                }
                if (removeScript) {
                    e.remove<script::ScriptComponent>();
                    ctx.markDirty();
                }

                // 5. Mesh Component Card
                bool removeMesh = false;
                if (e.has<render::MeshComponent>()) {
                    bool headerOpen =
                        ImGui::CollapsingHeader("Mesh Component", ImGuiTreeNodeFlags_DefaultOpen);
                    if (ImGui::BeginPopupContextItem("MeshHeaderCtx")) {
                        if (ImGui::MenuItem("Remove Component")) {
                            removeMesh = true;
                        }
                        ImGui::EndPopup();
                    }

                    if (headerOpen) {
                        auto* mc = e.get_mut<render::MeshComponent>();

                        // Asset Path Input
                        char pathBuf[128];
                        std::strncpy(pathBuf, mc->assetPath.c_str(), sizeof(pathBuf) - 1);
                        pathBuf[sizeof(pathBuf) - 1] = '\0';

                        ImGui::Columns(2, nullptr, false);
                        ImGui::SetColumnWidth(0, ThemeMetrics::kPropertyLabelWidth);
                        ImGui::TextDisabled("Mesh Asset");
                        ImGui::NextColumn();
                        ImGui::SetNextItemWidth(-1.0F);
                        if (ImGui::InputTextWithHint("##MeshAssetPath",
                                                     "e.g. assets/models/cube.obj", pathBuf,
                                                     sizeof(pathBuf))) {
                            mc->assetPath = pathBuf;
                            mc->meshAsset = render::makeAssetIdFromPath(mc->assetPath);
                            e.modified<render::MeshComponent>();
                            ctx.markDirty();
                        }
                        ImGui::Columns(1);

                        // Mesh Load Status and Stats
                        const render::MeshData* meshData = nullptr;
                        if (ctx.assetManager != nullptr) {
                            meshData = ctx.assetManager->getMeshData(mc->meshAsset);
                            if (meshData == nullptr && !mc->assetPath.empty()) {
                                meshData = ctx.assetManager->getMeshData(mc->assetPath);
                            }
                        }

                        ImGui::Columns(2, nullptr, false);
                        ImGui::SetColumnWidth(0, ThemeMetrics::kPropertyLabelWidth);
                        ImGui::TextDisabled("Status");
                        ImGui::NextColumn();
                        if (mc->assetPath.empty()) {
                            ImGui::TextColored(toImVec4(theme.statusWarning), "[Unassigned]");
                        } else if (meshData != nullptr) {
                            ImGui::TextColored(
                                toImVec4(theme.statusSuccess), "[Loaded] %u verts, %u tris",
                                meshData->getVertexCount(), meshData->getTriangleCount());
                        } else {
                            ImGui::TextColored(toImVec4(theme.statusError), "[Pending/Unloaded]");
                            ImGui::SameLine();
                            if (ctx.assetManager != nullptr && ImGui::SmallButton("Load Now")) {
                                auto loadRes = ctx.assetManager->loadMesh(mc->assetPath);
                                if (loadRes.hasValue()) {
                                    mc->meshAsset = loadRes.value();
                                    e.modified<render::MeshComponent>();
                                    ctx.markDirty();
                                }
                            }
                        }
                        ImGui::Columns(1);

                        // Submesh Index
                        ImGui::Columns(2, nullptr, false);
                        ImGui::SetColumnWidth(0, ThemeMetrics::kPropertyLabelWidth);
                        ImGui::TextDisabled("Submesh");
                        ImGui::NextColumn();
                        ImGui::SetNextItemWidth(-1.0F);
                        int subIdx = static_cast<int>(mc->submeshIndex);
                        int maxSub = (meshData != nullptr && !meshData->submeshes.empty())
                                         ? static_cast<int>(meshData->submeshes.size() - 1)
                                         : 0;
                        if (ImGui::DragInt("##SubmeshIndex", &subIdx, 0.05F, 0, maxSub)) {
                            if (subIdx < 0) {
                                subIdx = 0;
                            }
                            if (subIdx > maxSub) {
                                subIdx = maxSub;
                            }
                            mc->submeshIndex = static_cast<uint32_t>(subIdx);
                            e.modified<render::MeshComponent>();
                            ctx.markDirty();
                        }
                        ImGui::Columns(1);

                        // Visibility & Cast Shadows Checkboxes
                        ImGui::Columns(2, nullptr, false);
                        ImGui::SetColumnWidth(0, ThemeMetrics::kPropertyLabelWidth);
                        ImGui::TextDisabled("Rendering");
                        ImGui::NextColumn();
                        bool vis = mc->visible;
                        if (ImGui::Checkbox("Visible##MeshVis", &vis)) {
                            mc->visible = vis;
                            e.modified<render::MeshComponent>();
                            ctx.markDirty();
                        }
                        ImGui::SameLine();
                        bool shadows = mc->castShadows;
                        if (ImGui::Checkbox("Shadows##MeshShadows", &shadows)) {
                            mc->castShadows = shadows;
                            e.modified<render::MeshComponent>();
                            ctx.markDirty();
                        }
                        ImGui::Columns(1);

                        ImGui::Spacing();
                        if (ImGui::SmallButton("Remove Mesh Component")) {
                            removeMesh = true;
                        }
                    }
                }
                if (removeMesh) {
                    e.remove<render::MeshComponent>();
                    ctx.markDirty();
                }

                // 6. Directional Light Component
                bool removeDirLight = false;
                if (e.has<render::DirectionalLightComponent>()) {
                    ImGui::PushID("DirectionalLightComp");
                    bool headerOpen = ImGui::CollapsingHeader("Directional Light",
                                                              ImGuiTreeNodeFlags_DefaultOpen);
                    if (headerOpen) {
                        auto* dl = e.get_mut<render::DirectionalLightComponent>();
                        ImGui::Columns(2, "DirLightProps", false);
                        ImGui::SetColumnWidth(0, ThemeMetrics::kPropertyLabelWidth);

                        ImGui::TextUnformatted("Enabled");
                        ImGui::NextColumn();
                        if (ImGui::Checkbox("##DlEnabled", &dl->enabled)) {
                            e.modified<render::DirectionalLightComponent>();
                            ctx.markDirty();
                        }
                        ImGui::NextColumn();

                        ImGui::TextUnformatted("Direction");
                        ImGui::NextColumn();
                        float dirArr[3] = {dl->direction.x, dl->direction.y, dl->direction.z};
                        if (ImGui::DragFloat3("##DlDir", dirArr, 0.01F, -1.0F, 1.0F, "%.2f")) {
                            Vec3 newDir(dirArr[0], dirArr[1], dirArr[2]);
                            if (newDir.lengthSq() > 1e-4F) {
                                dl->direction = newDir.normalized();
                            }
                            e.modified<render::DirectionalLightComponent>();
                            ctx.markDirty();
                        }
                        ImGui::NextColumn();

                        ImGui::TextUnformatted("Color");
                        ImGui::NextColumn();
                        float colArr[3] = {dl->color.x, dl->color.y, dl->color.z};
                        if (ImGui::ColorEdit3("##DlColor", colArr)) {
                            dl->color = Vec3(colArr[0], colArr[1], colArr[2]);
                            e.modified<render::DirectionalLightComponent>();
                            ctx.markDirty();
                        }
                        ImGui::NextColumn();

                        ImGui::TextUnformatted("Intensity");
                        ImGui::NextColumn();
                        if (ImGui::DragFloat("##DlIntensity", &dl->intensity, 0.05F, 0.0F, 50.0F,
                                             "%.2f")) {
                            e.modified<render::DirectionalLightComponent>();
                            ctx.markDirty();
                        }
                        ImGui::NextColumn();

                        ImGui::TextUnformatted("Cast Shadows");
                        ImGui::NextColumn();
                        if (ImGui::Checkbox("##DlCastShadows", &dl->castShadows)) {
                            e.modified<render::DirectionalLightComponent>();
                            ctx.markDirty();
                        }
                        ImGui::NextColumn();

                        ImGui::TextUnformatted("Shadow Bias");
                        ImGui::NextColumn();
                        if (ImGui::DragFloat("##DlShadowBias", &dl->shadowBias, 0.0005F, 0.0001F,
                                             0.05F, "%.4f")) {
                            e.modified<render::DirectionalLightComponent>();
                            ctx.markDirty();
                        }
                        ImGui::NextColumn();

                        ImGui::Columns(1);
                        ImGui::Spacing();
                        if (ImGui::SmallButton("Remove Directional Light")) {
                            removeDirLight = true;
                        }
                    }
                    ImGui::PopID();
                }
                if (removeDirLight) {
                    e.remove<render::DirectionalLightComponent>();
                    ctx.markDirty();
                }

                // 7. Point Light Component
                bool removePointLight = false;
                if (e.has<render::PointLightComponent>()) {
                    ImGui::PushID("PointLightComp");
                    bool headerOpen =
                        ImGui::CollapsingHeader("Point Light", ImGuiTreeNodeFlags_DefaultOpen);
                    if (headerOpen) {
                        auto* pl = e.get_mut<render::PointLightComponent>();
                        ImGui::Columns(2, "PointLightProps", false);
                        ImGui::SetColumnWidth(0, ThemeMetrics::kPropertyLabelWidth);

                        ImGui::TextUnformatted("Enabled");
                        ImGui::NextColumn();
                        if (ImGui::Checkbox("##PlEnabled", &pl->enabled)) {
                            e.modified<render::PointLightComponent>();
                            ctx.markDirty();
                        }
                        ImGui::NextColumn();

                        ImGui::TextUnformatted("Color");
                        ImGui::NextColumn();
                        float colArr[3] = {pl->color.x, pl->color.y, pl->color.z};
                        if (ImGui::ColorEdit3("##PlColor", colArr)) {
                            pl->color = Vec3(colArr[0], colArr[1], colArr[2]);
                            e.modified<render::PointLightComponent>();
                            ctx.markDirty();
                        }
                        ImGui::NextColumn();

                        ImGui::TextUnformatted("Intensity");
                        ImGui::NextColumn();
                        if (ImGui::DragFloat("##PlIntensity", &pl->intensity, 0.1F, 0.0F, 100.0F,
                                             "%.1f")) {
                            e.modified<render::PointLightComponent>();
                            ctx.markDirty();
                        }
                        ImGui::NextColumn();

                        ImGui::TextUnformatted("Range");
                        ImGui::NextColumn();
                        if (ImGui::DragFloat("##PlRange", &pl->range, 0.1F, 0.1F, 200.0F,
                                             "%.1f m")) {
                            e.modified<render::PointLightComponent>();
                            ctx.markDirty();
                        }
                        ImGui::NextColumn();

                        ImGui::Columns(1);
                        ImGui::Spacing();
                        if (ImGui::SmallButton("Remove Point Light")) {
                            removePointLight = true;
                        }
                    }
                    ImGui::PopID();
                }
                if (removePointLight) {
                    e.remove<render::PointLightComponent>();
                    ctx.markDirty();
                }

                // 8. Camera Component
                bool removeCamera = false;
                if (e.has<render::CameraComponent>()) {
                    ImGui::PushID("CameraComp");
                    bool headerOpen =
                        ImGui::CollapsingHeader("Camera Component", ImGuiTreeNodeFlags_DefaultOpen);
                    if (headerOpen) {
                        auto* cc = e.get_mut<render::CameraComponent>();
                        ImGui::Columns(2, "CameraProps", false);
                        ImGui::SetColumnWidth(0, ThemeMetrics::kPropertyLabelWidth);

                        ImGui::TextUnformatted("Primary Camera");
                        ImGui::NextColumn();
                        if (ImGui::Checkbox("##CcPrimary", &cc->isPrimary)) {
                            e.modified<render::CameraComponent>();
                            ctx.markDirty();
                        }
                        ImGui::NextColumn();

                        ImGui::TextUnformatted("Field of View");
                        ImGui::NextColumn();
                        if (ImGui::DragFloat("##CcFov", &cc->fovDegrees, 0.5F, 10.0F, 150.0F,
                                             "%.1f deg")) {
                            e.modified<render::CameraComponent>();
                            ctx.markDirty();
                        }
                        ImGui::NextColumn();

                        ImGui::TextUnformatted("Near Plane");
                        ImGui::NextColumn();
                        if (ImGui::DragFloat("##CcNear", &cc->nearPlane, 0.01F, 0.001F, 10.0F,
                                             "%.3f m")) {
                            e.modified<render::CameraComponent>();
                            ctx.markDirty();
                        }
                        ImGui::NextColumn();

                        ImGui::TextUnformatted("Far Plane");
                        ImGui::NextColumn();
                        if (ImGui::DragFloat("##CcFar", &cc->farPlane, 1.0F, 1.0F, 10000.0F,
                                             "%.1f m")) {
                            e.modified<render::CameraComponent>();
                            ctx.markDirty();
                        }
                        ImGui::NextColumn();

                        ImGui::Columns(1);
                        ImGui::Spacing();
                        if (ImGui::SmallButton("Remove Camera Component")) {
                            removeCamera = true;
                        }
                    }
                    ImGui::PopID();
                }
                if (removeCamera) {
                    e.remove<render::CameraComponent>();
                    ctx.markDirty();
                }

                // 9. Character Config Component
                if (e.has<framework::CharacterConfigComponent>()) {
                    ImGui::PushID("CharacterConfigComp");
                    if (ImGui::CollapsingHeader("Character Config",
                                                ImGuiTreeNodeFlags_DefaultOpen)) {
                        auto* cfg = e.get_mut<framework::CharacterConfigComponent>();
                        ImGui::Columns(2, "CharCfgProps", false);
                        ImGui::SetColumnWidth(0, ThemeMetrics::kPropertyLabelWidth);

                        auto drawFloat = [&](const char* label, const char* id, float& val,
                                             float step, float minV, float maxV, const char* fmt) {
                            ImGui::TextUnformatted(label);
                            ImGui::NextColumn();
                            if (ImGui::DragFloat(id, &val, step, minV, maxV, fmt)) {
                                e.modified<framework::CharacterConfigComponent>();
                                ctx.markDirty();
                            }
                            ImGui::NextColumn();
                        };

                        drawFloat("Capsule Radius", "##CharRad", cfg->capsuleRadiusMeters, 0.01F,
                                  0.05F, 5.0F, "%.2f m");
                        drawFloat("Capsule Half-Height", "##CharHalfH",
                                  cfg->capsuleHalfHeightMeters, 0.01F, 0.0F, 5.0F, "%.2f m");
                        drawFloat("Eye Height", "##CharEyeH", cfg->eyeHeightMeters, 0.01F, 0.0F,
                                  5.0F, "%.2f m");
                        drawFloat("Max Move Speed", "##CharSpd", cfg->maxMoveSpeedMetersPerSec,
                                  0.1F, 0.0F, 50.0F, "%.2f m/s");
                        drawFloat("Ground Accel", "##CharGAcc",
                                  cfg->groundAccelerationMetersPerSecSq, 0.5F, 0.0F, 200.0F,
                                  "%.1f m/s^2");
                        drawFloat("Ground Decel", "##CharGDec",
                                  cfg->groundDecelerationMetersPerSecSq, 0.5F, 0.0F, 200.0F,
                                  "%.1f m/s^2");
                        drawFloat("Air Accel", "##CharAAcc", cfg->airAccelerationMetersPerSecSq,
                                  0.25F, 0.0F, 100.0F, "%.1f m/s^2");
                        drawFloat("Rotation Speed", "##CharRot", cfg->rotationSpeedRadiansPerSec,
                                  0.25F, 0.0F, 50.0F, "%.2f rad/s");
                        drawFloat("Jump Speed", "##CharJump", cfg->jumpSpeedMetersPerSec, 0.1F,
                                  0.0F, 50.0F, "%.2f m/s");
                        drawFloat("Gravity", "##CharGrav", cfg->gravityMetersPerSecSq, 0.25F, 0.0F,
                                  100.0F, "%.2f m/s^2");
                        drawFloat("Ground Check Dist", "##CharGChk", cfg->groundCheckDistanceMeters,
                                  0.01F, 0.01F, 1.0F, "%.2f m");
                        drawFloat("Push Impulse", "##CharPush", cfg->pushImpulseNewtonSeconds, 1.0F,
                                  0.0F, 500.0F, "%.1f N*s");
                        drawFloat("Max Slope", "##CharSlope", cfg->maxSlopeDegrees, 0.5F, 0.0F,
                                  89.0F, "%.1f deg");
                        drawFloat("Step Offset", "##CharStep", cfg->stepOffsetMeters, 0.01F, 0.0F,
                                  2.0F, "%.2f m");
                        drawFloat("Mass", "##CharMass", cfg->massKilograms, 1.0F, 1.0F, 1000.0F,
                                  "%.1f kg");

                        ImGui::Columns(1);
                    }
                    ImGui::PopID();
                }

                // 10. Character State Component (read-only runtime state)
                if (e.has<framework::CharacterStateComponent>()) {
                    ImGui::PushID("CharacterStateComp");
                    if (ImGui::CollapsingHeader("Character State",
                                                ImGuiTreeNodeFlags_DefaultOpen)) {
                        const auto* cs = e.get<framework::CharacterStateComponent>();
                        ImGui::Text("Velocity: (%.2f, %.2f, %.2f) m/s",
                                    static_cast<double>(cs->velocityMetersPerSec.x),
                                    static_cast<double>(cs->velocityMetersPerSec.y),
                                    static_cast<double>(cs->velocityMetersPerSec.z));
                        ImGui::Text("Facing Yaw: %.2f rad | Grounded: %s",
                                    static_cast<double>(cs->facingYawRadians),
                                    cs->isGrounded ? "Yes" : "No");
                    }
                    ImGui::PopID();
                }

                // 11. Character Animation Component
                if (e.has<framework::CharacterAnimationComponent>()) {
                    ImGui::PushID("CharacterAnimationComp");
                    if (ImGui::CollapsingHeader("Character Animation",
                                                ImGuiTreeNodeFlags_DefaultOpen)) {
                        auto* ca = e.get_mut<framework::CharacterAnimationComponent>();
                        ImGui::Columns(2, "CharAnimProps", false);
                        ImGui::SetColumnWidth(0, ThemeMetrics::kPropertyLabelWidth);

                        auto drawPathField = [&](const char* label, const char* id,
                                                 std::string& value) {
                            ImGui::TextUnformatted(label);
                            ImGui::NextColumn();
                            char buf[256]{};
                            const size_t copyLen = std::min(value.size(), sizeof(buf) - 1);
                            std::memcpy(buf, value.data(), copyLen);
                            buf[copyLen] = '\0';
                            if (ImGui::InputText(id, buf, sizeof(buf))) {
                                value = buf;
                                ca->initialized = false;
                                ca->cachedBundle = nullptr;
                                e.modified<framework::CharacterAnimationComponent>();
                                ctx.markDirty();
                            }
                            ImGui::NextColumn();
                        };

                        auto drawAnimFloat = [&](const char* label, const char* id, float& val,
                                                 float step, float minV, float maxV,
                                                 const char* fmt) {
                            ImGui::TextUnformatted(label);
                            ImGui::NextColumn();
                            if (ImGui::DragFloat(id, &val, step, minV, maxV, fmt)) {
                                e.modified<framework::CharacterAnimationComponent>();
                                ctx.markDirty();
                            }
                            ImGui::NextColumn();
                        };

                        drawPathField("Skeleton Mesh", "##CharSkelPath", ca->skeletonMeshPath);
                        drawPathField("Animation Library", "##CharAnimLib",
                                      ca->animationLibraryPath);
                        drawPathField("Idle Clip", "##CharIdleClip", ca->idleClip);
                        drawPathField("Walk Clip", "##CharWalkClip", ca->walkClip);
                        drawPathField("Run Clip", "##CharRunClip", ca->runClip);
                        drawPathField("Jump Clip", "##CharJumpClip", ca->jumpClip);
                        drawPathField("In-Air Clip", "##CharAirClip", ca->inAirClip);
                        drawPathField("Land Clip", "##CharLandClip", ca->landClip);
                        drawAnimFloat("Walk Threshold", "##CharWalkThr", ca->walkSpeedThreshold,
                                      0.05F, 0.01F, 10.0F, "%.2f m/s");
                        drawAnimFloat("Run Threshold", "##CharRunThr", ca->runSpeedThreshold, 0.05F,
                                      0.1F, 20.0F, "%.2f m/s");
                        drawAnimFloat("Blend Duration", "##CharBlend", ca->blendDurationSeconds,
                                      0.01F, 0.01F, 1.0F, "%.2f s");
                        drawAnimFloat("Land Duration", "##CharLand", ca->landingDurationSeconds,
                                      0.01F, 0.01F, 1.0F, "%.2f s");

                        ImGui::Columns(1);
                    }
                    ImGui::PopID();
                }

                // 12. Third-Person Camera Component
                if (e.has<framework::ThirdPersonCameraComponent>()) {
                    ImGui::PushID("ThirdPersonCameraComp");
                    if (ImGui::CollapsingHeader("Third-Person Camera",
                                                ImGuiTreeNodeFlags_DefaultOpen)) {
                        auto* tpc = e.get_mut<framework::ThirdPersonCameraComponent>();
                        ImGui::Columns(2, "TpcProps", false);
                        ImGui::SetColumnWidth(0, ThemeMetrics::kPropertyLabelWidth);

                        auto drawTpcFloat = [&](const char* label, const char* id, float& val,
                                                float step, float minV, float maxV,
                                                const char* fmt) {
                            ImGui::TextUnformatted(label);
                            ImGui::NextColumn();
                            if (ImGui::DragFloat(id, &val, step, minV, maxV, fmt)) {
                                e.modified<framework::ThirdPersonCameraComponent>();
                                ctx.markDirty();
                            }
                            ImGui::NextColumn();
                        };

                        drawTpcFloat("Distance", "##TpcDist", tpc->distanceMeters, 0.1F, 0.5F,
                                     25.0F, "%.2f m");
                        drawTpcFloat("Min Distance", "##TpcMinDist", tpc->minDistanceMeters, 0.05F,
                                     0.2F, tpc->distanceMeters, "%.2f m");
                        drawTpcFloat("Height Offset", "##TpcHeight", tpc->heightOffsetMeters, 0.05F,
                                     0.0F, 5.0F, "%.2f m");
                        drawTpcFloat("Min Pitch", "##TpcMinPitch", tpc->minPitchRadians, 0.02F,
                                     -1.45F, tpc->maxPitchRadians, "%.2f rad");
                        drawTpcFloat("Max Pitch", "##TpcMaxPitch", tpc->maxPitchRadians, 0.02F,
                                     tpc->minPitchRadians, 1.45F, "%.2f rad");
                        drawTpcFloat("Collision Radius", "##TpcColRad", tpc->collisionRadiusMeters,
                                     0.01F, 0.0F, 1.0F, "%.2f m");
                        drawTpcFloat("Follow Smooth Speed", "##TpcSmooth", tpc->followSmoothSpeed,
                                     0.5F, 0.0F, 60.0F, "%.1f 1/s");

                        ImGui::Columns(1);
                    }
                    ImGui::PopID();
                }

                // AudioListenerComponent
                if (e.has<framework::AudioListenerComponent>()) {
                    ImGui::PushID("AudioListener");
                    if (ImGui::CollapsingHeader("Audio Listener", ImGuiTreeNodeFlags_DefaultOpen)) {
                        auto* lc = e.get_mut<framework::AudioListenerComponent>();
                        bool changed = false;
                        changed |= ImGui::Checkbox("Active", &lc->active);
                        changed |= ImGui::DragInt("Priority", &lc->priority, 1.0F, -100, 100);
                        changed |= ImGui::Checkbox("Estimate Velocity", &lc->estimateVelocity);
                        if (changed) {
                            e.modified<framework::AudioListenerComponent>();
                            ctx.markDirty();
                        }
                        if (ctx.audioSystem != nullptr && ctx.audioSystem->isInitialized()) {
                            const auto& liveListener = ctx.audioSystem->getListener();
                            ImGui::TextDisabled("Live Pos: (%.2f, %.2f, %.2f)",
                                                liveListener.position.x, liveListener.position.y,
                                                liveListener.position.z);
                            ImGui::TextDisabled("Live Fwd: (%.2f, %.2f, %.2f)",
                                                liveListener.forward.x, liveListener.forward.y,
                                                liveListener.forward.z);
                        }
                        if (ImGui::Button("Remove Audio Listener")) {
                            e.remove<framework::AudioListenerComponent>();
                            ctx.markDirty();
                        }
                    }
                    ImGui::PopID();
                }

                // AudioSourceComponent
                if (e.has<framework::AudioSourceComponent>()) {
                    ImGui::PushID("AudioSource");
                    if (ImGui::CollapsingHeader("Audio Source", ImGuiTreeNodeFlags_DefaultOpen)) {
                        auto* sc = e.get_mut<framework::AudioSourceComponent>();
                        bool changed = false;

                        if (ImGui::InputText("Clip Path", sc->clipPath.data(),
                                             sc->clipPath.size())) {
                            sc->clipHandle = {};
                            sc->clipLoadAttempted = false;
                            changed = true;
                        }
                        if (ImGui::InputText("Bus Name", sc->busName.data(), sc->busName.size())) {
                            sc->busHandle = {};
                            changed = true;
                        }
                        changed |= ImGui::Checkbox("Enabled", &sc->enabled);
                        changed |= ImGui::SliderFloat("Volume", &sc->volume, 0.0F, 4.0F, "%.2f");
                        changed |= ImGui::SliderFloat("Pitch", &sc->pitch, 0.1F, 4.0F, "%.2f");
                        changed |= ImGui::Checkbox("Loop", &sc->loop);
                        changed |= ImGui::Checkbox("Play On Start", &sc->playOnStart);

                        ImGui::Separator();
                        changed |= ImGui::Checkbox("Spatialized", &sc->spatialized);
                        if (sc->spatialized) {
                            int attenIdx = static_cast<int>(sc->attenuationModel);
                            const char* attenNames[] = {"Linear", "InverseDistance", "Exponential"};
                            if (ImGui::Combo("Attenuation", &attenIdx, attenNames, 3)) {
                                sc->attenuationModel =
                                    static_cast<audio::AttenuationModel>(attenIdx);
                                sc->spatialDirty = true;
                                changed = true;
                            }
                            if (ImGui::DragFloat("Min Distance (m)", &sc->referenceDistanceMeters,
                                                 0.1F, 0.01F, 100.0F)) {
                                sc->spatialDirty = true;
                                changed = true;
                            }
                            if (ImGui::DragFloat("Max Distance (m)", &sc->maxDistanceMeters, 0.5F,
                                                 0.1F, 1000.0F)) {
                                sc->spatialDirty = true;
                                changed = true;
                            }
                            if (ImGui::DragFloat("Rolloff Factor", &sc->rolloffFactor, 0.05F, 0.0F,
                                                 10.0F)) {
                                sc->spatialDirty = true;
                                changed = true;
                            }
                            changed |= ImGui::Checkbox("Doppler Enabled", &sc->dopplerEnabled);
                            if (sc->dopplerEnabled) {
                                changed |= ImGui::SliderFloat("Doppler Factor", &sc->dopplerFactor,
                                                              0.0F, 4.0F, "%.2f");
                            }
                        }

                        const char* stateStr =
                            (sc->playbackState == audio::PlaybackState::Playing)
                                ? "Playing"
                                : ((sc->playbackState == audio::PlaybackState::Paused) ? "Paused"
                                                                                       : "Stopped");
                        ImGui::Text("Playback State: %s", stateStr);
                        if (ImGui::Button("Play")) {
                            sc->playRequested = true;
                            changed = true;
                        }
                        ImGui::SameLine();
                        if (ImGui::Button("Pause")) {
                            sc->pauseRequested = true;
                            changed = true;
                        }
                        ImGui::SameLine();
                        if (ImGui::Button("Stop")) {
                            sc->stopRequested = true;
                            changed = true;
                        }
                        if (ctx.audioService != nullptr && sc->clipPath[0] != '\0') {
                            ImGui::SameLine();
                            if (ImGui::Button("Preview Clip")) {
                                (void)ctx.audioService->playPreview(sc->clipPath.data());
                            }
                        }

                        if (changed) {
                            e.modified<framework::AudioSourceComponent>();
                            ctx.markDirty();
                        }
                        if (ImGui::Button("Remove Audio Source")) {
                            e.remove<framework::AudioSourceComponent>();
                            ctx.markDirty();
                        }
                    }
                    ImGui::PopID();
                }

                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();

                // Add Component Dropdown Button
                if (ImGui::Button("+ Add Component", ImVec2(-1.0F, 28.0F))) {
                    ImGui::OpenPopup("AddComponentPopup");
                }
                if (ImGui::BeginPopup("AddComponentPopup")) {
                    bool hasTransform = e.has<world::TransformComponent>() ||
                                        e.has<physics::PhysicsTransformComponent>();
                    bool hasRigidBody = e.has<physics::RigidBodyComponent>();
                    bool hasCollider = e.has<physics::ColliderComponent>();
                    bool hasScript = e.has<script::ScriptComponent>();
                    bool hasMesh = e.has<render::MeshComponent>();
                    bool hasDirLight = e.has<render::DirectionalLightComponent>();
                    bool hasPointLight = e.has<render::PointLightComponent>();
                    bool hasCamera = e.has<render::CameraComponent>();
                    bool hasAudioListener = e.has<framework::AudioListenerComponent>();
                    bool hasAudioSource = e.has<framework::AudioSourceComponent>();

                    ImGui::TextDisabled("Physics");
                    if (ImGui::MenuItem("Transform", nullptr, false, !hasTransform)) {
                        e.set<world::TransformComponent>({});
                        e.set<physics::PhysicsTransformComponent>({});
                        ctx.markDirty();
                    }
                    if (ImGui::MenuItem("Rigid Body", nullptr, false, !hasRigidBody)) {
                        e.set<physics::RigidBodyComponent>({
                            .bodyHandle = {},
                            .motionType = physics::MotionType::Dynamic,
                            .collisionLayer = physics::CollisionLayer::kMoving,
                        });
                        ctx.markDirty();
                    }
                    if (ImGui::MenuItem("Collider", nullptr, false, !hasCollider)) {
                        e.set<physics::ColliderComponent>({
                            .desc = physics::ColliderDesc::makeBox(Vec3(0.5F, 0.5F, 0.5F)),
                        });
                        ctx.markDirty();
                    }

                    ImGui::Separator();
                    ImGui::TextDisabled("Rendering");
                    if (ImGui::MenuItem("Mesh Component", nullptr, false, !hasMesh)) {
                        e.set<render::MeshComponent>({
                            .meshAsset = render::makeAssetIdFromPath("assets/models/cube.obj"),
                            .assetPath = "assets/models/cube.obj",
                            .submeshIndex = 0,
                            .materialAsset = {},
                            .visible = true,
                            .castShadows = true,
                        });
                        ctx.markDirty();
                    }
                    if (ImGui::MenuItem("Directional Light", nullptr, false, !hasDirLight)) {
                        e.set<render::DirectionalLightComponent>({});
                        ctx.markDirty();
                    }
                    if (ImGui::MenuItem("Point Light", nullptr, false, !hasPointLight)) {
                        e.set<render::PointLightComponent>({});
                        ctx.markDirty();
                    }
                    if (ImGui::MenuItem("Camera Component", nullptr, false, !hasCamera)) {
                        e.set<render::CameraComponent>({});
                        ctx.markDirty();
                    }

                    ImGui::Separator();
                    ImGui::TextDisabled("Scripting");
                    if (ImGui::MenuItem("Script Component", nullptr, false, !hasScript)) {
                        e.set<script::ScriptComponent>({
                            .scriptName = "",
                            .enabled = true,
                            .updateInterval = 0.0f,
                            .timeSinceLastUpdate = 0.0f,
                        });
                        ctx.markDirty();
                    }

                    ImGui::Separator();
                    ImGui::TextDisabled("Audio");
                    if (ImGui::MenuItem("Audio Listener", nullptr, false, !hasAudioListener)) {
                        e.set<framework::AudioListenerComponent>({});
                        ctx.markDirty();
                    }
                    if (ImGui::MenuItem("Audio Source", nullptr, false, !hasAudioSource)) {
                        e.set<framework::AudioSourceComponent>({});
                        ctx.markDirty();
                    }
                    ImGui::EndPopup();
                }

                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_Button, toImVec4(theme.transportStop));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                      toImVec4(theme.transportStop.withAlpha(0.85F)));
                ImGui::PushStyleColor(ImGuiCol_Text, toImVec4(theme.textInverse));
                if (ImGui::Button("Delete Entity",
                                  ImVec2(-1.0F, ThemeMetrics::kButtonHeightStandard))) {
                    world::EntityHandle h(e.id());
                    ctx.world->destroyEntity(h);
                    if (ctx.selection != nullptr) {
                        ctx.selection->deselect(h);
                    }
                    ctx.selectedEntityId = 0;
                    ctx.markDirty();
                }
                ImGui::PopStyleColor(3);
            } else {
                ImGui::TextDisabled("Selected entity is no longer alive.");
                if (ctx.selection != nullptr) {
                    ctx.selection->deselect(world::EntityHandle(ctx.selectedEntityId));
                }
                ctx.selectedEntityId = 0;
            }
        } else {
            const auto& theme = getActiveThemeColors();
            ImGui::Spacing();
            ImGui::TextColored(toImVec4(theme.textMuted), "No Entity Selected");
            ImGui::Spacing();
            ImGui::TextWrapped(
                "Select an entity from the Scene Hierarchy to inspect its components, "
                "spatial transforms, collision geometry, and Lua script routines.");
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
            ImGui::TextDisabled("Inspector Shortcuts & Interaction:");
            ImGui::BulletText("Ctrl+Click: Add/remove entity in multi-selection");
            ImGui::BulletText("Shift+Click: Contiguous range selection");
            ImGui::BulletText("Right-click header: Reset component or remove");

            if (ctx.sceneRenderer != nullptr) {
                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();

                auto pp = ctx.sceneRenderer->getPostProcessSettings();
                const bool hdrActive = ctx.sceneRenderer->isHdrActive();
                const bool sdrFallback = ctx.sceneRenderer->isSdrFallbackActive();
                if (ImGui::CollapsingHeader("Scene Post-Processing & Tone Mapping",
                                            ImGuiTreeNodeFlags_DefaultOpen)) {
                    const char* hdrDesc =
                        hdrActive
                            ? (ctx.sceneRenderer->getHdrFormat() == rhi::TextureFormat::RGBA32_FLOAT
                                   ? "Genuine HDR (RGBA32_FLOAT)"
                                   : "Genuine HDR (RGBA16_FLOAT)")
                            : (sdrFallback ? "SDR Fallback (RGBA8_UNORM)"
                                           : "Disabled (LDR Direct)");
                    ImGui::Text("Render Target Mode: %s", hdrDesc);
                    if (sdrFallback) {
                        ImGui::TextColored(toImVec4(theme.statusWarning),
                                           "Note: Hardware lacks FP16/FP32 linear filtering or "
                                           "attachment; operating in SDR fallback.");
                    }

                    bool ppEnabled = pp.enabled;
                    if (ImGui::Checkbox("Enable Post-Processing Pipeline", &ppEnabled)) {
                        pp.enabled = ppEnabled;
                        ctx.sceneRenderer->setPostProcessSettings(pp);
                    }

                    if (pp.enabled) {
                        bool modified = false;

                        float exposure = pp.exposure;
                        if (ImGui::DragFloat("Photometric Exposure", &exposure, 0.05F, 0.01F, 10.0F,
                                             "%.2f")) {
                            pp.exposure = std::clamp(exposure, 0.01F, 10.0F);
                            modified = true;
                        }

                        if (ImGui::SliderFloat("Exposure Comp (EV)", &pp.exposureCompensation,
                                               -4.0F, 4.0F, "%+.2f EV")) {
                            modified = true;
                        }

                        if (ImGui::Checkbox("Auto-Exposure Adaptation", &pp.autoExposureEnabled)) {
                            modified = true;
                        }
                        if (pp.autoExposureEnabled) {
                            ImGui::Indent(12.0F);
                            modified |= ImGui::SliderFloat("Min EV", &pp.autoExposureMinEv, -8.0F,
                                                           0.0F, "%.1f EV");
                            modified |= ImGui::SliderFloat("Max EV", &pp.autoExposureMaxEv, 0.0F,
                                                           8.0F, "%.1f EV");
                            modified |= ImGui::SliderFloat("Speed Up", &pp.autoExposureSpeedUp,
                                                           0.2F, 10.0F, "%.1f /s");
                            modified |= ImGui::SliderFloat("Speed Down", &pp.autoExposureSpeedDown,
                                                           0.2F, 10.0F, "%.1f /s");
                            ImGui::Unindent(12.0F);
                        }

                        const char* tmOps[] = {"AgX (Default)", "ACES Fitted", "Filmic Reinhard",
                                               "Khronos PBR Neutral", "Linear Bypass"};
                        int currentTm = static_cast<int>(pp.toneMapOp);
                        if (ImGui::Combo("Tone Mapping Operator", &currentTm, tmOps, 5)) {
                            pp.toneMapOp = static_cast<render::ToneMapOperator>(currentTm);
                            modified = true;
                        }

                        if (pp.toneMapOp == render::ToneMapOperator::FilmicReinhard) {
                            if (ImGui::SliderFloat("Reinhard White Point", &pp.reinhardWhitePoint,
                                                   1.0F, 20.0F, "%.1f")) {
                                modified = true;
                            }
                        }

                        ImGui::Spacing();
                        ImGui::SeparatorText("Bloom Filter");

                        if (ImGui::Checkbox("Enable Bloom Pyramid", &pp.bloomEnabled)) {
                            modified = true;
                        }

                        if (pp.bloomEnabled) {
                            ImGui::Indent(12.0F);
                            modified |= ImGui::SliderFloat("Luminance Threshold",
                                                           &pp.bloomThreshold, 0.0F, 10.0F, "%.2f");
                            modified |= ImGui::SliderFloat("Soft Knee Half-Width", &pp.bloomKnee,
                                                           0.0F, 2.0F, "%.2f");
                            modified |= ImGui::SliderFloat("Composite Intensity",
                                                           &pp.bloomIntensity, 0.0F, 0.5F, "%.3f");
                            modified |= ImGui::SliderFloat("Filter Radius", &pp.bloomFilterRadius,
                                                           0.5F, 4.0F, "%.1f px");
                            ImGui::Unindent(12.0F);
                        }

                        ImGui::Spacing();
                        ImGui::SeparatorText("Depth of Field & Motion Blur");

                        if (ImGui::Checkbox("Enable Depth of Field", &pp.dofEnabled)) {
                            modified = true;
                        }
                        if (pp.dofEnabled) {
                            ImGui::Indent(12.0F);
                            modified |= ImGui::SliderFloat("Focus Distance", &pp.dofFocusDistance,
                                                           0.5F, 100.0F, "%.1f m");
                            modified |= ImGui::SliderFloat("Focal Length", &pp.dofFocalLength,
                                                           12.0F, 200.0F, "%.0f mm");
                            modified |= ImGui::SliderFloat("Aperture", &pp.dofAperture, 1.2F, 22.0F,
                                                           "f/%.1f");
                            modified |= ImGui::SliderFloat("Max Bokeh Radius", &pp.dofMaxBlurRadius,
                                                           1.0F, 16.0F, "%.1f px");
                            ImGui::Unindent(12.0F);
                        }

                        if (ImGui::Checkbox("Enable Motion Blur", &pp.motionBlurEnabled)) {
                            modified = true;
                        }
                        if (pp.motionBlurEnabled) {
                            ImGui::Indent(12.0F);
                            modified |= ImGui::SliderFloat(
                                "Shutter Intensity", &pp.motionBlurIntensity, 0.0F, 1.5F, "%.2f");
                            int mbSamples = static_cast<int>(pp.motionBlurSamples);
                            if (ImGui::SliderInt("Motion Samples", &mbSamples, 4, 16)) {
                                pp.motionBlurSamples = static_cast<uint32_t>(mbSamples);
                                modified = true;
                            }
                            ImGui::Unindent(12.0F);
                        }

                        ImGui::Spacing();
                        ImGui::SeparatorText("Color Grading, Vignette & Grain");
                        modified |= ImGui::SliderFloat("White Balance", &pp.whiteBalance, -1.0F,
                                                       1.0F, "%+.2f");
                        modified |=
                            ImGui::SliderFloat("Contrast", &pp.contrast, 0.5F, 2.0F, "%.2f");
                        modified |=
                            ImGui::SliderFloat("Saturation", &pp.saturation, 0.0F, 2.0F, "%.2f");

                        modified |= ImGui::Checkbox("Enable 3D LUT", &pp.lutEnabled);
                        if (pp.lutEnabled) {
                            ImGui::Indent(12.0F);
                            modified |= ImGui::SliderFloat("LUT Intensity", &pp.lutIntensity, 0.0F,
                                                           1.0F, "%.2f");
                            ImGui::Unindent(12.0F);
                        }

                        modified |= ImGui::Checkbox("Enable Vignette", &pp.vignetteEnabled);
                        if (pp.vignetteEnabled) {
                            ImGui::Indent(12.0F);
                            modified |= ImGui::SliderFloat(
                                "Vignette Intensity", &pp.vignetteIntensity, 0.0F, 1.0F, "%.2f");
                            modified |= ImGui::SliderFloat(
                                "Vignette Smoothness", &pp.vignetteSmoothness, 0.1F, 1.0F, "%.2f");
                            modified |= ImGui::SliderFloat(
                                "Vignette Roundness", &pp.vignetteRoundness, 0.0F, 1.0F, "%.2f");
                            ImGui::Unindent(12.0F);
                        }

                        modified |= ImGui::Checkbox("Enable Film Grain", &pp.filmGrainEnabled);
                        if (pp.filmGrainEnabled) {
                            ImGui::Indent(12.0F);
                            modified |= ImGui::SliderFloat(
                                "Grain Intensity", &pp.filmGrainIntensity, 0.0F, 0.15F, "%.3f");
                            ImGui::Unindent(12.0F);
                        }

                        if (modified) {
                            ctx.sceneRenderer->setPostProcessSettings(pp);
                        }
                    }
                }
            }
        }
    }
    ImGui::End();
}

} // namespace eng::editor
