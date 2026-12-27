// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/entity_tracks.hpp"
#include "replay/owned_pose_host.hpp"
#include "replay/recorder.hpp"
#include "replay/scene_replay.hpp"
#include "xiaohu_mod_api_v4.h"
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace replay::scene {

// Flat copy of one host snapshot. The callback runs on the game's script thread, so
// it only copies arrays; turning them into a Frame is left to whoever reads it.
class RawScene final : public SceneSample {
public:
    bool read(tracks::Frame& out) const override { return read(out, true); }
    bool read(tracks::Frame&, bool joints) const;
    bool player() const noexcept override { return player_; }
    void actors(std::vector<std::uint64_t>&) const override;
private:
    friend class SceneCaptureBuffer;
    XiaohuSceneSnapshot head_{}; // pointers unused, flags already checked against the arrays
    std::vector<XiaohuEntitySample> entities_;
    std::vector<XiaohuBoneQts> bones_;
    std::vector<std::uint64_t> layouts_;
    std::vector<XiaohuEntityAppearance> appearances_;
    std::vector<XiaohuVehiclePaintExt> paints_;
    std::vector<XiaohuVehicleWheelState> wheels_;
    std::optional<replay_editor::camera::Pose> camera_;
    bool player_ = false;
    bool staged_ = false;
};

// Bounded, latest-only capture buffer receiving immutable host snapshots from
// XiaohuModApiV4::on_scene_capture. Enforces the recording-cost memory envelope.
class SceneCaptureBuffer {
public:
    // Copies nothing. Null when nothing was captured in this session.
    std::shared_ptr<const SceneSample> latest_sample(std::uint64_t expected_epoch) const noexcept;
    // Off: snapshots are counted and thrown away at once.
    void set_wanted(bool wanted) noexcept;
    // On while the Director stages a scene. Then its actors, cars and props are what is
    // recorded, and the living people, who are hidden all the while, are not.
    void set_staged(bool staged) noexcept { staged_.store(staged, std::memory_order_relaxed); }
    static constexpr std::size_t max_entities = 512;
    static constexpr std::size_t max_bones_per_sample = 16384;

    void ingest(const XiaohuSceneSnapshot& snapshot) noexcept;
    void set_camera_hint(const replay_editor::camera::Pose& pose, std::uint64_t session_epoch) noexcept;
    // Without joints this is cheap: who is there and where, not how they stand.
    bool latest(std::uint64_t expected_epoch, tracks::Frame& out, std::uint64_t* timestamp_ns = nullptr,
                bool joints = true) const;
    bool latest_world(std::uint64_t expected_epoch,
                      std::optional<world::Clock>& clock,
                      std::uint32_t& weather_from, std::uint32_t& weather_to,
                      float& weather_blend) const noexcept;
    bool has_data(std::uint64_t expected_epoch) const noexcept;
    void clear() noexcept;

    std::uint64_t received_count() const noexcept { return received_.load(std::memory_order_relaxed); }
    std::uint64_t dropped_count() const noexcept { return dropped_.load(std::memory_order_relaxed); }

private:
    mutable std::mutex mutex_;
    static constexpr std::size_t pool_limit = 8;
    std::shared_ptr<RawScene> take_buffer();
    std::shared_ptr<const RawScene> latest_;
    // Buffers go round between the script thread and the recorder instead of being
    // allocated thirty times a second. Script thread only.
    std::vector<std::shared_ptr<RawScene>> pool_;
    std::atomic<bool> wanted_{true};
    std::atomic<bool> staged_{false};
    std::optional<replay_editor::camera::Pose> camera_hint_;
    std::uint64_t camera_hint_epoch_{};
    std::atomic<std::uint64_t> received_{0};
    std::atomic<std::uint64_t> dropped_{0};
};

enum class PuppetFailureReason : std::uint8_t {
    none = 0,
    create_refused,
    status_failed,
};

const char* puppet_failure_reason_str(PuppetFailureReason reason) noexcept;
// Whether the host takes these joints. It refuses the whole frame for one actor whose joints it
// does not, and that ends the scene: such an actor is sent without joints instead.
bool host_takes_bones(const std::vector<XiaohuBoneQts>& bones) noexcept;

struct PuppetStatusEntry {
    std::uint64_t puppet_id{};
    std::uint64_t stable_id{};
    std::uint64_t model_hash{};
    std::uint32_t kind{};
    std::int32_t status{}; // 0=pending, 1=ready, -1=failed
    PuppetFailureReason failure_reason{PuppetFailureReason::none};
};

struct PuppetBudget {
    std::uint32_t max_nearby_peds{8};
    std::uint32_t max_nearby_vehicles{8};
    std::uint32_t max_nearby_props{8};
    std::uint32_t max_creates_per_frame{4};
    std::uint32_t max_total_puppets{128};
};

struct PuppetSummary {
    std::uint64_t lease_id{};
    std::uint64_t sample_serial{};
    std::size_t total{};
    std::size_t ready{};
    std::size_t pending{};
    std::size_t queued{};
    std::size_t failed{};
    std::size_t skipped_uncreatable{};
    std::vector<PuppetStatusEntry> entries;

    std::string format_statuses() const;
    std::string format_failures() const;
};

// CloneBackend implementation backed by XiaohuModApiV4 puppet_* and scene_apply_frame.
class V4CloneBackend final : public CloneBackend {
public:
    explicit V4CloneBackend(const XiaohuModApiV4* api = nullptr);

    void set_api(const XiaohuModApiV4* api) noexcept { api_ = api; }
    void set_lease(std::uint64_t lease_id) noexcept { lease_id_ = lease_id; }
    std::uint64_t lease_id() const noexcept { return lease_id_; }
    std::uint64_t sample_serial() const noexcept { return sample_serial_; }

    SceneId open() override;
    bool begin(SceneId, const tracks::Frame&, std::uint64_t) override;
    void submit(Ticket, ActorKey) override;
    Delivery resolve(Ticket, ActorKey, Slot&) override;
    bool write(Ticket, Slot, const tracks::Character&) override;
    bool write(Ticket, Slot, const tracks::Vehicle&) override;
    bool write(Ticket, Slot, const tracks::Prop&) override;
    bool publish(SceneId) override;
    bool dispose(Ticket, Slot) override;
    void seal(SceneId) noexcept override;
    bool drained(SceneId) noexcept override;
    void force_clear() noexcept;

    PuppetSummary summary() const;

private:
    struct PendingDesc {
        XiaohuPuppetDesc desc{};
        std::uint64_t stable_id{};
    };
    struct PuppetRecord {
        std::uint64_t puppet_id{};
        std::uint64_t stable_id{};
        std::uint32_t kind{};
        ActorKey key{};
        std::int32_t last_status{};
        bool disposed{};
    };
    struct StagedActor {
        std::uint64_t puppet_id{};
        std::uint64_t parent_stable_id{};
        std::int32_t seat_or_slot{-3};
        XiaohuTransform transform{};
        std::vector<XiaohuBoneQts> bones;
    };

    bool write_common(Ticket, const tracks::Transform&, std::uint64_t parent_id,
                      std::int32_t seat_or_slot, const std::vector<tracks::BoneQts>& qts_bones);

    const XiaohuModApiV4* api_{};
    std::uint64_t lease_id_{};
    SceneId owner_{};
    SceneId next_owner_{};
    bool sealed_{};
    std::uint64_t sample_serial_{};

    std::map<ActorKey, PendingDesc> frame_descs_;
    std::map<std::pair<SceneId, std::uint64_t>, PuppetRecord> tickets_;
    std::unordered_map<std::uint64_t, std::uint64_t> stable_to_puppet_;
    std::vector<StagedActor> staged_;

    std::uint32_t frame_scene_flags_{};
    bool has_calendar_{};
    std::array<std::int32_t, 8> calendar_{};
    std::uint32_t weather_from_{};
    std::uint32_t weather_to_{};
    float weather_blend_{};
};

// SceneHost implementation backed by XiaohuModApiV4 + OwnedPoseHost.
class V4SceneHost final : public SceneHost {
public:
    using PictureFallback = std::function<bool(std::uint64_t)>;
    using LogCallback = std::function<void(std::string_view)>;

    explicit V4SceneHost(const XiaohuModApiV4* api = nullptr,
                         PictureFallback fallback = {});
    ~V4SceneHost() override;

    void set_api(const XiaohuModApiV4* api) noexcept;
    void set_native_viewport(const cam::Viewport& vp) noexcept { native_ = vp; }
    void set_local_session(bool local) noexcept { local_ = local; }
    void set_picture_fallback(PictureFallback fb) { fallback_ = std::move(fb); }
    void set_logger(LogCallback cb) { logger_ = std::move(cb); }
    void set_budget(const PuppetBudget& budget) noexcept;
    PuppetBudget budget() const noexcept { return budget_; }
    // The number under which the last frame of a clip went to the host.
    std::uint64_t interactive_serial() const noexcept { return interactive_serial_; }
    std::int32_t last_enter_status() const noexcept { return last_enter_status_; }

    bool supports_playback() const noexcept;
    bool supports_capture() const noexcept;
    bool supports_pose_override() const noexcept;
    bool supports_world_theatre() const noexcept;
    bool supports_appearance() const noexcept;
    bool supports_theatre_isolation() const noexcept;
    bool supports_vehicle_paint_ext() const noexcept;
    bool supports_crowds_and_props() const noexcept;
    // Hosts before XIAOHU_SCENE_PROP_PUPPETS record props but refuse to create them.
    bool supports_prop_puppets() const noexcept;
    // What the clip's props did (SceneTrack::prop_motion). With it only props that moved get a
    // double, and the live one is put out of sight; the rest stand in the live world already.
    // Null: every recorded prop counts. Forgotten when the lease ends.
    void set_prop_motion(std::shared_ptr<const tracks::SceneTrack::PropMotionMap> motion) noexcept {
        prop_motion_ = std::move(motion);
    }
    std::uint32_t max_host_puppets() const noexcept;

    // SceneHost overrides
    bool show_recorded_picture(std::uint64_t time_us) noexcept override;
    Lease acquire(std::uint64_t session_epoch) noexcept override;
    void end(Lease) noexcept override;
    std::optional<MainView> start_view(Lease, std::uint64_t time_us, bool discontinuity) override;
    std::optional<sc::FrameTag> finished_pose(Lease) override;
    bool publish(Lease, const sc::RenderView&) override;

    // PoseHost overrides (delegating to OwnedPoseHost)
    SceneId open_isolated_frozen_scene() override;
    void retire(SceneId) noexcept override;
    bool begin(SceneId, const tracks::Frame&, std::uint64_t time_us) override;
    bool stage(SceneId, const tracks::Character&) override;
    bool stage(SceneId, const tracks::Vehicle&) override;
    bool stage(SceneId, const tracks::Prop&) override;
    bool pending(SceneId) const noexcept override;
    bool finish(SceneId) override;

    // Interactive session helper: enforces puppet budget (recorded player,
    // player's vehicle, and nearest N peds + M vehicles to the camera/playhead),
    // staggers puppet creation across frames, reuses puppets across seeks,
    // destroys absent/out-of-budget puppets, and keeps the lease alive when
    // individual puppets fail (reporting them as missing).
    enum class StepResult { ready, pending, failed };
    StepResult step_interactive(const tracks::Frame& frame, std::uint64_t time_us, bool discontinuity,
                                const std::optional<std::array<float, 3>>& focus_override = std::nullopt,
                                const std::vector<std::uint64_t>& pinned_actors = {});
    void reset_interactive() noexcept;
    // A film of several clips: the people and cars of the clip that comes next are made
    // ahead, below the ground and unseen, while this one plays. adopt_next puts them in
    // the place of the present ones, so the cut need not wait. False: nothing was ready.
    void prepare_next(const tracks::Frame& first, const std::optional<std::array<float, 3>>& focus,
                      std::vector<std::uint64_t> pinned);
    bool adopt_next() noexcept;
    void drop_next() noexcept;
    std::size_t next_ready() const noexcept;

    Lease active_lease() const noexcept { return lease_; }
    PuppetSummary summary() const;
    std::optional<sc::RenderView> published_view() const { return published_view_; }
    bool last_picture_fallback() const noexcept { return used_picture_fallback_; }

private:
    struct EntityKey {
        std::uint32_t kind{};
        std::uint64_t stable_id{};
        bool operator<(const EntityKey& o) const noexcept {
            return (kind != o.kind) ? (kind < o.kind) : (stable_id < o.stable_id);
        }
        bool operator==(const EntityKey& o) const noexcept {
            return kind == o.kind && stable_id == o.stable_id;
        }
    };
    struct FailedModelKey {
        std::uint32_t kind{};
        std::uint64_t model_hash{};
        std::uint32_t desc_flags{};
        bool operator<(const FailedModelKey& o) const noexcept {
            if (kind != o.kind) return kind < o.kind;
            if (model_hash != o.model_hash) return model_hash < o.model_hash;
            return desc_flags < o.desc_flags;
        }
    };
    enum class PuppetState { queued, pending, ready, failed };
    struct InteractivePuppet {
        std::uint64_t puppet_id{};
        std::uint64_t stable_id{};
        std::uint32_t kind{};
        std::uint64_t model_hash{};
        std::uint32_t desc_flags{};
        PuppetState state{PuppetState::queued};
        std::int32_t last_status{0};
        PuppetFailureReason failure_reason{PuppetFailureReason::none};
        bool first_apply_logged{false};
        bool appearance_applied{false};
        tracks::EntityAppearance last_appearance{};
        bool paint_ext_applied{false};
        tracks::VehiclePaintExt last_paint_ext{};
        // The last pose given, for a sample or two in which the recording has none.
        std::vector<XiaohuBoneQts> held_bones;
        std::uint64_t held_tick{};
        std::uint64_t held_parent{};
        std::uint32_t held_flags{};
    };
    // Longest gap in the recorded poses of one actor that its last pose fills.
    static constexpr std::uint64_t max_held_ticks = 30;

    const XiaohuModApiV4* api_{};
    PictureFallback fallback_;
    LogCallback logger_;
    V4CloneBackend backend_;
    OwnedPoseHost owned_;
    std::optional<Player> interactive_player_;

    PuppetBudget budget_{};
    std::map<EntityKey, InteractivePuppet> interactive_puppets_;
    std::map<FailedModelKey, PuppetFailureReason> failed_models_;
    std::vector<EntityKey> interactive_order_;
    std::shared_ptr<const tracks::SceneTrack::PropMotionMap> prop_motion_;
    std::size_t last_skipped_uncreatable_{0};
    bool backfill_pending_{false};
    std::uint64_t interactive_generation_{};
    std::uint64_t interactive_serial_{};
    // The moment of the clip on screen, and the last one the host was told of.
    std::uint64_t film_us_{};
    std::optional<std::uint64_t> film_told_us_;
    bool interactive_active_{};
    struct NextSet {
        std::map<EntityKey, InteractivePuppet> puppets;
        std::map<FailedModelKey, PuppetFailureReason> failed;
        std::vector<EntityKey> order;
        std::size_t skipped{};
        bool backfill{};
        std::uint64_t generation{};
    };
    struct NextWanted {
        tracks::Frame frame;
        std::optional<std::array<float, 3>> focus;
        std::vector<std::uint64_t> pinned;
    };
    NextSet next_;
    std::optional<NextWanted> next_wanted_;
    std::vector<XiaohuPuppetPose> next_poses_;
    std::size_t next_room_{};
    bool making_next_{};
    void swap_next() noexcept;
    StepResult step_set(const tracks::Frame&, bool discontinuity,
                        const std::optional<std::array<float, 3>>& focus_override,
                        const std::vector<std::uint64_t>& pinned_actors);

    Lease lease_{};
    std::int32_t last_enter_status_{XIAOHU_SCENE_ENTER_REFUSED};
    bool local_{true};
    bool pose_finished_{};
    bool used_picture_fallback_{};
    sc::FrameTag tag_{};
    cam::Viewport native_{};
    std::optional<sc::RenderView> published_view_;
};

} // namespace replay::scene
