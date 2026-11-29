/// @file anteray_imconfig.h
/// @brief ANTERAY Engine Dear ImGui compile-time configuration (IMGUI_USER_CONFIG).
///
/// Purpose:
/// Enables ANTERAY's source-level rendering, widget, docking, and interaction
/// customizations in Dear ImGui v1.91.8-docking without altering upstream APIs.

#pragma once

// Use 32-bit vertex indices to support dense editor hierarchies and viewports.
#ifndef ImDrawIdx
#define ImDrawIdx unsigned int
#endif

// Guard flag isolating all ANTERAY source-level ImGui modifications.
#define ANTERAY_IMGUI_CUSTOMIZATION 1
