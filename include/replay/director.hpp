// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/entity_tracks.hpp"
#include "replay/world_reader.hpp"
#include "replay_editor/camera.hpp"
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace replay::director {

inline constexpr std::size_t max_director_actors = 64;
inline constexpr std::size_t max_pose_bones = 1025;
inline constexpr std::uint32_t actor_kind_ped = 1;
inline constexpr std::uint32_t actor_kind_vehicle = 2;
inline constexpr std::uint32_t actor_kind_prop = 3;
inline constexpr std::size_t max_director_props = 48; // leaves room for the cast
inline constexpr std::uint32_t pose_flags_auto = 0;

enum class ValidationState : std::uint8_t {
    unverified = 0,
    validating,
    valid,
    invalid,
};

const char* validation_state_str(ValidationState state) noexcept;

struct ModelValidationEvent {
    std::uint32_t kind{};
    std::uint64_t modelHash{};
    ValidationState result{ValidationState::unverified};
    std::string detail;
};

struct CastModelEntry {
    std::uint32_t kind{actor_kind_ped}; // 1=ped, 2=vehicle, 3=prop
    std::uint64_t modelHash{};
    bool clonePlayer{};
    std::uint32_t defaultOutfit{};
    std::string label;
    std::string source; // "player", "recorded", "live", "custom"
    ValidationState validation{ValidationState::unverified};
};

struct WeatherEntry {
    std::uint32_t hash{};
    std::string label;
    std::string source; // "observed", "recorded", "custom"
};

struct ActorPose {
    bool active{};
    std::string label;
    std::string clipName;
    std::uint64_t sourceActorId{};
    double sourceTimeSeconds{};
    std::uint32_t poseFlags{pose_flags_auto};
    std::vector<tracks::BoneQts> bones;
};

// One of the game's own animations on an actor.
struct ActorAnim {
    bool active{};
    std::string label;
    std::uint32_t dictHash{};
    std::uint32_t clipHash{};
    bool loop{true};
    bool holdLast{}; // without loop: stay in the last picture
    float rate{1.0f};
    float blendInSeconds{0.25f};
    float blendOutSeconds{0.25f};
    std::uint32_t revision{}; // another number = start it (again); never stored
};
// The next number for ActorAnim::revision, never 0.
std::uint32_t next_anim_revision() noexcept;
bool valid_anim(const ActorAnim& anim) noexcept;

struct DirectorActor {
    std::uint64_t id{};
    std::string name;
    std::uint32_t kind{actor_kind_ped};
    std::uint64_t modelHash{};
    bool clonePlayer{};
    bool visible{true};
    std::array<float, 3> position{0.0f, 0.0f, 0.0f};
    float headingDegrees{0.0f};
    float pitchDegrees{0.0f};
    float rollDegrees{0.0f};
    std::uint32_t outfitId{};
    std::optional<tracks::EntityAppearance> appearance;
    // Vehicle and seat of a person; holder and props::AttachSlot of a prop.
    std::uint64_t parentActorId{};
    std::int32_t seatOrSlot{-3};
    // Prop in a hand: metres and {pitch, roll, heading} degrees relative to the bone.
    // `position` and the angles above stay where it stood, for when it is let go.
    std::array<float, 3> attachOffset{0.0f, 0.0f, 0.0f};
    std::array<float, 3> attachDegrees{0.0f, 0.0f, 0.0f};
    ActorPose pose;
    ActorAnim anim;
};

struct DirectorWeather {
    bool overrideEnabled{};
    std::uint32_t weatherFrom{};
    std::uint32_t weatherTo{};
    float blend{0.0f};
    std::string label;
};

struct WeatherSnapshot {
    std::uint32_t from{};
    std::uint32_t to{};
    float blend{};
};

struct DirectorTime {
    bool overrideEnabled{};
    std::int32_t hour{12};
    std::int32_t minute{0};
    std::int32_t second{0};
};

struct DirectorTheatreOptions {
    bool pauseScripts{true};
    bool suppressSpawns{true};
    bool freezeAmbient{true};
    bool hidePlayer{true};

    std::uint32_t to_host_flags(std::uint32_t hostSceneCaps) const noexcept;
};

struct DirectorScene {
    std::string name{"Untitled"};
    std::uint64_t nextActorId{1};
    std::vector<DirectorActor> actors;
    DirectorWeather weather;
    DirectorTime time;
    DirectorTheatreOptions theatre;
    std::optional<replay_editor::camera::Pose> stagingCamera;

    DirectorActor* find_actor(std::uint64_t id) noexcept;
    const DirectorActor* find_actor(std::uint64_t id) const noexcept;
    std::uint64_t add_actor(DirectorActor actor);
    bool remove_actor(std::uint64_t id);
};

bool known_actor_kind(std::uint32_t kind) noexcept;
// Gives a prop into an actor's hand (or takes it back with holder 0). False, with a reason a
// player understands, when that cannot be.
bool attach_prop(DirectorScene& scene, std::uint64_t propId, std::uint64_t holderId,
                 std::int32_t slot, std::string& error);
// A prop's place relative to the bone that holds it.
tracks::Transform attach_transform(const DirectorActor& prop) noexcept;
void set_actor_transform(DirectorActor& actor, const tracks::Transform& tf) noexcept;

// Transform & camera placement helpers matching host retail 1.0.2.1 conventions.
tracks::Transform actor_transform(const DirectorActor& actor) noexcept;
float heading_degrees_from_axes(const std::array<std::array<float, 3>, 3>& axes) noexcept;
std::array<float, 3> camera_placement_position(const replay_editor::camera::Pose& cam,
                                               float distanceMeters = 3.5f) noexcept;
float camera_facing_heading_degrees(const replay_editor::camera::Pose& cam,
                                    bool faceCamera = true) noexcept;
std::array<std::int32_t, 8> build_calendar_words(const DirectorTime& time,
                                                 const std::optional<world::Clock>& baseClock) noexcept;
bool valid_world_position(const std::array<float, 3>& pos) noexcept;
// `wanted`, or the nearest place beside it (across the way the actor faces) where a person or a
// vehicle does not stand inside another one of the scene. Things go exactly where they are put.
std::array<float, 3> free_spot(const DirectorScene& scene, std::uint32_t kind,
                               const std::array<float, 3>& wanted, float headingDegrees) noexcept;

// Capture an actor's QTS skeleton pose from a decoded scene frame (e.g. from a recorded ETRK clip).
bool capture_pose_from_frame(const tracks::Frame& frame,
                             std::uint64_t actorStableId,
                             bool preferPlayer,
                             double sourceTimeSeconds,
                             const std::string& clipName,
                             ActorPose& outPose,
                             std::string& error);

// Cast & weather catalogue builders.
void ensure_default_cast(std::vector<CastModelEntry>& cast);
bool upsert_cast_model(std::vector<CastModelEntry>& cast, const CastModelEntry& entry);
bool upsert_weather_entry(std::vector<WeatherEntry>& weathers, const WeatherEntry& entry);
void collect_catalog_from_frame(const tracks::Frame& frame,
                                const std::string& source,
                                std::vector<CastModelEntry>& cast,
                                std::vector<WeatherEntry>& weathers);
void collect_catalog_from_track(const tracks::SceneTrack& track,
                                std::vector<CastModelEntry>& cast,
                                std::vector<WeatherEntry>& weathers);

// Scene persistence (<root>/director/<name>.vdir, atomic write + strict validation).
std::filesystem::path director_directory(const std::filesystem::path& root);
std::string sanitize_scene_name(std::string_view raw);
std::string serialize_scene(const DirectorScene& scene);
bool deserialize_scene(std::string_view text, DirectorScene& outScene, std::string& error);
bool save_scene(const std::filesystem::path& root,
                const DirectorScene& scene,
                std::filesystem::path& outPath,
                std::string& error);
bool load_scene(const std::filesystem::path& root,
                std::string_view name,
                DirectorScene& outScene,
                std::string& error);
bool delete_scene(const std::filesystem::path& root,
                  std::string_view name,
                  std::string& error);
std::vector<std::string> list_scenes(const std::filesystem::path& root);

} // namespace replay::director
