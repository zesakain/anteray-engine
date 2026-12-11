/// @file audio_editor_service.cpp
/// @brief Implementation of Editor audio asset inspection, preview lifecycle, and diagnostics.

#include "editor/audio_editor_service.h"

#include "audio/audio_decoder.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <system_error>

namespace eng::editor {
namespace {

[[nodiscard]] std::string toLowerAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

[[nodiscard]] bool isKnownAudioExtension(std::string_view extLower) noexcept {
    return extLower == ".wav" || extLower == ".ogg" || extLower == ".mp3" || extLower == ".flac";
}

} // namespace

AudioEditorService::~AudioEditorService() noexcept {
    shutdown();
}

void AudioEditorService::bindAudioSystem(audio::AudioSystem* audioSystem) noexcept {
    if (audioSystem_ != audioSystem) {
        stopPreview();
        audioSystem_ = audioSystem;
    }
}

void AudioEditorService::update() noexcept {
    if (audioSystem_ == nullptr || !audioSystem_->isInitialized() || !previewVoice_.isValid()) {
        return;
    }
    const auto vs = audioSystem_->getVoiceState(previewVoice_);
    if (vs == audio::VoiceState::Idle || vs == audio::VoiceState::Retired) {
        previewVoice_ = {};
        previewState_ = audio::PlaybackState::Stopped;
    }
}

void AudioEditorService::shutdown() noexcept {
    stopPreview();
    audioSystem_ = nullptr;
}

AudioAssetInspection
AudioEditorService::inspectAudioAsset(const std::filesystem::path& filePath,
                                      const std::filesystem::path& projectRoot) {
    AudioAssetInspection info{};
    info.filePath = filePath.generic_string();
    info.extension = toLowerAscii(filePath.extension().string());

    if (!projectRoot.empty()) {
        std::error_code relEc;
        const auto rel = std::filesystem::relative(filePath, projectRoot, relEc);
        info.relativePath = relEc ? info.filePath : rel.generic_string();
    } else {
        info.relativePath = info.filePath;
    }

    std::error_code existsEc;
    if (!std::filesystem::exists(filePath, existsEc) ||
        std::filesystem::is_directory(filePath, existsEc)) {
        info.statusText = "File not found";
        return info;
    }

    if (info.extension != ".wav") {
        info.supportedFormat = false;
        info.valid = false;
        info.statusText = "Unsupported codec (WAV only)";
        return info;
    }

    info.supportedFormat = true;
    auto decRes = audio::createDecoderForFile(info.filePath);
    if (!decRes.hasValue()) {
        info.valid = false;
        info.statusText = std::string("Invalid WAV: ") + std::string(decRes.error().message);
        return info;
    }

    const auto meta = decRes.value()->getMetadata();
    decRes.value()->close();
    info.valid = true;
    info.sampleRateHz = meta.sampleRateHz;
    info.channels = meta.channels;
    info.frameCount = meta.frameCount;
    info.durationSeconds = meta.durationSeconds;
    info.sampleFormat = meta.sourceFormat;
    info.statusText = "Ready";
    return info;
}

std::vector<AudioAssetInspection>
AudioEditorService::discoverAudioAssets(const std::filesystem::path& rootDir) {
    std::vector<AudioAssetInspection> results;
    std::error_code ec;
    if (rootDir.empty() || !std::filesystem::exists(rootDir, ec) ||
        !std::filesystem::is_directory(rootDir, ec)) {
        return results;
    }

    for (std::filesystem::recursive_directory_iterator it(
             rootDir, std::filesystem::directory_options::skip_permission_denied, ec);
         it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        if (ec || !it->is_regular_file(ec)) {
            continue;
        }
        const std::string ext = toLowerAscii(it->path().extension().string());
        if (!isKnownAudioExtension(ext)) {
            continue;
        }
        results.push_back(inspectAudioAsset(it->path(), rootDir));
    }

    std::sort(results.begin(), results.end(),
              [](const AudioAssetInspection& a, const AudioAssetInspection& b) {
                  return a.relativePath < b.relativePath;
              });
    return results;
}

Result<void> AudioEditorService::playPreview(std::string_view filePath) {
    if (audioSystem_ == nullptr || !audioSystem_->isInitialized()) {
        return Error{.code = ErrorCode::InvalidState, .message = "AudioSystem is not initialized"};
    }
    if (filePath.empty()) {
        return Error{.code = ErrorCode::InvalidArgument, .message = "Preview path is empty"};
    }

    stopPreview();

    auto clipRes = audioSystem_->loadClipFromFile(filePath);
    if (!clipRes.hasValue()) {
        return clipRes.error();
    }

    auto playRes = audioSystem_->playClip(clipRes.value(), previewVolume_, 1.0F, false);
    if (!playRes.hasValue()) {
        return playRes.error();
    }

    previewVoice_ = playRes.value();
    previewState_ = audio::PlaybackState::Playing;
    previewPath_.assign(filePath);
    return Result<void>::success();
}

Result<void> AudioEditorService::pausePreview() {
    if (audioSystem_ == nullptr || !audioSystem_->isInitialized() || !previewVoice_.isValid()) {
        return Error{.code = ErrorCode::InvalidState, .message = "No active preview voice"};
    }
    auto res = audioSystem_->pauseVoice(previewVoice_);
    if (res.hasValue()) {
        previewState_ = audio::PlaybackState::Paused;
    }
    return res;
}

Result<void> AudioEditorService::resumePreview() {
    if (audioSystem_ == nullptr || !audioSystem_->isInitialized() || !previewVoice_.isValid()) {
        return Error{.code = ErrorCode::InvalidState, .message = "No active preview voice"};
    }
    auto res = audioSystem_->resumeVoice(previewVoice_);
    if (res.hasValue()) {
        previewState_ = audio::PlaybackState::Playing;
    }
    return res;
}

void AudioEditorService::stopPreview() noexcept {
    if (audioSystem_ != nullptr && audioSystem_->isInitialized() && previewVoice_.isValid()) {
        (void)audioSystem_->stopVoice(previewVoice_);
    }
    previewVoice_ = {};
    previewState_ = audio::PlaybackState::Stopped;
}

void AudioEditorService::setPreviewVolume(float volume) noexcept {
    previewVolume_ = std::clamp(volume, 0.0F, 2.0F);
    if (audioSystem_ != nullptr && audioSystem_->isInitialized() && previewVoice_.isValid()) {
        (void)audioSystem_->setVoiceVolume(previewVoice_, previewVolume_);
    }
}

AudioDiagnosticsSnapshot AudioEditorService::collectDiagnostics() const {
    AudioDiagnosticsSnapshot snap{};
    if (audioSystem_ == nullptr) {
        return snap;
    }
    snap.state = audioSystem_->getState();
    snap.initialized = audioSystem_->isInitialized();
    if (!snap.initialized) {
        return snap;
    }

    snap.backendName = std::string(audioSystem_->getActiveBackendName());
    snap.capabilities = audioSystem_->getCapabilities();
    snap.activeVoiceCount = audioSystem_->getActiveVoiceCount();
    snap.callbackCount = audioSystem_->getCallbackCount();
    snap.droppedCommandCount = audioSystem_->getDroppedCommandCount();
    snap.droppedEventCount = audioSystem_->getDroppedEventCount();
    snap.cacheStats = audioSystem_->getCacheStats();

    std::array<audio::AudioDeviceInfo, 16> devs{};
    const uint32_t devCount = audioSystem_->enumerateOutputDevices(devs);
    snap.outputDevices.assign(devs.begin(), devs.begin() + devCount);

    std::array<audio::AudioVoiceDebugInfo, 128> voices{};
    const uint32_t voiceCount = audioSystem_->enumerateActiveVoices(voices);
    snap.activeVoices.assign(voices.begin(), voices.begin() + voiceCount);
    return snap;
}

} // namespace eng::editor
