/// @file vulkan_command_list.cpp
/// @brief Vulkan RhiCommandList command recording and staging buffer implementation.

#include "vulkan_command_list.h"

#include "vulkan_device.h"

#include <algorithm>
#include <cstring>

namespace eng::rhi::vk {

namespace {

struct LayoutAccessInfo {
    VkPipelineStageFlags2 stageMask{VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
    VkAccessFlags2 accessMask{0};
};

[[nodiscard]] LayoutAccessInfo getLayoutAccessInfo(VkImageLayout layout,
                                                   bool isDestination) noexcept {
    switch (layout) {
    case VK_IMAGE_LAYOUT_UNDEFINED:
        return {.stageMask = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, .accessMask = 0};
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
        return {.stageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                .accessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT};
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
        return {.stageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                .accessMask = VK_ACCESS_2_TRANSFER_READ_BIT};
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
        return {.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                .accessMask = isDestination ? (VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
                                               VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT)
                                            : VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT};
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
        return {.stageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                             VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                .accessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                              VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT};
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
        return {.stageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                             VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                .accessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT};
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
        return {.stageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                             VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                .accessMask = VK_ACCESS_2_SHADER_READ_BIT};
    case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:
        return {.stageMask = VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, .accessMask = 0};
    case VK_IMAGE_LAYOUT_GENERAL:
    default:
        return {.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                .accessMask = isDestination
                                  ? (VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT)
                                  : (VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT)};
    }
}

} // namespace

VulkanCommandList::VulkanCommandList(VulkanDevice& device, VkCommandPool pool,
                                     VkCommandBuffer cmdBuffer) noexcept
    : device_(&device), pool_(pool), cmdBuffer_(cmdBuffer) {
    if (cmdBuffer != VK_NULL_HANDLE) {
        slots_.push_back(CommandSlot{.cmd = cmdBuffer, .submittedSerial = 0});
    }
    if (device_ != nullptr) {
        device_->registerCommandList(this);
    }
}

VulkanCommandList::~VulkanCommandList() noexcept {
    if (device_ != nullptr) {
        const uint64_t completed = device_->pollCompletedSubmissionSerial();
        const uint64_t activeSerial =
            (activeSlotIndex_ < slots_.size()) ? slots_[activeSlotIndex_].submittedSerial : 0;
        if (!stagingBuffers_.empty()) {
            if (activeSerial > completed) {
                for (auto& staging : stagingBuffers_) {
                    device_->deferStagingBuffer(staging.buffer, staging.memory, activeSerial);
                }
                stagingBuffers_.clear();
            } else {
                cleanupStagingResources();
            }
        }
        if (pool_ != VK_NULL_HANDLE) {
            for (auto& slot : slots_) {
                if (slot.cmd != VK_NULL_HANDLE) {
                    if (slot.submittedSerial > completed) {
                        device_->deferCommandBufferFree(pool_, slot.cmd, slot.submittedSerial);
                    } else {
                        vkFreeCommandBuffers(device_->getLogicalDevice(), pool_, 1, &slot.cmd);
                    }
                    slot.cmd = VK_NULL_HANDLE;
                }
            }
        }
        slots_.clear();
        cmdBuffer_ = VK_NULL_HANDLE;
        device_->unregisterCommandList(this);
        device_ = nullptr;
    }
}

void VulkanCommandList::onDeviceDestroyed() noexcept {
    if (device_ != nullptr) {
        cleanupStagingResources();
        slots_.clear();
        cmdBuffer_ = VK_NULL_HANDLE;
        pool_ = VK_NULL_HANDLE;
        device_ = nullptr;
    }
}

void VulkanCommandList::setSubmittedSerial(uint64_t serial) noexcept {
    if (activeSlotIndex_ < slots_.size()) {
        slots_[activeSlotIndex_].submittedSerial = serial;
    }
}

void VulkanCommandList::begin() {
    if (device_ == nullptr || cmdBuffer_ == VK_NULL_HANDLE) {
        return;
    }
    const uint64_t completed = device_->pollCompletedSubmissionSerial();
    size_t chosenSlot = slots_.size();
    for (size_t i = 0; i < slots_.size(); ++i) {
        if (slots_[i].submittedSerial <= completed) {
            chosenSlot = i;
            break;
        }
    }
    if (chosenSlot == slots_.size() && slots_.size() < 4 && pool_ != VK_NULL_HANDLE) {
        VkCommandBufferAllocateInfo allocInfo{
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .pNext = nullptr,
            .commandPool = pool_,
            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        };
        VkCommandBuffer newCmd = VK_NULL_HANDLE;
        if (vkAllocateCommandBuffers(device_->getLogicalDevice(), &allocInfo, &newCmd) ==
                VK_SUCCESS &&
            newCmd != VK_NULL_HANDLE) {
            chosenSlot = slots_.size();
            slots_.push_back(CommandSlot{.cmd = newCmd, .submittedSerial = 0});
        }
    }
    if (chosenSlot == slots_.size()) {
        // All command buffer slots are still executing on the GPU; drain before reusing slot 0.
        device_->waitIdle();
        chosenSlot = 0;
    }
    activeSlotIndex_ = chosenSlot;
    cmdBuffer_ = slots_[activeSlotIndex_].cmd;

    cleanupStagingResources();
    vkResetCommandBuffer(cmdBuffer_, 0);

    boundPipelineHandle_ = {};
    boundPipeline_ = VK_NULL_HANDLE;
    boundLayoutHandle_ = {};
    boundLayout_ = VK_NULL_HANDLE;
    hasUnboundDraw_ = false;
    isInsideRenderPass_ = false;
    targetsSwapchain_ = false;
    currentRenderImage_ = VK_NULL_HANDLE;
    activeColorTarget_ = {};
    activeDepthTarget_ = {};
    activeColorFormat_ = TextureFormat::Undefined;
    activeDepthFormat_ = TextureFormat::Undefined;
    hasFormatMismatch_ = false;
    pipelineBindCount_ = 0;
    bindDescriptorSetsCount_ = 0;
    pushConstantCount_ = 0;

    VkCommandBufferBeginInfo beginInfo{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .pNext = nullptr,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        .pInheritanceInfo = nullptr,
    };

    vkBeginCommandBuffer(cmdBuffer_, &beginInfo);
    isRecording_ = true;
}

void VulkanCommandList::end() {
    if (isRecording_ && device_ != nullptr && cmdBuffer_ != VK_NULL_HANDLE) {
        if (isInsideRenderPass_) {
            endRenderPass();
        }
        vkEndCommandBuffer(cmdBuffer_);
        isRecording_ = false;
    }
}

void VulkanCommandList::beginRenderPass(const RenderPassBeginInfo& info) {
    if (!isRecording_ || device_ == nullptr || cmdBuffer_ == VK_NULL_HANDLE) {
        return;
    }
    if (isInsideRenderPass_) {
        ENG_LOG_WARN("Vulkan", "beginRenderPass ignored: already inside an active render pass");
        return;
    }

    if (info.colorTarget.isValid() || info.depthTarget.isValid()) {
        // Offscreen Render Target path (Color + Depth, Color-only, or Depth-only)
        bool hasColor = false;
        const TextureDesc* colorDesc = nullptr;
        VkImage colorImage = VK_NULL_HANDLE;
        VkImageView colorView = VK_NULL_HANDLE;
        VkImageMemoryBarrier2 colorBarrier{};

        if (info.colorTarget.isValid()) {
            if (!device_->isTextureValid(info.colorTarget)) {
                ENG_LOG_ERROR("Vulkan",
                              "beginRenderPass failed: invalid offscreen color target handle");
                return;
            }
            colorDesc = device_->getTextureDesc(info.colorTarget);
            if (colorDesc == nullptr ||
                !hasFlag(colorDesc->usage, TextureUsageFlags::ColorAttachment) ||
                !isColorFormat(colorDesc->format)) {
                ENG_LOG_ERROR("Vulkan",
                              "beginRenderPass failed: colorTarget lacks ColorAttachment usage or "
                              "is not a color format");
                return;
            }
            colorImage = device_->resolveTextureImage(info.colorTarget);
            colorView = device_->resolveTextureView(info.colorTarget);
            if (colorImage == VK_NULL_HANDLE || colorView == VK_NULL_HANDLE) {
                ENG_LOG_ERROR("Vulkan",
                              "beginRenderPass failed: resolved color image or view is null");
                return;
            }
            hasColor = true;

            VkImageLayout oldColorLayout = device_->getTextureLayout(info.colorTarget);
            colorBarrier = VkImageMemoryBarrier2{
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                .pNext = nullptr,
                .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                .srcAccessMask = (oldColorLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
                                     ? VK_ACCESS_2_SHADER_READ_BIT
                                     : 0,
                .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                .dstAccessMask =
                    VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT,
                .oldLayout = oldColorLayout,
                .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = colorImage,
                .subresourceRange =
                    {
                        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                        .baseMipLevel = 0,
                        .levelCount = 1,
                        .baseArrayLayer = 0,
                        .layerCount = 1,
                    },
            };
        }

        bool hasDepth = false;
        const TextureDesc* depthDesc = nullptr;
        VkImage depthImage = VK_NULL_HANDLE;
        VkImageView depthView = VK_NULL_HANDLE;
        VkImageMemoryBarrier2 depthBarrier{};

        if (info.depthTarget.isValid()) {
            if (!device_->isTextureValid(info.depthTarget)) {
                ENG_LOG_ERROR("Vulkan",
                              "beginRenderPass failed: invalid offscreen depth target handle");
                return;
            }
            depthDesc = device_->getTextureDesc(info.depthTarget);
            if (depthDesc == nullptr ||
                !hasFlag(depthDesc->usage, TextureUsageFlags::DepthStencilAttachment) ||
                !isDepthFormat(depthDesc->format)) {
                ENG_LOG_ERROR("Vulkan",
                              "beginRenderPass failed: depthTarget lacks DepthStencilAttachment "
                              "usage or is not a depth format");
                return;
            }
            if (hasColor &&
                (depthDesc->width != colorDesc->width || depthDesc->height != colorDesc->height)) {
                ENG_LOG_ERROR("Vulkan",
                              "beginRenderPass failed: color and depth attachment dimensions "
                              "mismatch");
                return;
            }
            depthImage = device_->resolveTextureImage(info.depthTarget);
            depthView = device_->resolveTextureView(info.depthTarget);
            if (depthImage == VK_NULL_HANDLE || depthView == VK_NULL_HANDLE) {
                ENG_LOG_ERROR("Vulkan",
                              "beginRenderPass failed: resolved depth image or view is null");
                return;
            }
            hasDepth = true;

            VkImageLayout oldDepthLayout = device_->getTextureLayout(info.depthTarget);
            VkAccessFlags2 srcAccess = 0;
            if (oldDepthLayout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL) {
                srcAccess = VK_ACCESS_2_SHADER_READ_BIT;
            } else if (oldDepthLayout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
                srcAccess = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            } else if (oldDepthLayout != VK_IMAGE_LAYOUT_UNDEFINED) {
                srcAccess = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                            VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
            }
            depthBarrier = VkImageMemoryBarrier2{
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                .pNext = nullptr,
                .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                .srcAccessMask = srcAccess,
                .dstStageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                                VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                .dstAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                                 VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT,
                .oldLayout = oldDepthLayout,
                .newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = depthImage,
                .subresourceRange =
                    {
                        .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                        .baseMipLevel = 0,
                        .levelCount = 1,
                        .baseArrayLayer = 0,
                        .layerCount = 1,
                    },
            };
        }

        uint32_t baseWidth = hasColor ? colorDesc->width : depthDesc->width;
        uint32_t baseHeight = hasColor ? colorDesc->height : depthDesc->height;
        uint32_t offsetX = (info.renderOffsetX < baseWidth) ? info.renderOffsetX : 0;
        uint32_t offsetY = (info.renderOffsetY < baseHeight) ? info.renderOffsetY : 0;
        uint32_t width = (info.renderWidth > 0 && (offsetX + info.renderWidth) <= baseWidth)
                             ? info.renderWidth
                             : (baseWidth - offsetX);
        uint32_t height = (info.renderHeight > 0 && (offsetY + info.renderHeight) <= baseHeight)
                              ? info.renderHeight
                              : (baseHeight - offsetY);

        VkImageMemoryBarrier2 barriers[2];
        uint32_t barrierCount = 0;
        if (hasColor) {
            barriers[barrierCount++] = colorBarrier;
        }
        if (hasDepth) {
            barriers[barrierCount++] = depthBarrier;
        }

        if (barrierCount > 0) {
            VkDependencyInfo depInfo{
                .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                .pNext = nullptr,
                .dependencyFlags = 0,
                .memoryBarrierCount = 0,
                .pMemoryBarriers = nullptr,
                .bufferMemoryBarrierCount = 0,
                .pBufferMemoryBarriers = nullptr,
                .imageMemoryBarrierCount = barrierCount,
                .pImageMemoryBarriers = barriers,
            };
            vkCmdPipelineBarrier2(cmdBuffer_, &depInfo);
            if (hasColor) {
                device_->setTextureLayout(info.colorTarget,
                                          VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
            }
            if (hasDepth) {
                device_->setTextureLayout(info.depthTarget,
                                          VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
            }
        }

        VkRenderingAttachmentInfo colorAttachment{
            .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .pNext = nullptr,
            .imageView = colorView,
            .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .resolveMode = VK_RESOLVE_MODE_NONE,
            .resolveImageView = VK_NULL_HANDLE,
            .resolveImageLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .loadOp = info.clearTarget ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .clearValue =
                {
                    .color =
                        {
                            .float32 = {info.clearColor[0], info.clearColor[1], info.clearColor[2],
                                        info.clearColor[3]},
                        },
                },
        };

        VkRenderingAttachmentInfo depthAttachment{
            .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .pNext = nullptr,
            .imageView = depthView,
            .imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            .resolveMode = VK_RESOLVE_MODE_NONE,
            .resolveImageView = VK_NULL_HANDLE,
            .resolveImageLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .loadOp =
                info.clearDepthTarget ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .clearValue =
                {
                    .depthStencil =
                        {
                            .depth = info.clearDepth,
                            .stencil = 0,
                        },
                },
        };

        VkRenderingInfo renderingInfo{
            .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
            .pNext = nullptr,
            .flags = 0,
            .renderArea =
                {
                    .offset = {static_cast<int32_t>(offsetX), static_cast<int32_t>(offsetY)},
                    .extent = {width, height},
                },
            .layerCount = 1,
            .viewMask = 0,
            .colorAttachmentCount = hasColor ? 1u : 0u,
            .pColorAttachments = hasColor ? &colorAttachment : nullptr,
            .pDepthAttachment = hasDepth ? &depthAttachment : nullptr,
            .pStencilAttachment = nullptr,
        };

        vkCmdBeginRendering(cmdBuffer_, &renderingInfo);
        isInsideRenderPass_ = true;
        currentRenderImage_ = VK_NULL_HANDLE; // Offscreen, not swapchain image
        activeColorTarget_ = info.colorTarget;
        activeDepthTarget_ = info.depthTarget;
        activeColorFormat_ = hasColor ? colorDesc->format : TextureFormat::Undefined;
        activeDepthFormat_ = hasDepth ? depthDesc->format : TextureFormat::Undefined;

        setViewport(0.0F, 0.0F, static_cast<float>(width), static_cast<float>(height), 0.0F, 1.0F);
        setScissor(0, 0, width, height);
        return;
    }

    // Default Swapchain Render Pass
    auto* swapchain = device_->getSwapchain();
    if (swapchain == nullptr) {
        return;
    }

    const uint32_t imgIndex = device_->getCurrentSwapchainImageIndex();
    VkImage swapImage = swapchain->getImage(imgIndex);
    VkImageView swapView = swapchain->getImageView(imgIndex);
    VkExtent2D extent = swapchain->getExtent();

    if (swapImage == VK_NULL_HANDLE || swapView == VK_NULL_HANDLE) {
        return;
    }

    currentRenderImage_ = swapImage;
    targetsSwapchain_ = true;
    activeColorTarget_ = {};
    activeDepthTarget_ = {};
    activeColorFormat_ = TextureFormat::BGRA8_UNORM;
    activeDepthFormat_ = TextureFormat::Undefined;

    // Transition swapchain image: UNDEFINED/PRESENT_SRC -> COLOR_ATTACHMENT_OPTIMAL
    VkImageMemoryBarrier2 barrier{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .pNext = nullptr,
        .srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
        .srcAccessMask = 0,
        .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
        .dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = swapImage,
        .subresourceRange =
            {
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
    };

    VkDependencyInfo depInfo{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .pNext = nullptr,
        .dependencyFlags = 0,
        .memoryBarrierCount = 0,
        .pMemoryBarriers = nullptr,
        .bufferMemoryBarrierCount = 0,
        .pBufferMemoryBarriers = nullptr,
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &barrier,
    };

    vkCmdPipelineBarrier2(cmdBuffer_, &depInfo);

    VkRenderingAttachmentInfo colorAttachment{
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .pNext = nullptr,
        .imageView = swapView,
        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .resolveMode = VK_RESOLVE_MODE_NONE,
        .resolveImageView = VK_NULL_HANDLE,
        .resolveImageLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .loadOp = info.clearTarget ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .clearValue =
            {
                .color =
                    {
                        .float32 = {info.clearColor[0], info.clearColor[1], info.clearColor[2],
                                    info.clearColor[3]},
                    },
            },
    };

    VkRenderingInfo renderingInfo{
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .pNext = nullptr,
        .flags = 0,
        .renderArea =
            {
                .offset = {0, 0},
                .extent = extent,
            },
        .layerCount = 1,
        .viewMask = 0,
        .colorAttachmentCount = 1,
        .pColorAttachments = &colorAttachment,
        .pDepthAttachment = nullptr,
        .pStencilAttachment = nullptr,
    };

    vkCmdBeginRendering(cmdBuffer_, &renderingInfo);
    isInsideRenderPass_ = true;

    setViewport(0.0F, 0.0F, static_cast<float>(extent.width), static_cast<float>(extent.height),
                0.0F, 1.0F);
    setScissor(0, 0, extent.width, extent.height);
}

void VulkanCommandList::endRenderPass() {
    if (!isRecording_ || !isInsideRenderPass_ || device_ == nullptr ||
        cmdBuffer_ == VK_NULL_HANDLE) {
        return;
    }

    vkCmdEndRendering(cmdBuffer_);
    isInsideRenderPass_ = false;

    if (activeColorTarget_.isValid() || activeDepthTarget_.isValid()) {
        VkImageMemoryBarrier2 barriers[2];
        uint32_t count = 0;

        if (activeColorTarget_.isValid()) {
            VkImage colorImage = device_->resolveTextureImage(activeColorTarget_);
            if (colorImage != VK_NULL_HANDLE) {
                barriers[count++] = VkImageMemoryBarrier2{
                    .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                    .pNext = nullptr,
                    .srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                    .srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                    .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                    .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT,
                    .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = colorImage,
                    .subresourceRange =
                        {
                            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                            .baseMipLevel = 0,
                            .levelCount = 1,
                            .baseArrayLayer = 0,
                            .layerCount = 1,
                        },
                };
            }
        }

        if (activeDepthTarget_.isValid()) {
            VkImage depthImage = device_->resolveTextureImage(activeDepthTarget_);
            if (depthImage != VK_NULL_HANDLE) {
                barriers[count++] = VkImageMemoryBarrier2{
                    .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                    .pNext = nullptr,
                    .srcStageMask = VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                    .srcAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                    .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                    .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT,
                    .oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                    .newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = depthImage,
                    .subresourceRange =
                        {
                            .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                            .baseMipLevel = 0,
                            .levelCount = 1,
                            .baseArrayLayer = 0,
                            .layerCount = 1,
                        },
                };
            }
        }

        if (count > 0) {
            VkDependencyInfo depInfo{
                .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                .pNext = nullptr,
                .dependencyFlags = 0,
                .memoryBarrierCount = 0,
                .pMemoryBarriers = nullptr,
                .bufferMemoryBarrierCount = 0,
                .pBufferMemoryBarriers = nullptr,
                .imageMemoryBarrierCount = count,
                .pImageMemoryBarriers = barriers,
            };
            vkCmdPipelineBarrier2(cmdBuffer_, &depInfo);
            if (activeColorTarget_.isValid()) {
                device_->setTextureLayout(activeColorTarget_,
                                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            }
            if (activeDepthTarget_.isValid()) {
                device_->setTextureLayout(activeDepthTarget_,
                                          VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
            }
        }
        activeColorTarget_ = {};
        activeDepthTarget_ = {};
    } else if (currentRenderImage_ != VK_NULL_HANDLE) {
        // Transition swapchain image: COLOR_ATTACHMENT_OPTIMAL -> PRESENT_SRC_KHR
        VkImageMemoryBarrier2 barrier{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .pNext = nullptr,
            .srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
            .srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,
            .dstAccessMask = 0,
            .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = currentRenderImage_,
            .subresourceRange =
                {
                    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                    .baseMipLevel = 0,
                    .levelCount = 1,
                    .baseArrayLayer = 0,
                    .layerCount = 1,
                },
        };

        VkDependencyInfo depInfo{
            .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .pNext = nullptr,
            .dependencyFlags = 0,
            .memoryBarrierCount = 0,
            .pMemoryBarriers = nullptr,
            .bufferMemoryBarrierCount = 0,
            .pBufferMemoryBarriers = nullptr,
            .imageMemoryBarrierCount = 1,
            .pImageMemoryBarriers = &barrier,
        };

        vkCmdPipelineBarrier2(cmdBuffer_, &depInfo);
        currentRenderImage_ = VK_NULL_HANDLE;
    }
}

void VulkanCommandList::clearRect(int32_t x, int32_t y, uint32_t width, uint32_t height, float r,
                                  float g, float b, float a) {
    if (!isRecording_ || !isInsideRenderPass_ || device_ == nullptr ||
        cmdBuffer_ == VK_NULL_HANDLE || width == 0 || height == 0) {
        return;
    }

    VkClearAttachment clearAttachment{
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        .colorAttachment = 0,
        .clearValue =
            {
                .color =
                    {
                        .float32 = {r, g, b, a},
                    },
            },
    };

    VkClearRect clearRect{
        .rect =
            {
                .offset =
                    {
                        .x = std::max(0, x),
                        .y = std::max(0, y),
                    },
                .extent =
                    {
                        .width = width,
                        .height = height,
                    },
            },
        .baseArrayLayer = 0,
        .layerCount = 1,
    };

    vkCmdClearAttachments(cmdBuffer_, 1, &clearAttachment, 1, &clearRect);
}

void VulkanCommandList::setViewport(float x, float y, float width, float height, float minDepth,
                                    float maxDepth) {
    if (!isRecording_ || device_ == nullptr || cmdBuffer_ == VK_NULL_HANDLE) {
        return;
    }
    VkViewport vp{
        .x = x,
        .y = y + height,
        .width = width,
        .height = -height, // Negative height for standard Y-up viewport convention
        .minDepth = minDepth,
        .maxDepth = maxDepth,
    };
    vkCmdSetViewport(cmdBuffer_, 0, 1, &vp);
}

void VulkanCommandList::setScissor(int32_t x, int32_t y, uint32_t width, uint32_t height) {
    if (!isRecording_ || device_ == nullptr || cmdBuffer_ == VK_NULL_HANDLE) {
        return;
    }
    VkRect2D scissor{
        .offset =
            {
                .x = x,
                .y = y,
            },
        .extent =
            {
                .width = width,
                .height = height,
            },
    };
    vkCmdSetScissor(cmdBuffer_, 0, 1, &scissor);
}

void VulkanCommandList::bindPipeline(PipelineHandle pipeline) {
    if (!isRecording_ || device_ == nullptr || cmdBuffer_ == VK_NULL_HANDLE) {
        return;
    }
    VkPipeline vkPipeline = device_->resolvePipeline(pipeline);
    if (vkPipeline != VK_NULL_HANDLE) {
        boundPipelineHandle_ = pipeline;
        boundPipeline_ = vkPipeline;
        const auto* pDesc = device_->getPipelineDesc(pipeline);
        if (pDesc != nullptr) {
            boundLayoutHandle_ = pDesc->layout;
            boundLayout_ = device_->resolvePipelineLayout(pDesc->layout);
        }
        vkCmdBindPipeline(cmdBuffer_, VK_PIPELINE_BIND_POINT_GRAPHICS, vkPipeline);
        ++pipelineBindCount_;
    } else {
        boundPipelineHandle_ = {};
        boundPipeline_ = VK_NULL_HANDLE;
        boundLayoutHandle_ = {};
        boundLayout_ = VK_NULL_HANDLE;
    }
}

void VulkanCommandList::bindDescriptorSets(PipelineLayoutHandle layout, uint32_t firstSet,
                                           std::span<const DescriptorSetHandle> sets,
                                           std::span<const uint32_t> dynamicOffsets) {
    if (!isRecording_ || device_ == nullptr || cmdBuffer_ == VK_NULL_HANDLE || sets.empty()) {
        return;
    }
    VkPipelineLayout vkLayout = device_->resolvePipelineLayout(layout);
    if (vkLayout == VK_NULL_HANDLE) {
        return;
    }

    constexpr size_t kMaxSetsOnStack = 8;
    std::array<VkDescriptorSet, kMaxSetsOnStack> stackSets{};
    std::vector<VkDescriptorSet> heapSets;
    VkDescriptorSet* pDescriptorSets = stackSets.data();

    if (sets.size() > kMaxSetsOnStack) {
        heapSets.resize(sets.size());
        pDescriptorSets = heapSets.data();
    }

    for (size_t i = 0; i < sets.size(); ++i) {
        pDescriptorSets[i] = device_->resolveDescriptorSet(sets[i]);
    }

    vkCmdBindDescriptorSets(cmdBuffer_, VK_PIPELINE_BIND_POINT_GRAPHICS, vkLayout, firstSet,
                            static_cast<uint32_t>(sets.size()), pDescriptorSets,
                            static_cast<uint32_t>(dynamicOffsets.size()),
                            dynamicOffsets.empty() ? nullptr : dynamicOffsets.data());
    ++bindDescriptorSetsCount_;
}

void VulkanCommandList::pushConstants(PipelineLayoutHandle layout, ShaderStageFlags stages,
                                      uint32_t offset, uint32_t size, const void* data) {
    if (!isRecording_ || device_ == nullptr || cmdBuffer_ == VK_NULL_HANDLE || data == nullptr ||
        size == 0) {
        return;
    }
    VkPipelineLayout vkLayout = device_->resolvePipelineLayout(layout);
    if (vkLayout != VK_NULL_HANDLE) {
        vkCmdPushConstants(cmdBuffer_, vkLayout, toVkShaderStageFlags(stages), offset, size, data);
        ++pushConstantCount_;
    }
}

void VulkanCommandList::bindVertexBuffer(uint32_t binding, BufferHandle buffer, size_t offset) {
    if (!isRecording_ || device_ == nullptr || cmdBuffer_ == VK_NULL_HANDLE) {
        return;
    }
    VkBuffer vkBuf = device_->resolveBuffer(buffer);
    if (vkBuf != VK_NULL_HANDLE) {
        VkDeviceSize offsets[] = {static_cast<VkDeviceSize>(offset)};
        vkCmdBindVertexBuffers(cmdBuffer_, binding, 1, &vkBuf, offsets);
    }
}

void VulkanCommandList::bindIndexBuffer(BufferHandle buffer, size_t offset, bool is32Bit) {
    if (!isRecording_ || device_ == nullptr || cmdBuffer_ == VK_NULL_HANDLE) {
        return;
    }
    VkBuffer vkBuf = device_->resolveBuffer(buffer);
    if (vkBuf != VK_NULL_HANDLE) {
        vkCmdBindIndexBuffer(cmdBuffer_, vkBuf, static_cast<VkDeviceSize>(offset),
                             is32Bit ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
    }
}

void VulkanCommandList::draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex,
                             uint32_t firstInstance) {
    if (!isRecording_ || device_ == nullptr || cmdBuffer_ == VK_NULL_HANDLE) {
        return;
    }
    if (boundPipeline_ == VK_NULL_HANDLE) {
        hasUnboundDraw_ = true;
        ENG_LOG_WARN("Vulkan", "draw skipped: no graphics pipeline bound");
        return;
    }
    if (isInsideRenderPass_) {
        const auto* pDesc = device_->getPipelineDesc(boundPipelineHandle_);
        if (pDesc != nullptr) {
            if (!pDesc->colorAttachmentFormats.empty() &&
                pDesc->colorAttachmentFormats[0] != activeColorFormat_) {
                hasFormatMismatch_ = true;
                ENG_LOG_WARN("Vulkan",
                             "draw skipped: pipeline color format does not match active render "
                             "target format");
                return;
            }
            if (pDesc->depthAttachmentFormat != TextureFormat::Undefined &&
                pDesc->depthAttachmentFormat != activeDepthFormat_) {
                hasFormatMismatch_ = true;
                ENG_LOG_WARN("Vulkan",
                             "draw skipped: pipeline depth format does not match active render "
                             "target depth format");
                return;
            }
        }
    }
    vkCmdDraw(cmdBuffer_, vertexCount, instanceCount, firstVertex, firstInstance);
}

void VulkanCommandList::drawIndexed(uint32_t indexCount, uint32_t instanceCount,
                                    uint32_t firstIndex, int32_t vertexOffset,
                                    uint32_t firstInstance) {
    if (!isRecording_ || device_ == nullptr || cmdBuffer_ == VK_NULL_HANDLE) {
        return;
    }
    if (boundPipeline_ == VK_NULL_HANDLE) {
        hasUnboundDraw_ = true;
        ENG_LOG_WARN("Vulkan", "drawIndexed skipped: no graphics pipeline bound");
        return;
    }
    if (isInsideRenderPass_) {
        const auto* pDesc = device_->getPipelineDesc(boundPipelineHandle_);
        if (pDesc != nullptr) {
            if (!pDesc->colorAttachmentFormats.empty() &&
                pDesc->colorAttachmentFormats[0] != activeColorFormat_) {
                hasFormatMismatch_ = true;
                ENG_LOG_WARN("Vulkan",
                             "drawIndexed skipped: pipeline color format does not match active "
                             "render target format");
                return;
            }
            if (pDesc->depthAttachmentFormat != TextureFormat::Undefined &&
                pDesc->depthAttachmentFormat != activeDepthFormat_) {
                hasFormatMismatch_ = true;
                ENG_LOG_WARN("Vulkan",
                             "drawIndexed skipped: pipeline depth format does not match active "
                             "render target depth format");
                return;
            }
        }
    }
    vkCmdDrawIndexed(cmdBuffer_, indexCount, instanceCount, firstIndex, vertexOffset,
                     firstInstance);
}

void VulkanCommandList::copyBuffer(BufferHandle src, BufferHandle dst, size_t srcOffset,
                                   size_t dstOffset, size_t size) {
    if (!isRecording_ || device_ == nullptr || cmdBuffer_ == VK_NULL_HANDLE || size == 0) {
        return;
    }
    VkBuffer srcBuf = device_->resolveBuffer(src);
    VkBuffer dstBuf = device_->resolveBuffer(dst);
    if (srcBuf != VK_NULL_HANDLE && dstBuf != VK_NULL_HANDLE) {
        VkBufferCopy copyRegion{
            .srcOffset = static_cast<VkDeviceSize>(srcOffset),
            .dstOffset = static_cast<VkDeviceSize>(dstOffset),
            .size = static_cast<VkDeviceSize>(size),
        };
        vkCmdCopyBuffer(cmdBuffer_, srcBuf, dstBuf, 1, &copyRegion);
    }
}

void VulkanCommandList::copyTexture(TextureHandle srcTexture, TextureHandle dstTexture) {
    if (!isRecording_ || device_ == nullptr || cmdBuffer_ == VK_NULL_HANDLE) {
        return;
    }
    if (!device_->isTextureValid(srcTexture) || !device_->isTextureValid(dstTexture)) {
        ENG_LOG_ERROR("Vulkan", "copyTexture failed: invalid source or destination texture handle");
        return;
    }

    const auto* srcDesc = device_->getTextureDesc(srcTexture);
    const auto* dstDesc = device_->getTextureDesc(dstTexture);
    if (srcDesc == nullptr || dstDesc == nullptr) {
        return;
    }

    VkImage srcImage = device_->resolveTextureImage(srcTexture);
    VkImage dstImage = device_->resolveTextureImage(dstTexture);
    if (srcImage == VK_NULL_HANDLE || dstImage == VK_NULL_HANDLE) {
        return;
    }

    const VkImageAspectFlags aspect =
        isDepthFormat(srcDesc->format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;

    VkImageLayout oldSrcLayout = device_->getTextureLayout(srcTexture);
    VkImageLayout oldDstLayout = device_->getTextureLayout(dstTexture);

    std::array<VkImageMemoryBarrier2, 2> barriers{{
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .pNext = nullptr,
            .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            .srcAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
            .dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT,
            .oldLayout = oldSrcLayout,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = srcImage,
            .subresourceRange =
                {
                    .aspectMask = aspect,
                    .baseMipLevel = 0,
                    .levelCount = 1,
                    .baseArrayLayer = 0,
                    .layerCount = 1,
                },
        },
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .pNext = nullptr,
            .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            .srcAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
            .dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
            .oldLayout = oldDstLayout,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = dstImage,
            .subresourceRange =
                {
                    .aspectMask = aspect,
                    .baseMipLevel = 0,
                    .levelCount = 1,
                    .baseArrayLayer = 0,
                    .layerCount = 1,
                },
        },
    }};

    VkDependencyInfo depInfo{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .pNext = nullptr,
        .dependencyFlags = 0,
        .memoryBarrierCount = 0,
        .pMemoryBarriers = nullptr,
        .bufferMemoryBarrierCount = 0,
        .pBufferMemoryBarriers = nullptr,
        .imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size()),
        .pImageMemoryBarriers = barriers.data(),
    };
    vkCmdPipelineBarrier2(cmdBuffer_, &depInfo);

    VkImageCopy copyRegion{
        .srcSubresource =
            {
                .aspectMask = aspect,
                .mipLevel = 0,
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
        .srcOffset = {0, 0, 0},
        .dstSubresource =
            {
                .aspectMask = aspect,
                .mipLevel = 0,
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
        .dstOffset = {0, 0, 0},
        .extent =
            {
                .width = std::min(srcDesc->width, dstDesc->width),
                .height = std::min(srcDesc->height, dstDesc->height),
                .depth = 1,
            },
    };
    vkCmdCopyImage(cmdBuffer_, srcImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dstImage,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copyRegion);

    const VkImageLayout readLayout = isDepthFormat(srcDesc->format)
                                         ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                         : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    std::array<VkImageMemoryBarrier2, 2> postBarriers{{
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .pNext = nullptr,
            .srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
            .srcAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                            VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT,
            .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            .newLayout = readLayout,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = srcImage,
            .subresourceRange =
                {
                    .aspectMask = aspect,
                    .baseMipLevel = 0,
                    .levelCount = 1,
                    .baseArrayLayer = 0,
                    .layerCount = 1,
                },
        },
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .pNext = nullptr,
            .srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
            .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                            VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT,
            .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT |
                             VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                             VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .newLayout = readLayout,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = dstImage,
            .subresourceRange =
                {
                    .aspectMask = aspect,
                    .baseMipLevel = 0,
                    .levelCount = 1,
                    .baseArrayLayer = 0,
                    .layerCount = 1,
                },
        },
    }};

    VkDependencyInfo postDepInfo{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .pNext = nullptr,
        .dependencyFlags = 0,
        .memoryBarrierCount = 0,
        .pMemoryBarriers = nullptr,
        .bufferMemoryBarrierCount = 0,
        .pBufferMemoryBarriers = nullptr,
        .imageMemoryBarrierCount = static_cast<uint32_t>(postBarriers.size()),
        .pImageMemoryBarriers = postBarriers.data(),
    };
    vkCmdPipelineBarrier2(cmdBuffer_, &postDepInfo);

    device_->setTextureLayout(srcTexture, readLayout);
    device_->setTextureLayout(dstTexture, readLayout);
}

void VulkanCommandList::copyTextureToBuffer(TextureHandle srcTexture, BufferHandle dstBuffer) {
    if (!isRecording_ || device_ == nullptr || cmdBuffer_ == VK_NULL_HANDLE) {
        return;
    }
    if (!device_->isTextureValid(srcTexture) || !device_->isBufferValid(dstBuffer)) {
        ENG_LOG_ERROR("Vulkan", "copyTextureToBuffer failed: invalid texture or buffer handle");
        return;
    }

    const auto* texDesc = device_->getTextureDesc(srcTexture);
    if (texDesc == nullptr) {
        return;
    }

    VkImage srcImage = device_->resolveTextureImage(srcTexture);
    VkBuffer dstBuf = device_->resolveBuffer(dstBuffer);
    if (srcImage == VK_NULL_HANDLE || dstBuf == VK_NULL_HANDLE) {
        return;
    }

    // Transition image to TRANSFER_SRC_OPTIMAL
    VkImageLayout oldLayout = device_->getTextureLayout(srcTexture);
    VkImageMemoryBarrier2 barrierToSrc{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .pNext = nullptr,
        .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .srcAccessMask =
            (oldLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
                ? VK_ACCESS_2_SHADER_READ_BIT
                : (VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT),
        .dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
        .dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT,
        .oldLayout = oldLayout,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = srcImage,
        .subresourceRange =
            {
                .aspectMask = static_cast<VkImageAspectFlags>(isDepthFormat(texDesc->format)
                                                                  ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                                  : VK_IMAGE_ASPECT_COLOR_BIT),
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
    };

    VkDependencyInfo depInfoToSrc{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .pNext = nullptr,
        .dependencyFlags = 0,
        .memoryBarrierCount = 0,
        .pMemoryBarriers = nullptr,
        .bufferMemoryBarrierCount = 0,
        .pBufferMemoryBarriers = nullptr,
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &barrierToSrc,
    };
    vkCmdPipelineBarrier2(cmdBuffer_, &depInfoToSrc);

    VkBufferImageCopy region{
        .bufferOffset = 0,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource =
            {
                .aspectMask = static_cast<VkImageAspectFlags>(isDepthFormat(texDesc->format)
                                                                  ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                                  : VK_IMAGE_ASPECT_COLOR_BIT),
                .mipLevel = 0,
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
        .imageOffset = {0, 0, 0},
        .imageExtent = {texDesc->width, texDesc->height, 1},
    };
    vkCmdCopyImageToBuffer(cmdBuffer_, srcImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dstBuf, 1,
                           &region);

    // Transition back to oldLayout (or SHADER_READ_ONLY_OPTIMAL)
    VkImageLayout returnLayout = (oldLayout == VK_IMAGE_LAYOUT_UNDEFINED)
                                     ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                     : oldLayout;
    VkImageMemoryBarrier2 barrierBack{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .pNext = nullptr,
        .srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
        .srcAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .newLayout = returnLayout,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = srcImage,
        .subresourceRange = barrierToSrc.subresourceRange,
    };

    // Buffer memory barrier to ensure transfer writes are visible to subsequent host readback
    VkBufferMemoryBarrier2 bufBarrier{
        .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
        .pNext = nullptr,
        .srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
        .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT | VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT | VK_ACCESS_2_MEMORY_READ_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = dstBuf,
        .offset = 0,
        .size = VK_WHOLE_SIZE,
    };

    VkDependencyInfo depInfoBack{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .pNext = nullptr,
        .dependencyFlags = 0,
        .memoryBarrierCount = 0,
        .pMemoryBarriers = nullptr,
        .bufferMemoryBarrierCount = 1,
        .pBufferMemoryBarriers = &bufBarrier,
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &barrierBack,
    };
    vkCmdPipelineBarrier2(cmdBuffer_, &depInfoBack);
    device_->setTextureLayout(srcTexture, returnLayout);
}

void VulkanCommandList::copyBufferToTexture(BufferHandle srcBuffer, TextureHandle dstTexture,
                                            size_t bufferOffset, uint32_t mipLevel,
                                            uint32_t arrayLayer) {
    if (!isRecording_ || device_ == nullptr || cmdBuffer_ == VK_NULL_HANDLE) {
        return;
    }
    if (!device_->isBufferValid(srcBuffer) || !device_->isTextureValid(dstTexture)) {
        ENG_LOG_ERROR("Vulkan", "copyBufferToTexture failed: invalid buffer or texture handle");
        return;
    }

    const auto* texDesc = device_->getTextureDesc(dstTexture);
    if (texDesc == nullptr) {
        return;
    }

    VkBuffer srcBuf = device_->resolveBuffer(srcBuffer);
    VkImage dstImg = device_->resolveTextureImage(dstTexture);
    if (srcBuf == VK_NULL_HANDLE || dstImg == VK_NULL_HANDLE) {
        return;
    }

    uint32_t mipWidth = std::max(1U, texDesc->width >> mipLevel);
    uint32_t mipHeight = std::max(1U, texDesc->height >> mipLevel);
    uint32_t mipDepth =
        (texDesc->type == TextureType::Texture3D) ? std::max(1U, texDesc->depth >> mipLevel) : 1U;

    VkImageAspectFlags aspectMask =
        isDepthFormat(texDesc->format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;

    VkBufferImageCopy region{
        .bufferOffset = static_cast<VkDeviceSize>(bufferOffset),
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource =
            {
                .aspectMask = aspectMask,
                .mipLevel = mipLevel,
                .baseArrayLayer = arrayLayer,
                .layerCount = 1,
            },
        .imageOffset = {0, 0, 0},
        .imageExtent = {mipWidth, mipHeight, mipDepth},
    };

    vkCmdCopyBufferToImage(cmdBuffer_, srcBuf, dstImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                           &region);
}

void VulkanCommandList::transitionTextureLayout(TextureHandle texture, TextureLayout oldLayout,
                                                TextureLayout newLayout, uint32_t baseMipLevel,
                                                uint32_t mipLevelCount, uint32_t baseArrayLayer,
                                                uint32_t arrayLayerCount) {
    if (!isRecording_ || device_ == nullptr || cmdBuffer_ == VK_NULL_HANDLE) {
        return;
    }
    if (!device_->isTextureValid(texture)) {
        ENG_LOG_ERROR("Vulkan", "transitionTextureLayout failed: invalid texture handle");
        return;
    }

    const auto* texDesc = device_->getTextureDesc(texture);
    if (texDesc == nullptr) {
        return;
    }

    VkImage image = device_->resolveTextureImage(texture);
    if (image == VK_NULL_HANDLE) {
        return;
    }

    VkImageLayout vkOldLayout = toVkImageLayout(oldLayout);
    VkImageLayout vkNewLayout = toVkImageLayout(newLayout);

    if (vkOldLayout == VK_IMAGE_LAYOUT_UNDEFINED && oldLayout != TextureLayout::Undefined) {
        VkImageLayout tracked = device_->getTextureLayout(texture);
        if (tracked != VK_IMAGE_LAYOUT_UNDEFINED) {
            vkOldLayout = tracked;
        }
    }

    auto srcInfo = getLayoutAccessInfo(vkOldLayout, false);
    auto dstInfo = getLayoutAccessInfo(vkNewLayout, true);

    VkImageAspectFlags aspectMask =
        isDepthFormat(texDesc->format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;

    uint32_t actualMipCount =
        (mipLevelCount == 0)
            ? (texDesc->mipLevels > baseMipLevel ? texDesc->mipLevels - baseMipLevel : 1U)
            : mipLevelCount;
    uint32_t actualLayerCount =
        (arrayLayerCount == 0)
            ? (texDesc->arrayLayers > baseArrayLayer ? texDesc->arrayLayers - baseArrayLayer : 1U)
            : arrayLayerCount;

    VkImageMemoryBarrier2 barrier{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .pNext = nullptr,
        .srcStageMask = srcInfo.stageMask,
        .srcAccessMask = srcInfo.accessMask,
        .dstStageMask = dstInfo.stageMask,
        .dstAccessMask = dstInfo.accessMask,
        .oldLayout = vkOldLayout,
        .newLayout = vkNewLayout,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange =
            {
                .aspectMask = aspectMask,
                .baseMipLevel = baseMipLevel,
                .levelCount = actualMipCount,
                .baseArrayLayer = baseArrayLayer,
                .layerCount = actualLayerCount,
            },
    };

    VkDependencyInfo depInfo{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .pNext = nullptr,
        .dependencyFlags = 0,
        .memoryBarrierCount = 0,
        .pMemoryBarriers = nullptr,
        .bufferMemoryBarrierCount = 0,
        .pBufferMemoryBarriers = nullptr,
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &barrier,
    };

    vkCmdPipelineBarrier2(cmdBuffer_, &depInfo);
    device_->setTextureLayout(texture, vkNewLayout);
}

void VulkanCommandList::updateTexture(TextureHandle dst, const void* data, size_t size,
                                      uint32_t mipLevel, uint32_t arrayLayer) {
    if (!isRecording_ || device_ == nullptr || cmdBuffer_ == VK_NULL_HANDLE || data == nullptr ||
        size == 0) {
        return;
    }
    if (!device_->isTextureValid(dst)) {
        ENG_LOG_ERROR("Vulkan", "updateTexture failed: invalid texture handle");
        return;
    }

    const auto* texDesc = device_->getTextureDesc(dst);
    if (texDesc == nullptr) {
        return;
    }

    VkBufferCreateInfo bufferInfo{
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .size = static_cast<VkDeviceSize>(size),
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = 0,
        .pQueueFamilyIndices = nullptr,
    };

    VkBuffer stagingBuffer = VK_NULL_HANDLE;
    VkResult res =
        vkCreateBuffer(device_->getLogicalDevice(), &bufferInfo, nullptr, &stagingBuffer);
    if (res != VK_SUCCESS) {
        ENG_LOG_ERROR("Vulkan", "updateTexture failed: vkCreateBuffer staging failed");
        return;
    }

    auto memRes = device_->getMemoryManager().allocateBufferMemory(
        device_->getLogicalDevice(), stagingBuffer, MemoryUsage::CpuToGpu);
    if (!memRes.hasValue()) {
        vkDestroyBuffer(device_->getLogicalDevice(), stagingBuffer, nullptr);
        ENG_LOG_ERROR("Vulkan", "updateTexture failed: staging memory allocation failed");
        return;
    }

    void* mappedData = nullptr;
    res = vkMapMemory(device_->getLogicalDevice(), memRes.value(), 0, size, 0, &mappedData);
    if (res == VK_SUCCESS && mappedData != nullptr) {
        std::memcpy(mappedData, data, size);
        vkUnmapMemory(device_->getLogicalDevice(), memRes.value());
    }

    // 1. Transition destination to TRANSFER_DST_OPTIMAL
    transitionTextureLayout(dst, TextureLayout::Undefined, TextureLayout::TransferDst, mipLevel, 1,
                            arrayLayer, 1);

    // 2. Copy staging buffer to texture
    copyBufferToTexture(BufferHandle{}, dst, 0, mipLevel, arrayLayer);
    // Note: copyBufferToTexture expects a valid BufferHandle, but stagingBuffer is raw VkBuffer.
    // So record vkCmdCopyBufferToImage directly using stagingBuffer:
    uint32_t mipWidth = std::max(1U, texDesc->width >> mipLevel);
    uint32_t mipHeight = std::max(1U, texDesc->height >> mipLevel);
    uint32_t mipDepth =
        (texDesc->type == TextureType::Texture3D) ? std::max(1U, texDesc->depth >> mipLevel) : 1U;
    VkImage dstImg = device_->resolveTextureImage(dst);
    VkImageAspectFlags aspectMask =
        isDepthFormat(texDesc->format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;

    VkBufferImageCopy region{
        .bufferOffset = 0,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource =
            {
                .aspectMask = aspectMask,
                .mipLevel = mipLevel,
                .baseArrayLayer = arrayLayer,
                .layerCount = 1,
            },
        .imageOffset = {0, 0, 0},
        .imageExtent = {mipWidth, mipHeight, mipDepth},
    };

    vkCmdCopyBufferToImage(cmdBuffer_, stagingBuffer, dstImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           1, &region);

    // 3. Transition to SHADER_READ_ONLY_OPTIMAL
    transitionTextureLayout(dst, TextureLayout::TransferDst, TextureLayout::ShaderReadOnly,
                            mipLevel, 1, arrayLayer, 1);

    stagingBuffers_.push_back(StagingBuffer{.buffer = stagingBuffer, .memory = memRes.value()});
}

void VulkanCommandList::generateMipmaps(TextureHandle texture) {
    if (!isRecording_ || device_ == nullptr || cmdBuffer_ == VK_NULL_HANDLE) {
        return;
    }
    if (!device_->isTextureValid(texture)) {
        ENG_LOG_ERROR("Vulkan", "generateMipmaps failed: invalid texture handle");
        return;
    }

    const auto* texDesc = device_->getTextureDesc(texture);
    if (texDesc == nullptr || texDesc->mipLevels <= 1) {
        return;
    }

    VkImage image = device_->resolveTextureImage(texture);
    if (image == VK_NULL_HANDLE) {
        return;
    }

    VkFormat vkFormat = toVkFormat(texDesc->format);
    VkFormatProperties formatProps{};
    vkGetPhysicalDeviceFormatProperties(device_->getPhysicalDevice()->handle(), vkFormat,
                                        &formatProps);

    const bool supportsBlitSrc =
        (formatProps.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) != 0;
    const bool supportsBlitDst =
        (formatProps.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) != 0;
    const bool supportsLinearFilter = (formatProps.optimalTilingFeatures &
                                       VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;

    if (!supportsBlitSrc || !supportsBlitDst || !supportsLinearFilter) {
        ENG_LOG_WARN(
            "Vulkan",
            "Format does not support GPU linear blitting for mipmaps; transitioning safely");
        transitionTextureLayout(texture, TextureLayout::Undefined, TextureLayout::ShaderReadOnly, 0,
                                texDesc->mipLevels, 0, texDesc->arrayLayers);
        return;
    }

    int32_t mipWidth = static_cast<int32_t>(texDesc->width);
    int32_t mipHeight = static_cast<int32_t>(texDesc->height);

    for (uint32_t i = 1; i < texDesc->mipLevels; ++i) {
        // Transition mip level i - 1 to TRANSFER_SRC_OPTIMAL
        VkImageMemoryBarrier2 barrierToSrc{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .pNext = nullptr,
            .srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
            .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
            .dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image,
            .subresourceRange =
                {
                    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                    .baseMipLevel = i - 1,
                    .levelCount = 1,
                    .baseArrayLayer = 0,
                    .layerCount = texDesc->arrayLayers,
                },
        };
        VkDependencyInfo depToSrc{
            .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .pNext = nullptr,
            .dependencyFlags = 0,
            .memoryBarrierCount = 0,
            .pMemoryBarriers = nullptr,
            .bufferMemoryBarrierCount = 0,
            .pBufferMemoryBarriers = nullptr,
            .imageMemoryBarrierCount = 1,
            .pImageMemoryBarriers = &barrierToSrc,
        };
        vkCmdPipelineBarrier2(cmdBuffer_, &depToSrc);

        int32_t nextWidth = (mipWidth > 1) ? (mipWidth / 2) : 1;
        int32_t nextHeight = (mipHeight > 1) ? (mipHeight / 2) : 1;

        VkImageBlit blitRegion{
            .srcSubresource =
                {
                    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                    .mipLevel = i - 1,
                    .baseArrayLayer = 0,
                    .layerCount = texDesc->arrayLayers,
                },
            .srcOffsets = {{0, 0, 0}, {mipWidth, mipHeight, 1}},
            .dstSubresource =
                {
                    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                    .mipLevel = i,
                    .baseArrayLayer = 0,
                    .layerCount = texDesc->arrayLayers,
                },
            .dstOffsets = {{0, 0, 0}, {nextWidth, nextHeight, 1}},
        };

        vkCmdBlitImage(cmdBuffer_, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blitRegion, VK_FILTER_LINEAR);

        // Transition mip level i - 1 to SHADER_READ_ONLY_OPTIMAL
        VkImageMemoryBarrier2 barrierToShader{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .pNext = nullptr,
            .srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
            .srcAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT,
            .dstStageMask =
                VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
            .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image,
            .subresourceRange = barrierToSrc.subresourceRange,
        };
        VkDependencyInfo depToShader{
            .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .pNext = nullptr,
            .dependencyFlags = 0,
            .memoryBarrierCount = 0,
            .pMemoryBarriers = nullptr,
            .bufferMemoryBarrierCount = 0,
            .pBufferMemoryBarriers = nullptr,
            .imageMemoryBarrierCount = 1,
            .pImageMemoryBarriers = &barrierToShader,
        };
        vkCmdPipelineBarrier2(cmdBuffer_, &depToShader);

        mipWidth = nextWidth;
        mipHeight = nextHeight;
    }

    // Transition the last mip level to SHADER_READ_ONLY_OPTIMAL
    VkImageMemoryBarrier2 lastBarrier{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .pNext = nullptr,
        .srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
        .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .dstStageMask =
            VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange =
            {
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .baseMipLevel = texDesc->mipLevels - 1,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = texDesc->arrayLayers,
            },
    };
    VkDependencyInfo lastDep{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .pNext = nullptr,
        .dependencyFlags = 0,
        .memoryBarrierCount = 0,
        .pMemoryBarriers = nullptr,
        .bufferMemoryBarrierCount = 0,
        .pBufferMemoryBarriers = nullptr,
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &lastBarrier,
    };
    vkCmdPipelineBarrier2(cmdBuffer_, &lastDep);

    device_->setTextureLayout(texture, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

void VulkanCommandList::updateBuffer(BufferHandle dst, size_t dstOffset, const void* data,
                                     size_t size) {
    if (!isRecording_ || device_ == nullptr || cmdBuffer_ == VK_NULL_HANDLE || data == nullptr ||
        size == 0) {
        return;
    }

    VkBuffer dstBuf = device_->resolveBuffer(dst);
    if (dstBuf == VK_NULL_HANDLE) {
        return;
    }

    // Allocate temporary host-visible staging buffer
    VkBufferCreateInfo stagingInfo{
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .size = size,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = 0,
        .pQueueFamilyIndices = nullptr,
    };

    VkBuffer stagingBuffer = VK_NULL_HANDLE;
    VkResult res =
        vkCreateBuffer(device_->getLogicalDevice(), &stagingInfo, nullptr, &stagingBuffer);
    if (res != VK_SUCCESS) {
        return;
    }

    void* mapped = nullptr;
    auto memRes = device_->getMemoryManager().allocateBufferMemory(
        device_->getLogicalDevice(), stagingBuffer, MemoryUsage::CpuToGpu, &mapped);
    if (!memRes.hasValue() || mapped == nullptr) {
        vkDestroyBuffer(device_->getLogicalDevice(), stagingBuffer, nullptr);
        return;
    }

    std::memcpy(mapped, data, size);
    vkUnmapMemory(device_->getLogicalDevice(), memRes.value());

    VkBufferCopy copyRegion{
        .srcOffset = 0,
        .dstOffset = static_cast<VkDeviceSize>(dstOffset),
        .size = static_cast<VkDeviceSize>(size),
    };
    vkCmdCopyBuffer(cmdBuffer_, stagingBuffer, dstBuf, 1, &copyRegion);

    stagingBuffers_.push_back(StagingBuffer{.buffer = stagingBuffer, .memory = memRes.value()});
}

void VulkanCommandList::cleanupStagingResources() noexcept {
    if (device_ == nullptr || device_->getLogicalDevice() == VK_NULL_HANDLE) {
        stagingBuffers_.clear();
        return;
    }
    for (auto& staging : stagingBuffers_) {
        if (staging.buffer != VK_NULL_HANDLE) {
            vkDestroyBuffer(device_->getLogicalDevice(), staging.buffer, nullptr);
        }
        if (staging.memory != VK_NULL_HANDLE) {
            VulkanMemoryManager::freeMemory(device_->getLogicalDevice(), staging.memory);
        }
    }
    stagingBuffers_.clear();
}

void VulkanCommandList::writeTimestamp(uint32_t queryIndex, GpuTimestampStage stage) {
    if (device_ == nullptr || device_->getQueryPool() == VK_NULL_HANDLE) {
        return;
    }
    VkPipelineStageFlagBits vkStage = (stage == GpuTimestampStage::TopOfPipe)
                                          ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT
                                          : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
    vkCmdWriteTimestamp(cmdBuffer_, vkStage, device_->getQueryPool(), queryIndex);
}

void VulkanCommandList::resetQueryPool(uint32_t firstQuery, uint32_t queryCount) {
    if (device_ == nullptr || device_->getQueryPool() == VK_NULL_HANDLE || queryCount == 0) {
        return;
    }
    vkCmdResetQueryPool(cmdBuffer_, device_->getQueryPool(), firstQuery, queryCount);
}

NativeCommandListHandles VulkanCommandList::getNativeCommandListHandles() const noexcept {
    return NativeCommandListHandles{
        .commandBuffer = cmdBuffer_,
    };
}

} // namespace eng::rhi::vk
