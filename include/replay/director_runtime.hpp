// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/director.hpp"
#include "replay/director_anims.hpp"
#include "replay/v4_scene_host.hpp"
#include "xiaohu_mod_api_v4.h"
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace replay::director {

struct StagedActorStatus {
    std::uint64_t actorId{};
    std::uint64_t puppetId{};
    std::uint64_t modelHash{};
    std::uint32_t kind{};
    std::int32_t status{}; // 0=pending/queued, 1=ready, -1=failed
    scene::PuppetFailureReason failureReason{scene::PuppetFailureReason::none};
    std::string detail;
    std::int32_t animState{XIAOHU_ANIM_NONE}; // XiaohuAnimState
    std::uint32_t animRefusal{};              // XiaohuAnimRefusal when refused
    float animPhase{};
    float animLengthSeconds{};
    std::uint32_t animRevision{};             // whose answer this is
};

struct StagingSummary {
    std::uint64_t leaseId{};
    std::uint64_t sampleSerial{};
    std::size_t total{};
    std::size_t ready{};
    std::size_t pending{};
    std::size_t queued{};
    std::size_t failed{};
    std::vector<StagedActorStatus> actors;

    std::string format_statuses() const;
    std::string format_failures() const;
};

// Host-backed staging runtime for Director mode (rehearse, live edits, model validation, teardown).
class DirectorRuntime {
public:
    using LogCallback = std::function<void(std::string_view)>;

    enum class StepResult { ready, pending, failed };

    explicit DirectorRuntime(const XiaohuModApiV4* api = nullptr);
    ~DirectorRuntime();

    void set_api(const XiaohuModApiV4* api) noexcept;
    void set_logger(LogCallback cb) { logger_ = std::move(cb); }
    void set_max_creates_per_frame(std::uint32_t n) noexcept;

    bool supports_staging() const noexcept;
    bool supports_pose_override() const noexcept;
    bool supports_appearance() const noexcept;
    bool supports_vehicle_paint_ext() const noexcept;
    bool supports_world_theatre() const noexcept;
    bool supports_theatre_isolation() const noexcept;
    bool supports_query_model_valid() const noexcept;
    bool supports_list_weather_hashes() const noexcept;
    bool supports_calendar_restore() const noexcept;
    bool supports_puppet_anim() const noexcept;
    bool supports_props() const noexcept;

    // Synchronous read-only host queries (ABI v4 >= 232/240 with XIAOHU_SCENE_DIRECTOR_QUERIES).
    // query_model_valid returns: 1 = valid, 0 = invalid, -1 = unsupported or world not ready.
    std::int32_t query_model_valid(std::uint32_t kind, std::uint64_t modelHash) const noexcept;
    // Populates nonzero weather hashes from host weather table; returns true if host supplied >= 1 hash.
    bool query_weather_hashes(std::vector<std::uint32_t>& out) const;

    bool active() const noexcept { return leaseId_ != 0; }
    std::uint64_t lease_id() const noexcept { return leaseId_; }
    std::uint64_t probe_lease_id() const noexcept { return probe_ && probe_->ownsLease ? probe_->leaseId : 0; }
    std::uint64_t session_epoch() const noexcept { return sessionEpoch_; }
    std::int32_t last_enter_status() const noexcept { return lastEnterStatus_; }

    // Acquire a v4 scene lease and begin staging the director scene.
    bool rehearse(std::uint64_t sessionEpoch,
                  const DirectorScene& scene,
                  const std::optional<world::Clock>& liveClock,
                  std::string& error,
                  const std::optional<WeatherSnapshot>& liveWeather = std::nullopt);

    // Sync actors, poses, appearances, weather, and time of day on each Present tick.
    StepResult step(const DirectorScene& scene,
                    const std::optional<world::Clock>& liveClock,
                    const std::optional<WeatherSnapshot>& liveWeather = std::nullopt);

    // Validate a model hash against the host using a disposable hidden probe puppet.
    // Works both while rehearsing (inside the active lease) and while idle (temporary lease).
    bool start_model_validation(std::uint64_t sessionEpoch,
                                std::uint32_t kind,
                                std::uint64_t modelHash,
                                const std::array<float, 3>& probePos,
                                std::string& error);
    // Sets a prop that stands in the world down on what is below it (at most 10 m). The answer
    // comes through take_snap_events a few frames later; until then the prop keeps its place.
    bool snap_to_ground(const DirectorScene& scene, std::uint64_t actorId, std::string& error);
    bool snap_in_progress() const noexcept { return !snaps_.empty(); }
    struct SnapEvent {
        std::uint64_t actorId{};
        std::optional<tracks::Transform> place; // empty: no ground found
    };
    std::vector<SnapEvent> take_snap_events();

    bool validation_in_progress() const noexcept { return probe_.has_value(); }
    void poll_validation(std::uint64_t currentEpoch);
    std::vector<ModelValidationEvent> take_validation_events();

    // Destroy all puppets, restore pre-rehearsal calendar if overridden, and release the lease.
    bool teardown() noexcept;

    StagingSummary summary() const;

private:
    enum class PuppetState { queued, pending, ready, failed };
    struct LivePuppet {
        std::uint64_t actorId{};
        std::uint64_t puppetId{};
        std::uint32_t kind{};
        std::uint64_t modelHash{};
        bool clonePlayer{};
        PuppetState state{PuppetState::queued};
        std::int32_t lastStatus{0};
        scene::PuppetFailureReason failureReason{scene::PuppetFailureReason::none};
        std::string failureDetail;
        bool firstApplyLogged{false};
        bool appearanceApplied{false};
        tracks::EntityAppearance lastAppearance{};
        std::uint32_t animRevision{}; // the ActorAnim::revision the host was given, 0 = none
        XiaohuAnimStatus anim{};
    };
    void step_anim(const DirectorActor& actor, LivePuppet& puppet);

    struct ModelProbe {
        std::uint32_t kind{};
        std::uint64_t modelHash{};
        std::uint64_t leaseId{};
        bool ownsLease{};
        std::uint64_t puppetId{};
        std::uint32_t polls{0};
    };

    void finish_probe(ValidationState state, const std::string& detail);
    void cancel_probe() noexcept;
    void record_model_validation(std::uint32_t kind, std::uint64_t modelHash,
                                 ValidationState state, const std::string& detail);

    const XiaohuModApiV4* api_{};
    LogCallback logger_;
    std::uint32_t maxCreatesPerFrame_{4};

    std::uint64_t leaseId_{0};
    std::uint64_t sessionEpoch_{0};
    std::uint64_t sampleSerial_{0};
    std::int32_t lastEnterStatus_{XIAOHU_SCENE_ENTER_REFUSED};
    std::optional<world::Clock> preRehearsalClock_;
    bool timeWasOverridden_{false};
    std::optional<WeatherSnapshot> preRehearsalWeather_;
    bool weatherWasOverridden_{false};

    std::map<std::uint64_t, LivePuppet> puppets_;
    std::vector<std::uint64_t> actorOrder_;
    std::optional<ModelProbe> probe_;
    std::vector<ModelValidationEvent> validationEvents_;
    void poll_snaps();
    std::map<std::uint64_t, std::uint32_t> snaps_; // actor id -> frames waited
    std::vector<SnapEvent> snapEvents_;
};

} // namespace replay::director
