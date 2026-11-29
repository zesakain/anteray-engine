/// @file hierarchy_panel.cpp
/// @brief Scene hierarchy panel implementation with modern recursive tree presentation.

#include "editor/hierarchy_panel.h"

#include "anim/animation_components.h"
#include "core/log.h"
#include "core/time/cpu_profiler.h"
#include "editor/editor_theme.h"
#include "editor/selection_model.h"
#include "editor/ui_helpers.h"
#include "imgui_utils.h"
#include "physics/physics_components.h"
#include "render/mesh_component.h"
#include "script/script_components.h"
#include "world/components.h"
#include "world/hierarchy_systems.h"
#include "world/world.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <imgui.h>
#include <string>
#include <vector>

namespace eng::editor {

std::string HierarchyPanel::generateUniqueEntityName(flecs::world& ecs, const char* baseName) {
    if (baseName == nullptr || baseName[0] == '\0') {
        baseName = "Entity";
    }
    std::string candidate = baseName;
    int suffix = 1;
    while (true) {
        auto existing = ecs.lookup(candidate.c_str());
        if (existing.id() == 0 || !existing.is_valid()) {
            break;
        }
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%s_%d", baseName, suffix++);
        candidate = buf;
    }
    return candidate;
}

std::string HierarchyPanel::generateUniqueEntityName(world::World& world, const char* baseName) {
    return generateUniqueEntityName(world.getRawWorld(), baseName);
}

bool HierarchyPanel::reparentEntity(world::World& world, world::EntityHandle child,
                                    world::EntityHandle parent, bool preserveWorldTransform) {
    bool ok = world.setParent(child, parent, preserveWorldTransform);
    if (!ok) {
        ENG_LOG_WARN("Editor",
                     "Reparenting rejected: cycle detected or target parent has singular matrix");
    } else {
        world::updateHierarchyTransforms(world);
    }
    return ok;
}

world::EntityHandle HierarchyPanel::duplicateEntity(world::World& world, world::EntityHandle source,
                                                    world::EntityHandle parent) {
    if (!world.isAlive(source)) {
        return world::EntityHandle{};
    }

    flecs::world& ecs = world.getRawWorld();
    flecs::entity srcEntity = ecs.entity(source.id);

    // 1. Generate unique copy name
    std::string baseName = std::string(world.getEntityName(source));
    if (baseName.empty()) {
        baseName = "Entity";
    }
    std::string copyName =
        HierarchyPanel::generateUniqueEntityName(ecs, (baseName + "_Copy").c_str());

    // 2. Spawn new valid entity in Shared World
    auto clone = world.createEntity(copyName);

    // 3. Clone supported components explicitly
    if (srcEntity.has<world::TransformComponent>()) {
        const auto* tc = srcEntity.get<world::TransformComponent>();
        if (tc != nullptr) {
            world::TransformComponent cloneTc = *tc;
            if (!parent.isValid()) {
                cloneTc.transform.position.x += 0.5F; // Visually offset root duplicate
            }
            world.setComponent(clone, cloneTc);
        }
    }

    if (srcEntity.has<physics::PhysicsTransformComponent>()) {
        const auto* tc = srcEntity.get<physics::PhysicsTransformComponent>();
        if (tc != nullptr) {
            physics::PhysicsTransformComponent cloneTc = *tc;
            if (!parent.isValid() && !srcEntity.has<world::TransformComponent>()) {
                cloneTc.transform.position.x += 0.5F; // Visually offset duplicate
            }
            world.setComponent(clone, cloneTc);
        }
    }

    if (srcEntity.has<physics::RigidBodyComponent>()) {
        const auto* rbc = srcEntity.get<physics::RigidBodyComponent>();
        if (rbc != nullptr) {
            physics::RigidBodyComponent cloneRbc{
                .bodyHandle = {},
                .motionType = rbc->motionType,
                .collisionLayer = rbc->collisionLayer,
            };
            world.setComponent(clone, cloneRbc);
        }
    }

    if (srcEntity.has<physics::ColliderComponent>()) {
        const auto* cc = srcEntity.get<physics::ColliderComponent>();
        if (cc != nullptr) {
            world.setComponent(clone, *cc);
        }
    }

    if (srcEntity.has<render::MeshComponent>()) {
        const auto* mc = srcEntity.get<render::MeshComponent>();
        if (mc != nullptr) {
            world.setComponent(clone, *mc);
        }
    }

    if (srcEntity.has<anim::AnimationComponent>()) {
        const auto* ac = srcEntity.get<anim::AnimationComponent>();
        if (ac != nullptr) {
            world.setComponent(clone, *ac);
        }
    }

    if (srcEntity.has<script::ScriptComponent>()) {
        const auto* sc = srcEntity.get<script::ScriptComponent>();
        if (sc != nullptr) {
            world.setComponent(clone, *sc);
        }
    }

    if (parent.isValid()) {
        world.setParent(clone, parent, false);
    }

    // 4. Cascade duplication to all children
    auto children = world.getChildren(source);
    for (const auto& child : children) {
        duplicateEntity(world, child, clone);
    }

    if (!parent.isValid()) {
        world::updateHierarchyTransforms(world);
    }

    return clone;
}

namespace {

void deleteSelectedEntities(world::World& world, SelectionModel* selection, uint64_t& selectedId) {
    if (selection != nullptr && !selection->empty()) {
        auto entities = selection->getSelectedEntities();
        for (const auto& h : entities) {
            if (world.isAlive(h)) {
                world.destroyEntity(h);
            }
        }
        selection->clear();
        selectedId = 0;
    } else if (selectedId != 0) {
        world.destroyEntity(world::EntityHandle(selectedId));
        selectedId = 0;
    }
}

bool caseInsensitiveContains(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) {
        return true;
    }
    if (haystack.size() < needle.size()) {
        return false;
    }
    auto it = std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(),
                          [](char ch1, char ch2) {
                              return std::tolower(static_cast<unsigned char>(ch1)) ==
                                     std::tolower(static_cast<unsigned char>(ch2));
                          });
    return it != haystack.end();
}

bool entityMatchesFilter(world::World& world, world::EntityHandle handle,
                         std::string_view searchFilter, ComponentFilter compFilter) {
    if (!world.isAlive(handle)) {
        return false;
    }
    flecs::world& ecs = world.getRawWorld();
    auto e = ecs.entity(handle.id);
    if (!e.is_valid()) {
        return false;
    }

    if (compFilter == ComponentFilter::Transform && !e.has<physics::PhysicsTransformComponent>() &&
        !e.has<world::TransformComponent>()) {
        return false;
    }
    if (compFilter == ComponentFilter::Physics && !e.has<physics::RigidBodyComponent>()) {
        return false;
    }
    if (compFilter == ComponentFilter::Script && !e.has<script::ScriptComponent>()) {
        return false;
    }

    if (!searchFilter.empty()) {
        std::string_view name = world.getEntityName(handle);
        if (name.empty()) {
            char fallbackName[64];
            std::snprintf(fallbackName, sizeof(fallbackName), "Entity #%llu",
                          static_cast<unsigned long long>(handle.id));
            if (!caseInsensitiveContains(fallbackName, searchFilter)) {
                return false;
            }
        } else if (!caseInsensitiveContains(name, searchFilter)) {
            return false;
        }
    }

    return true;
}

bool entityOrDescendantsMatch(world::World& world, const std::vector<world::EntityHandle>& entities,
                              std::string_view searchFilter, ComponentFilter compFilter) {
    for (world::EntityHandle h : entities) {
        if (entityMatchesFilter(world, h, searchFilter, compFilter)) {
            return true;
        }
        auto children = world.getChildren(h);
        if (entityOrDescendantsMatch(world, children, searchFilter, compFilter)) {
            return true;
        }
    }
    return false;
}

} // namespace

void HierarchyPanel::startRenaming(world::EntityHandle entity, std::string_view currentName) {
    renamingEntity_ = entity;
    renameBuffer_.fill('\0');
    size_t copyLen = std::min(currentName.size(), renameBuffer_.size() - 1);
    for (size_t i = 0; i < copyLen; ++i) {
        renameBuffer_[i] = currentName[i];
    }
    renameBuffer_[copyLen] = '\0';
    focusRenameInput_ = true;
}

void HierarchyPanel::commitRename(EditorContext& ctx) {
    if (ctx.world != nullptr && renamingEntity_.isValid()) {
        size_t start = 0;
        while (start < renameBuffer_.size() && renameBuffer_[start] != '\0' &&
               std::isspace(static_cast<unsigned char>(renameBuffer_[start]))) {
            ++start;
        }
        if (renameBuffer_[start] != '\0') {
            size_t end = start;
            while (end < renameBuffer_.size() && renameBuffer_[end] != '\0') {
                ++end;
            }
            while (end > start &&
                   std::isspace(static_cast<unsigned char>(renameBuffer_[end - 1]))) {
                --end;
            }
            if (end > start) {
                std::string_view newName(&renameBuffer_[start], end - start);
                ctx.world->setEntityName(renamingEntity_, newName);
                ctx.markDirty();
            }
        }
    }
    cancelRename();
}

void HierarchyPanel::cancelRename() noexcept {
    renamingEntity_ = world::EntityHandle{};
    renameBuffer_.fill('\0');
    focusRenameInput_ = false;
}

void HierarchyPanel::drawEntityNode(EditorContext& ctx, world::EntityHandle handle,
                                    std::vector<world::EntityHandle>& displayedHandles,
                                    int& entityCount, std::string_view searchFilter,
                                    ComponentFilter compFilter) {
    if (!handle.isValid() || ctx.world == nullptr || !ctx.world->isAlive(handle)) {
        return;
    }

    flecs::world& ecs = ctx.world->getRawWorld();
    flecs::entity e = ecs.entity(handle.id);
    if (!e.is_valid()) {
        return;
    }

    std::string_view nameSv = ctx.world->getEntityName(handle);
    char fallbackName[64];
    const char* name = nullptr;
    if (!nameSv.empty()) {
        const size_t copyLen = std::min(nameSv.size(), sizeof(fallbackName) - 1);
        std::memcpy(fallbackName, nameSv.data(), copyLen);
        fallbackName[copyLen] = '\0';
        name = fallbackName;
    } else {
        std::snprintf(fallbackName, sizeof(fallbackName), "Entity #%llu",
                      static_cast<unsigned long long>(handle.id));
        name = fallbackName;
    }

    bool selfMatches = entityMatchesFilter(*ctx.world, handle, searchFilter, compFilter);

    const bool hasChildren = ctx.world->hasChildren(handle);
    std::vector<world::EntityHandle> children;

    bool anyDescendantMatches = false;
    if (!searchFilter.empty() || compFilter != ComponentFilter::All) {
        if (hasChildren) {
            children = ctx.world->getChildren(handle);
            std::sort(children.begin(), children.end(),
                      [](world::EntityHandle a, world::EntityHandle b) { return a.id < b.id; });
            anyDescendantMatches =
                entityOrDescendantsMatch(*ctx.world, children, searchFilter, compFilter);
        }
        if (!selfMatches && !anyDescendantMatches) {
            return;
        }
    }

    if (selfMatches) {
        displayedHandles.push_back(handle);
        ++entityCount;
    }

    bool isRenamingThis = (renamingEntity_ == handle);

    if (isRenamingThis) {
        if (focusRenameInput_) {
            ImGui::SetKeyboardFocusHere();
            focusRenameInput_ = false;
        }
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 70.0F);
        ImGuiInputTextFlags renameFlags =
            ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll;
        if (ImGui::InputText("##InlineRename", renameBuffer_.data(), renameBuffer_.size(),
                             renameFlags)) {
            commitRename(ctx);
        }
        if (ImGui::IsItemDeactivated() && !ImGui::IsItemDeactivatedAfterEdit()) {
            commitRename(ctx);
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            cancelRename();
        }
    } else {
        char label[128];
        std::snprintf(label, sizeof(label), "%s##%llu", name,
                      static_cast<unsigned long long>(handle.id));

        bool isSelected = false;
        if (ctx.selection != nullptr) {
            isSelected = ctx.selection->isSelected(handle);
        } else {
            isSelected = (ctx.selectedEntityId == handle.id);
        }

        ImGuiTreeNodeFlags nodeFlags = ImGuiTreeNodeFlags_SpanAvailWidth;

        if (hasChildren) {
            nodeFlags |= ImGuiTreeNodeFlags_OpenOnArrow;
            if (!searchFilter.empty() && anyDescendantMatches) {
                nodeFlags |= ImGuiTreeNodeFlags_DefaultOpen;
            }
        } else {
            nodeFlags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
        }

        if (isSelected) {
            nodeFlags |= ImGuiTreeNodeFlags_Selected;
        }

        void* nodeId = reinterpret_cast<void*>(static_cast<uintptr_t>(handle.id));
        bool nodeOpen = ImGui::TreeNodeEx(nodeId, nodeFlags, "%s", label);

        // Selection click handling
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                startRenaming(handle, name);
            } else if (ctx.selection != nullptr) {
                if (ImGui::GetIO().KeyCtrl) {
                    ctx.selection->toggle(handle);
                } else if (ImGui::GetIO().KeyShift) {
                    ctx.selection->selectRange(displayedHandles, handle);
                } else {
                    ctx.selection->select(handle, false);
                }
                ctx.selectedEntityId = ctx.selection->getPrimarySelected().id;
            } else {
                ctx.selectedEntityId = handle.id;
            }
        }

        // Drag source
        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_None)) {
            uint64_t dragId = handle.id;
            ImGui::SetDragDropPayload(kHierarchyEntityDragPayload, &dragId, sizeof(uint64_t));
            ImGui::Text("Move %s", name);
            ImGui::EndDragDropSource();
        }

        // Drop target on this node
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* payload =
                    ImGui::AcceptDragDropPayload(kHierarchyEntityDragPayload)) {
                if (payload->DataSize == sizeof(uint64_t)) {
                    uint64_t draggedId = *static_cast<const uint64_t*>(payload->Data);
                    world::EntityHandle draggedHandle(draggedId);
                    if (draggedHandle.isValid() && draggedHandle != handle) {
                        bool ok = reparentEntity(*ctx.world, draggedHandle, handle, true);
                        if (ok) {
                            ctx.markDirty();
                        }
                    }
                }
            }
            ImGui::EndDragDropTarget();
        }

        // Badges aligned to right edge
        const auto& theme = getActiveThemeColors();
        float rightEdge = ImGui::GetWindowContentRegionMax().x;
        if (e.has<physics::PhysicsTransformComponent>() || e.has<world::TransformComponent>()) {
            ImGui::SameLine(rightEdge - 70.0F);
            ImGui::TextColored(toImVec4(theme.colorAxisZ.withAlpha(0.85F)), "[Tr]");
        }
        if (e.has<physics::RigidBodyComponent>()) {
            ImGui::SameLine(rightEdge - 45.0F);
            ImGui::TextColored(toImVec4(theme.statusWarning.withAlpha(0.85F)), "[RB]");
        }
        if (e.has<script::ScriptComponent>()) {
            ImGui::SameLine(rightEdge - 20.0F);
            ImGui::TextColored(toImVec4(theme.badgeScript.withAlpha(0.85F)), "[L]");
        }

        // Context menu
        char contextId[64];
        std::snprintf(contextId, sizeof(contextId), "EntityCtx_%llu",
                      static_cast<unsigned long long>(handle.id));
        if (ImGui::BeginPopupContextItem(contextId)) {
            if (ctx.selection != nullptr) {
                if (!ctx.selection->isSelected(handle)) {
                    ctx.selection->select(handle, false);
                }
            }
            ctx.selectedEntityId = handle.id;

            if (ImGui::MenuItem("Rename", "F2")) {
                startRenaming(handle, name);
            }
            if (ImGui::MenuItem("Duplicate Entity", "Ctrl+D")) {
                auto clone = duplicateEntity(*ctx.world, handle);
                if (clone.isValid()) {
                    if (ctx.selection != nullptr) {
                        ctx.selection->select(clone, false);
                    }
                    ctx.selectedEntityId = clone.id;
                    ctx.markDirty();
                }
            }

            ImGui::Separator();

            // Hierarchy reparenting actions
            if (ctx.world->getParent(handle).isValid()) {
                if (ImGui::MenuItem("Detach to Root")) {
                    reparentEntity(*ctx.world, handle, world::EntityHandle{}, true);
                    ctx.markDirty();
                }
            }

            world::EntityHandle primary = (ctx.selection != nullptr)
                                              ? ctx.selection->getPrimarySelected()
                                              : world::EntityHandle(ctx.selectedEntityId);
            if (primary.isValid() && primary != handle &&
                !ctx.world->isDescendantOf(handle, primary)) {
                if (ImGui::MenuItem("Move Here (Preserve World Transform)")) {
                    reparentEntity(*ctx.world, primary, handle, true);
                    ctx.markDirty();
                }
                if (ImGui::MenuItem("Move Here (Preserve Local Transform)")) {
                    reparentEntity(*ctx.world, primary, handle, false);
                    ctx.markDirty();
                }
            }

            ImGui::Separator();

            bool hasMultiSelection = (ctx.selection != nullptr && ctx.selection->count() > 1 &&
                                      ctx.selection->isSelected(handle));
            if (hasMultiSelection) {
                char delLabel[64];
                std::snprintf(delLabel, sizeof(delLabel), "Delete %zu Entities",
                              ctx.selection->count());
                if (ImGui::MenuItem(delLabel, "Delete")) {
                    deleteSelectedEntities(*ctx.world, ctx.selection, ctx.selectedEntityId);
                    ctx.markDirty();
                }
            } else {
                if (ImGui::MenuItem("Delete Entity", "Delete")) {
                    ctx.world->destroyEntity(handle);
                    if (ctx.selection != nullptr) {
                        ctx.selection->deselect(handle);
                    }
                    if (ctx.selectedEntityId == handle.id) {
                        ctx.selectedEntityId = 0;
                    }
                    ctx.markDirty();
                }
            }
            ImGui::EndPopup();
        }

        // Recurse children if node is open
        if (hasChildren && nodeOpen) {
            if (children.empty()) {
                children = ctx.world->getChildren(handle);
                std::sort(children.begin(), children.end(),
                          [](world::EntityHandle a, world::EntityHandle b) { return a.id < b.id; });
            }
            for (world::EntityHandle child : children) {
                drawEntityNode(ctx, child, displayedHandles, entityCount, searchFilter, compFilter);
            }
            ImGui::TreePop();
        }
    }
}

void HierarchyPanel::draw(EditorContext& ctx) {
    ENG_CPU_PROFILE_SCOPE(SceneHierarchyPanel);
    if (!isOpen_) {
        return;
    }

    if (ImGui::Begin(getDisplayName().data(), &isOpen_)) {
        if (ctx.world != nullptr) {
            if (ctx.isRuntimeActive) {
                const auto& theme = getActiveThemeColors();
                drawStatusPill("LIVE RUNTIME WORLD", theme.statusSuccess);
                ImGui::SameLine();
                ImGui::TextDisabled("- simulation entities (ephemeral)");
                ImGui::Separator();
            }

            // Search Bar & Filter Controls
            float availW = ImGui::GetContentRegionAvail().x;
            float addBtnW = 60.0F;
            float clearBtnW = (searchFilter_[0] != '\0') ? 22.0F : 0.0F;
            float searchInputW = availW - addBtnW - clearBtnW - (clearBtnW > 0.0F ? 12.0F : 8.0F);

            ImGui::SetNextItemWidth(searchInputW);
            ImGui::InputTextWithHint("##HierarchySearch", "Search entities...",
                                     searchFilter_.data(), searchFilter_.size());
            if (clearBtnW > 0.0F) {
                ImGui::SameLine();
                if (ImGui::Button("X", ImVec2(clearBtnW, 0.0F))) {
                    searchFilter_.fill('\0');
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("+ Add", ImVec2(addBtnW, 0.0F))) {
                ImGui::OpenPopup("AddEntityPopup");
            }

            // Component filter chips
            auto drawFilterChip = [&](const char* label, ComponentFilter filter) {
                bool active = (componentFilter_ == filter);
                const auto& theme = getActiveThemeColors();
                if (active) {
                    ImGui::PushStyleColor(ImGuiCol_Button, toImVec4(theme.accentPrimary));
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, toImVec4(theme.accentHovered));
                    ImGui::PushStyleColor(ImGuiCol_Text, toImVec4(theme.textInverse));
                } else {
                    ImGui::PushStyleColor(ImGuiCol_Button, toImVec4(theme.buttonNormal));
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, toImVec4(theme.buttonHovered));
                    ImGui::PushStyleColor(ImGuiCol_Text, toImVec4(theme.textSecondary));
                }
                if (ImGui::SmallButton(label)) {
                    componentFilter_ = filter;
                }
                ImGui::PopStyleColor(3);
            };

            drawFilterChip("All", ComponentFilter::All);
            ImGui::SameLine();
            drawFilterChip("Transform", ComponentFilter::Transform);
            ImGui::SameLine();
            drawFilterChip("Physics", ComponentFilter::Physics);
            ImGui::SameLine();
            drawFilterChip("Script", ComponentFilter::Script);

            if (ImGui::BeginPopup("AddEntityPopup")) {
                flecs::world& ecs = ctx.world->getRawWorld();
                if (ImGui::MenuItem("Create Empty Entity")) {
                    auto name = generateUniqueEntityName(ecs, "EmptyEntity");
                    auto h = ctx.world->createEntity(name);
                    if (ctx.selection != nullptr) {
                        ctx.selection->select(h, false);
                    }
                    ctx.selectedEntityId = h.id;
                    ctx.markDirty();
                }
                if (ImGui::MenuItem("Create Entity with Transform")) {
                    auto name = generateUniqueEntityName(ecs, "Entity");
                    auto h = ctx.world->createEntity(name);
                    ctx.world->setComponent(h, world::TransformComponent{Transform{}});
                    if (ctx.selection != nullptr) {
                        ctx.selection->select(h, false);
                    }
                    ctx.selectedEntityId = h.id;
                    ctx.markDirty();
                }
                ImGui::Separator();
                if (ImGui::MenuItem("3D Physics Cube")) {
                    auto name = generateUniqueEntityName(ecs, "PhysicsCube");
                    auto h = ctx.world->createEntity(name);
                    ctx.world->setComponent(
                        h, world::TransformComponent{Transform{Vec3{0.0F, 2.0F, 0.0F}}});
                    ctx.world->setComponent(h, physics::PhysicsTransformComponent{
                                                   .transform = Transform{Vec3{0.0F, 2.0F, 0.0F}},
                                               });
                    ctx.world->setComponent(h,
                                            physics::RigidBodyComponent{
                                                .bodyHandle = {},
                                                .motionType = physics::MotionType::Dynamic,
                                                .collisionLayer = physics::CollisionLayer::kMoving,
                                            });
                    if (ctx.selection != nullptr) {
                        ctx.selection->select(h, false);
                    }
                    ctx.selectedEntityId = h.id;
                    ctx.markDirty();
                }
                if (ImGui::MenuItem("3D Physics Sphere")) {
                    auto name = generateUniqueEntityName(ecs, "PhysicsSphere");
                    auto h = ctx.world->createEntity(name);
                    ctx.world->setComponent(
                        h, world::TransformComponent{Transform{Vec3{1.0F, 4.0F, 0.0F}}});
                    ctx.world->setComponent(h, physics::PhysicsTransformComponent{
                                                   .transform = Transform{Vec3{1.0F, 4.0F, 0.0F}},
                                               });
                    ctx.world->setComponent(h,
                                            physics::RigidBodyComponent{
                                                .bodyHandle = {},
                                                .motionType = physics::MotionType::Dynamic,
                                                .collisionLayer = physics::CollisionLayer::kMoving,
                                            });
                    if (ctx.selection != nullptr) {
                        ctx.selection->select(h, false);
                    }
                    ctx.selectedEntityId = h.id;
                    ctx.markDirty();
                }
                ImGui::EndPopup();
            }

            ImGui::Separator();

            ImGui::BeginChild("HierarchyTreeRegion", ImVec2(0.0F, 0.0F), false,
                              ImGuiWindowFlags_AlwaysVerticalScrollbar);

            auto roots = ctx.world->getRootEntities();
            std::sort(roots.begin(), roots.end(),
                      [](world::EntityHandle a, world::EntityHandle b) { return a.id < b.id; });

            std::vector<world::EntityHandle> displayedHandles;
            displayedHandles.reserve(roots.size() * 2);
            int entityCount = 0;

            std::string_view searchView(searchFilter_.data());

            std::vector<world::EntityHandle> candidateRoots;
            if (searchView.empty() && componentFilter_ == ComponentFilter::All) {
                candidateRoots = std::move(roots);
            } else {
                candidateRoots.reserve(roots.size());
                for (world::EntityHandle root : roots) {
                    if (entityMatchesFilter(*ctx.world, root, searchView, componentFilter_) ||
                        (ctx.world->hasChildren(root) &&
                         entityOrDescendantsMatch(*ctx.world, ctx.world->getChildren(root),
                                                  searchView, componentFilter_))) {
                        candidateRoots.push_back(root);
                    }
                }
            }

            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(candidateRoots.size()));
            while (clipper.Step()) {
                for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                    drawEntityNode(ctx, candidateRoots[static_cast<size_t>(i)], displayedHandles,
                                   entityCount, searchView, componentFilter_);
                }
            }

            if (roots.empty() && ctx.world->getAllEntities().empty()) {
                ImGui::Spacing();
                ImGui::TextDisabled("No entities in scene.");
                ImGui::TextDisabled("Click '+ Add' above to create an entity.");
            } else if (entityCount == 0) {
                ImGui::Spacing();
                ImGui::TextDisabled("No entities match search or filter.");
            }

            // Drop target on empty space below the tree to detach to root
            float remainingY = ImGui::GetContentRegionAvail().y;
            ImGui::Dummy(ImVec2(ImGui::GetContentRegionAvail().x, std::max(remainingY, 30.0F)));
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* payload =
                        ImGui::AcceptDragDropPayload(kHierarchyEntityDragPayload)) {
                    if (payload->DataSize == sizeof(uint64_t)) {
                        uint64_t draggedId = *static_cast<const uint64_t*>(payload->Data);
                        world::EntityHandle draggedHandle(draggedId);
                        if (draggedHandle.isValid() &&
                            ctx.world->getParent(draggedHandle).isValid()) {
                            bool ok = reparentEntity(*ctx.world, draggedHandle,
                                                     world::EntityHandle{}, true);
                            if (ok) {
                                ctx.markDirty();
                            }
                        }
                    }
                }
                ImGui::EndDragDropTarget();
            }

            // Context menu on empty background
            if (ImGui::BeginPopupContextWindow("HierarchyBgCtx",
                                               ImGuiPopupFlags_MouseButtonRight |
                                                   ImGuiPopupFlags_NoOpenOverItems)) {
                flecs::world& ecs = ctx.world->getRawWorld();
                if (ImGui::MenuItem("Create Empty Entity")) {
                    auto name = generateUniqueEntityName(ecs, "EmptyEntity");
                    auto h = ctx.world->createEntity(name);
                    if (ctx.selection != nullptr) {
                        ctx.selection->select(h, false);
                    }
                    ctx.selectedEntityId = h.id;
                    ctx.markDirty();
                }
                if (ImGui::MenuItem("Create Entity with Transform")) {
                    auto name = generateUniqueEntityName(ecs, "Entity");
                    auto h = ctx.world->createEntity(name);
                    ctx.world->setComponent(h, world::TransformComponent{Transform{}});
                    if (ctx.selection != nullptr) {
                        ctx.selection->select(h, false);
                    }
                    ctx.selectedEntityId = h.id;
                    ctx.markDirty();
                }
                if (ImGui::MenuItem("Create Physics Cube")) {
                    auto name = generateUniqueEntityName(ecs, "PhysicsCube");
                    auto h = ctx.world->createEntity(name);
                    ctx.world->setComponent(
                        h, world::TransformComponent{Transform{Vec3{0.0F, 2.0F, 0.0F}}});
                    ctx.world->setComponent(h, physics::PhysicsTransformComponent{
                                                   .transform = Transform{Vec3{0.0F, 2.0F, 0.0F}},
                                               });
                    ctx.world->setComponent(h,
                                            physics::RigidBodyComponent{
                                                .bodyHandle = {},
                                                .motionType = physics::MotionType::Dynamic,
                                                .collisionLayer = physics::CollisionLayer::kMoving,
                                            });
                    if (ctx.selection != nullptr) {
                        ctx.selection->select(h, false);
                    }
                    ctx.selectedEntityId = h.id;
                    ctx.markDirty();
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Select All", "Ctrl+A")) {
                    if (ctx.selection != nullptr) {
                        ctx.selection->selectAll(displayedHandles);
                        ctx.selectedEntityId = ctx.selection->getPrimarySelected().id;
                    }
                }
                if (ImGui::MenuItem("Clear Selection", "Esc")) {
                    if (ctx.selection != nullptr) {
                        ctx.selection->clear();
                        ctx.selectedEntityId = 0;
                    }
                }
                ImGui::EndPopup();
            }

            ImGui::EndChild();

            // Keyboard shortcut F2 to rename selected entity
            if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) &&
                ImGui::IsKeyPressed(ImGuiKey_F2) && !renamingEntity_.isValid()) {
                world::EntityHandle target{};
                if (ctx.selection != nullptr) {
                    target = ctx.selection->getPrimarySelected();
                } else if (ctx.selectedEntityId != 0) {
                    target = world::EntityHandle(ctx.selectedEntityId);
                }
                if (target.isValid() && ctx.world->isAlive(target)) {
                    startRenaming(target, ctx.world->getEntityName(target));
                }
            }

            // Keyboard shortcut Ctrl+D to duplicate selected entity
            if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) && ImGui::GetIO().KeyCtrl &&
                ImGui::IsKeyPressed(ImGuiKey_D) && !renamingEntity_.isValid()) {
                world::EntityHandle target{};
                if (ctx.selection != nullptr) {
                    target = ctx.selection->getPrimarySelected();
                } else if (ctx.selectedEntityId != 0) {
                    target = world::EntityHandle(ctx.selectedEntityId);
                }
                if (target.isValid() && ctx.world->isAlive(target)) {
                    auto clone = duplicateEntity(*ctx.world, target);
                    if (clone.isValid()) {
                        if (ctx.selection != nullptr) {
                            ctx.selection->select(clone, false);
                        }
                        ctx.selectedEntityId = clone.id;
                        ctx.markDirty();
                    }
                }
            }

            // Keyboard shortcut Delete to delete selected entities
            if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) &&
                ImGui::IsKeyPressed(ImGuiKey_Delete) && !renamingEntity_.isValid()) {
                deleteSelectedEntities(*ctx.world, ctx.selection, ctx.selectedEntityId);
                ctx.markDirty();
            }

            // Keyboard shortcut Ctrl+A to select all displayed entities
            if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) && ImGui::GetIO().KeyCtrl &&
                ImGui::IsKeyPressed(ImGuiKey_A) && !renamingEntity_.isValid() &&
                ctx.selection != nullptr) {
                ctx.selection->selectAll(displayedHandles);
                ctx.selectedEntityId = ctx.selection->getPrimarySelected().id;
            }

            // Keyboard shortcut Escape to clear selection
            if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) &&
                ImGui::IsKeyPressed(ImGuiKey_Escape) && !renamingEntity_.isValid() &&
                ctx.selection != nullptr) {
                ctx.selection->clear();
                ctx.selectedEntityId = 0;
            }
        } else {
            ImGui::TextDisabled("No Shared World bound");
        }
    }
    ImGui::End();
}

} // namespace eng::editor
