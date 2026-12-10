/// @file audio_test.cpp
/// @brief Hardware-independent unit tests for ANTERAY Audio Architecture Foundation (13A).

#include "audio/audio_backend.h"
#include "audio/audio_system.h"
#include "audio/audio_types.h"
#include "framework/conductor.h"
#include "framework/mode.h"
#include "world/world.h"

#include <array>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <type_traits>

// Compile-time ownership & lifecycle invariants for AudioSystem.
static_assert(!std::is_copy_constructible_v<eng::audio::AudioSystem>,
              "AudioSystem must not be copy constructible");
static_assert(!std::is_copy_assignable_v<eng::audio::AudioSystem>,
              "AudioSystem must not be copy assignable");
static_assert(!std::is_move_constructible_v<eng::audio::AudioSystem>,
              "AudioSystem must not be move constructible");
static_assert(!std::is_move_assignable_v<eng::audio::AudioSystem>,
              "AudioSystem must not be move assignable");

#define TEST_CHECK(cond)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::cerr << "TEST_CHECK failed at " << __FILE__ << ":" << __LINE__ << ": " #cond      \
                      << '\n';                                                                     \
            std::exit(1);                                                                          \
        }                                                                                          \
    } while (false)

namespace {

class FailingMockBackend final : public eng::audio::AudioBackend {
public:
    explicit FailingMockBackend(bool failSuspend = false) noexcept : failSuspend_(failSuspend) {}

    [[nodiscard]] eng::Result<void> initialize(const eng::audio::AudioConfig&) override {
        if (!failSuspend_) {
            return eng::Error{.code = eng::ErrorCode::DeviceCreationFailed,
                              .message = "Simulated audio device creation failure"};
        }
        initialized_ = true;
        return eng::Result<void>::success();
    }

    void shutdown() noexcept override {
        shutdownCalled_ = true;
        initialized_ = false;
    }

    [[nodiscard]] bool isInitialized() const noexcept override { return initialized_; }

    [[nodiscard]] const eng::audio::AudioCapabilities& getCapabilities() const noexcept override {
        return caps_;
    }

    [[nodiscard]] std::string_view getBackendName() const noexcept override {
        return "FailingMock";
    }

    [[nodiscard]] uint32_t
    enumerateOutputDevices(std::span<eng::audio::AudioDeviceInfo>) const noexcept override {
        return 0;
    }

    void setRenderCallback(eng::audio::AudioRenderCallback, void*) noexcept override {}

    [[nodiscard]] eng::Result<void> suspend() noexcept override {
        return eng::Error{.code = eng::ErrorCode::NotSupported,
                          .message = "Simulated suspend failure"};
    }

    [[nodiscard]] eng::Result<void> resume() noexcept override {
        return eng::Result<void>::success();
    }

    bool shutdownCalled_{false};

private:
    eng::audio::AudioCapabilities caps_{.backendName = "FailingMock", .isHeadless = true};
    bool failSuspend_{false};
    bool initialized_{false};
};

class StubTestMode final : public eng::framework::Mode {
public:
    explicit StubTestMode(std::string_view name) noexcept : name_(name) {}

    [[nodiscard]] eng::Result<void> enter(eng::world::World&) override {
        return eng::Result<void>::success();
    }
    void update(eng::world::World&, eng::Duration) override {}
    [[nodiscard]] eng::Result<void> exit(eng::world::World&) override {
        return eng::Result<void>::success();
    }
    [[nodiscard]] eng::Result<eng::framework::PreparationStatus>
    prepare(const eng::world::ReadOnlyWorld&, eng::framework::StateContext&,
            const eng::Budget&) override {
        return eng::framework::PreparationStatus::Ready;
    }
    [[nodiscard]] eng::Result<void> commit(eng::world::World&) override {
        return eng::Result<void>::success();
    }
    void cancelPrepare() override {}
    [[nodiscard]] std::string_view getName() const noexcept override { return name_; }
    [[nodiscard]] eng::framework::ModeState getModeState() const noexcept override {
        return eng::framework::ModeState::Active;
    }

private:
    std::string_view name_;
};

void testConstructionAndUninitializedState() {
    eng::audio::AudioSystem audio;
    TEST_CHECK(audio.getState() == eng::audio::AudioState::Uninitialized);
    TEST_CHECK(!audio.isInitialized());
    TEST_CHECK(audio.getActiveBackendName() == "None");
    TEST_CHECK(!audio.getCapabilities().hasPhysicalOutput);
    TEST_CHECK(audio.getCapabilities().isHeadless);

    std::array<eng::audio::AudioDeviceInfo, 4> devices{};
    TEST_CHECK(audio.enumerateOutputDevices(devices) == 0U);

    // Idempotent shutdown when uninitialized
    audio.shutdown();
    TEST_CHECK(audio.getState() == eng::audio::AudioState::Uninitialized);

    std::cout << "[PASS] testConstructionAndUninitializedState\n";
}

void testConfigValidation() {
    eng::audio::AudioConfig valid{};
    TEST_CHECK(eng::audio::validateAudioConfig(valid).hasValue());

    {
        auto badRateLow = valid;
        badRateLow.sampleRateHz = 4000U;
        auto res = eng::audio::validateAudioConfig(badRateLow);
        TEST_CHECK(!res.hasValue());
        TEST_CHECK(res.error().code == eng::ErrorCode::InvalidArgument);
    }
    {
        auto badRateHigh = valid;
        badRateHigh.sampleRateHz = 384000U;
        auto res = eng::audio::validateAudioConfig(badRateHigh);
        TEST_CHECK(!res.hasValue());
        TEST_CHECK(res.error().code == eng::ErrorCode::InvalidArgument);
    }
    {
        auto badChannels = valid;
        badChannels.channels = 0U;
        auto res = eng::audio::validateAudioConfig(badChannels);
        TEST_CHECK(!res.hasValue());
        TEST_CHECK(res.error().code == eng::ErrorCode::InvalidArgument);
    }
    {
        auto badBuffer = valid;
        badBuffer.bufferFrames = 16U;
        auto res = eng::audio::validateAudioConfig(badBuffer);
        TEST_CHECK(!res.hasValue());
        TEST_CHECK(res.error().code == eng::ErrorCode::InvalidArgument);
    }
    {
        auto badVoices = valid;
        badVoices.maxVoices = 0U;
        auto res = eng::audio::validateAudioConfig(badVoices);
        TEST_CHECK(!res.hasValue());
        TEST_CHECK(res.error().code == eng::ErrorCode::InvalidArgument);
    }

    // AudioSystem::initialize must reject invalid config and record Failed state
    eng::audio::AudioSystem audio;
    auto badCfg = valid;
    badCfg.channels = 16U;
    auto initRes = audio.initialize(badCfg);
    TEST_CHECK(!initRes.hasValue());
    TEST_CHECK(initRes.error().code == eng::ErrorCode::InvalidArgument);
    TEST_CHECK(audio.getState() == eng::audio::AudioState::Failed);
    TEST_CHECK(!audio.isInitialized());

    std::cout << "[PASS] testConfigValidation\n";
}

void testNullBackendLifecycleAndCapabilities() {
    eng::audio::AudioSystem audio;
    eng::audio::AudioConfig cfg{};
    cfg.backendType = eng::audio::AudioBackendType::Null;
    cfg.sampleRateHz = 44100U;
    cfg.channels = 2U;
    cfg.bufferFrames = 256U;
    cfg.maxVoices = 32U;

    auto initRes = audio.initialize(cfg);
    TEST_CHECK(initRes.hasValue());
    TEST_CHECK(audio.isInitialized());
    TEST_CHECK(audio.getState() == eng::audio::AudioState::Initialized);
    TEST_CHECK(audio.getActiveBackendName() == "NullAudio");

    const auto& caps = audio.getCapabilities();
    TEST_CHECK(caps.backendName == "NullAudio");
    TEST_CHECK(caps.isHeadless);
    TEST_CHECK(!caps.hasPhysicalOutput);
    TEST_CHECK(!caps.supportsDeviceEnumeration);
    TEST_CHECK(!caps.supportsSpatialAudio);
    TEST_CHECK(!caps.supportsStreaming);
    TEST_CHECK(caps.nativeSampleRateHz == 44100U);
    TEST_CHECK(caps.nativeChannels == 2U);
    TEST_CHECK(caps.maxConcurrentVoices == 32U);

    // Null backend must accurately report 0 physical output devices
    std::array<eng::audio::AudioDeviceInfo, 8> devices{};
    TEST_CHECK(audio.enumerateOutputDevices(devices) == 0U);

    // Double initialize must fail cleanly without corrupting active state
    auto secondInit = audio.initialize(cfg);
    TEST_CHECK(!secondInit.hasValue());
    TEST_CHECK(secondInit.error().code == eng::ErrorCode::InvalidState);
    TEST_CHECK(audio.isInitialized());

    // Suspend / Resume lifecycle (including idempotency)
    TEST_CHECK(audio.suspend().hasValue());
    TEST_CHECK(audio.getState() == eng::audio::AudioState::Suspended);
    TEST_CHECK(audio.isInitialized());
    TEST_CHECK(audio.suspend().hasValue()); // idempotent suspend
    TEST_CHECK(audio.getState() == eng::audio::AudioState::Suspended);

    TEST_CHECK(audio.resume().hasValue());
    TEST_CHECK(audio.getState() == eng::audio::AudioState::Initialized);
    TEST_CHECK(audio.resume().hasValue()); // idempotent resume
    TEST_CHECK(audio.getState() == eng::audio::AudioState::Initialized);

    // Shutdown from Suspended state
    TEST_CHECK(audio.suspend().hasValue());
    TEST_CHECK(audio.getState() == eng::audio::AudioState::Suspended);
    audio.shutdown();
    TEST_CHECK(audio.getState() == eng::audio::AudioState::Uninitialized);
    TEST_CHECK(!audio.isInitialized());

    // Shutdown and repeated re-initialization from Initialized state
    TEST_CHECK(audio.initialize(cfg).hasValue());
    TEST_CHECK(audio.isInitialized());
    audio.shutdown();
    TEST_CHECK(audio.getState() == eng::audio::AudioState::Uninitialized);
    TEST_CHECK(!audio.isInitialized());
    audio.shutdown(); // idempotent

    TEST_CHECK(audio.initialize(cfg).hasValue());
    TEST_CHECK(audio.isInitialized());
    audio.shutdown();

    std::cout << "[PASS] testNullBackendLifecycleAndCapabilities\n";
}

void testBackendFailureAndFallbackControl() {
    // 1. PlatformDefault with allowNullFallback = false either opens SDL3 hardware or fails cleanly
    {
        eng::audio::AudioSystem audio;
        eng::audio::AudioConfig cfg{};
        cfg.backendType = eng::audio::AudioBackendType::PlatformDefault;
        cfg.allowNullFallback = false;

        auto res = audio.initialize(cfg);
        if (res.hasValue()) {
            TEST_CHECK(audio.getActiveBackendName() == "SDL3");
            TEST_CHECK(audio.isInitialized());
            audio.shutdown();
        } else {
            TEST_CHECK(audio.getState() == eng::audio::AudioState::Failed);
            TEST_CHECK(!audio.isInitialized());
        }
    }

    // 2. Auto with allowNullFallback = true must initialize either SDL3 or NullAudioBackend
    {
        eng::audio::AudioSystem audio;
        eng::audio::AudioConfig cfg{};
        cfg.backendType = eng::audio::AudioBackendType::Auto;
        cfg.allowNullFallback = true;

        auto res = audio.initialize(cfg);
        TEST_CHECK(res.hasValue());
        TEST_CHECK(audio.getActiveBackendName() == "SDL3" ||
                   audio.getActiveBackendName() == "NullAudio");
        audio.shutdown();
    }

    // 3. Null backend pointer injection must fail cleanly
    {
        eng::audio::AudioSystem audio;
        auto res = audio.initializeWithBackend(nullptr);
        TEST_CHECK(!res.hasValue());
        TEST_CHECK(res.error().code == eng::ErrorCode::InvalidArgument);
        TEST_CHECK(audio.getState() == eng::audio::AudioState::Failed);
    }

    // 4. Failing backend must propagate Error and stay cleanly uninitialized
    {
        eng::audio::AudioSystem audio;
        auto failingBackend = std::make_unique<FailingMockBackend>(false);
        auto res = audio.initializeWithBackend(std::move(failingBackend));
        TEST_CHECK(!res.hasValue());
        TEST_CHECK(res.error().code == eng::ErrorCode::DeviceCreationFailed);
        TEST_CHECK(audio.getState() == eng::audio::AudioState::Failed);
        TEST_CHECK(!audio.isInitialized());
        TEST_CHECK(audio.getActiveBackendName() == "None");

        // Safe to recover via shutdown() and re-initialize with Null backend
        audio.shutdown();
        TEST_CHECK(audio.getState() == eng::audio::AudioState::Uninitialized);
        TEST_CHECK(
            audio.initialize({.backendType = eng::audio::AudioBackendType::Null}).hasValue());
    }

    // 5. Destruction of AudioSystem must invoke backend->shutdown()
    {
        bool destroyedCleanly = false;
        class DestructionCheckBackend final : public eng::audio::AudioBackend {
        public:
            explicit DestructionCheckBackend(bool& flag) noexcept : flag_(flag) {}
            [[nodiscard]] eng::Result<void> initialize(const eng::audio::AudioConfig&) override {
                initialized_ = true;
                return eng::Result<void>::success();
            }
            void shutdown() noexcept override {
                if (initialized_) {
                    flag_ = true;
                    initialized_ = false;
                }
            }
            [[nodiscard]] bool isInitialized() const noexcept override { return initialized_; }
            [[nodiscard]] const eng::audio::AudioCapabilities&
            getCapabilities() const noexcept override {
                return caps_;
            }
            [[nodiscard]] std::string_view getBackendName() const noexcept override {
                return "DestructionCheck";
            }
            [[nodiscard]] uint32_t
            enumerateOutputDevices(std::span<eng::audio::AudioDeviceInfo>) const noexcept override {
                return 0;
            }
            void setRenderCallback(eng::audio::AudioRenderCallback, void*) noexcept override {}
            [[nodiscard]] eng::Result<void> suspend() noexcept override {
                return eng::Result<void>::success();
            }
            [[nodiscard]] eng::Result<void> resume() noexcept override {
                return eng::Result<void>::success();
            }

        private:
            bool& flag_;
            bool initialized_{false};
            eng::audio::AudioCapabilities caps_{.backendName = "DestructionCheck",
                                                .isHeadless = true};
        };

        {
            eng::audio::AudioSystem audio;
            auto backend = std::make_unique<DestructionCheckBackend>(destroyedCleanly);
            TEST_CHECK(audio.initializeWithBackend(std::move(backend)).hasValue());
            TEST_CHECK(!destroyedCleanly);
        }
        TEST_CHECK(destroyedCleanly);
    }

    // 6. Suspend/resume on uninitialized system must return InvalidState
    {
        eng::audio::AudioSystem audio;
        TEST_CHECK(!audio.suspend().hasValue());
        TEST_CHECK(audio.suspend().error().code == eng::ErrorCode::InvalidState);
        TEST_CHECK(!audio.resume().hasValue());
        TEST_CHECK(audio.resume().error().code == eng::ErrorCode::InvalidState);
    }

    std::cout << "[PASS] testBackendFailureAndFallbackControl\n";
}

void testTwoStateConductorInvariant() {
    // Verify AudioSystem remains single, initialized, and unbroken across State A <-> State B
    // transitions over a single Shared World.
    eng::world::World sharedWorld;
    eng::audio::AudioSystem audio;
    TEST_CHECK(audio.initialize({.backendType = eng::audio::AudioBackendType::Null}).hasValue());

    auto modeA = std::make_unique<StubTestMode>("State A");
    auto modeB = std::make_unique<StubTestMode>("State B");
    eng::framework::Conductor conductor(sharedWorld, std::move(modeA), std::move(modeB));
    TEST_CHECK(conductor.initialize().hasValue());

    const auto* initialCapsPtr = &audio.getCapabilities();
    const auto dt = eng::Duration::fromMilliseconds(16);

    for (int cycle = 0; cycle < 4; ++cycle) {
        TEST_CHECK(conductor.requestTransition(true).hasValue());
        conductor.update(dt);
        TEST_CHECK(audio.isInitialized());
        TEST_CHECK(audio.getState() == eng::audio::AudioState::Initialized);
        TEST_CHECK(&audio.getCapabilities() == initialCapsPtr);
        TEST_CHECK(audio.getActiveBackendName() == "NullAudio");

        // Advance through transition curve
        for (int f = 0; f < 25; ++f) {
            conductor.update(dt);
        }
        TEST_CHECK(audio.isInitialized());
    }

    conductor.shutdown();
    TEST_CHECK(audio.isInitialized());
    audio.shutdown();
    TEST_CHECK(!audio.isInitialized());

    std::cout << "[PASS] testTwoStateConductorInvariant\n";
}

} // namespace

int main() {
    testConstructionAndUninitializedState();
    testConfigValidation();
    testNullBackendLifecycleAndCapabilities();
    testBackendFailureAndFallbackControl();
    testTwoStateConductorInvariant();
    std::cout << "All Milestone 13A audio architecture tests passed.\n";
    return 0;
}
