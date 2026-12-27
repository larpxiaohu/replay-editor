// SPDX-License-Identifier: GPL-3.0-only
#include "replay/director.hpp"
#include "replay/props.hpp"
#include "xiaohu_mod_api_v4.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <locale>
#include <sstream>

namespace replay::director {
namespace fs = std::filesystem;

namespace {
constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr float kRadToDeg = 180.0f / kPi;

float normalize_degrees(float deg) noexcept {
    if (!std::isfinite(deg)) return 0.0f;
    float out = std::fmod(deg, 360.0f);
    if (out > 180.0f) out -= 360.0f;
    if (out <= -180.0f) out += 360.0f;
    return out;
}

std::string hex_u64(std::uint64_t v) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "0x" << std::hex << std::uppercase << v;
    return out.str();
}

std::string hex_u32(std::uint32_t v) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "0x" << std::hex << std::uppercase << std::setw(8) << std::setfill('0') << v;
    return out.str();
}

std::string escape_field(std::string_view in) {
    std::string out;
    out.reserve(in.size());
    for (unsigned char c : in) {
        if (c == '\\' || c == '|' || c == '\n' || c == '\r' || c == '=') {
            char buf[4];
            std::snprintf(buf, sizeof(buf), "%%%02X", unsigned(c));
            out += buf;
        } else if (c == '%') {
            out += "%25";
        } else if (c >= 0x20) {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

std::string unescape_field(std::string_view in) {
    std::string out;
    out.reserve(in.size());
    for (std::size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '%' && i + 2 < in.size()) {
            auto hex_val = [](char ch) -> int {
                if (ch >= '0' && ch <= '9') return ch - '0';
                if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
                if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
                return -1;
            };
            const int hi = hex_val(in[i + 1]);
            const int lo = hex_val(in[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(in[i]);
    }
    return out;
}

std::string encode_hex_bytes(const void* data, std::size_t bytes) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    const auto* p = static_cast<const std::uint8_t*>(data);
    std::string out;
    out.resize(bytes * 2);
    for (std::size_t i = 0; i < bytes; ++i) {
        out[i * 2] = kHex[(p[i] >> 4) & 0xF];
        out[i * 2 + 1] = kHex[p[i] & 0xF];
    }
    return out;
}

bool decode_hex_bytes(std::string_view hex, std::vector<std::uint8_t>& out) {
    if ((hex.size() & 1u) != 0) return false;
    out.resize(hex.size() / 2);
    auto nib = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
        if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
        return -1;
    };
    for (std::size_t i = 0; i < out.size(); ++i) {
        const int hi = nib(hex[i * 2]);
        const int lo = nib(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<std::uint8_t>((hi << 4) | lo);
    }
    return true;
}

bool parse_u64_token(std::string_view s, std::uint64_t& out) noexcept {
    if (s.empty()) return false;
    int base = 10;
    if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s.remove_prefix(2);
    }
    if (s.empty()) return false;
    std::uint64_t val = 0;
    const auto r = std::from_chars(s.data(), s.data() + s.size(), val, base);
    if (r.ec != std::errc{} || r.ptr != s.data() + s.size()) return false;
    out = val;
    return true;
}

bool parse_i32_token(std::string_view s, std::int32_t& out) noexcept {
    if (s.empty()) return false;
    std::int32_t val = 0;
    const auto r = std::from_chars(s.data(), s.data() + s.size(), val, 10);
    if (r.ec != std::errc{} || r.ptr != s.data() + s.size()) return false;
    out = val;
    return true;
}

bool parse_double_token(std::string_view s, double& out) {
    if (s.empty()) return false;
    std::istringstream in{std::string(s)};
    in.imbue(std::locale::classic());
    double v = 0.0;
    char rem{};
    if (!(in >> v) || (in >> rem) || !std::isfinite(v)) return false;
    out = v;
    return true;
}

bool parse_float_token(std::string_view s, float& out) {
    double v = 0.0;
    if (!parse_double_token(s, v)) return false;
    out = static_cast<float>(v);
    return std::isfinite(out);
}

std::vector<std::string_view> split_char(std::string_view s, char delim) {
    std::vector<std::string_view> parts;
    std::size_t start = 0;
    while (start <= s.size()) {
        const auto pos = s.find(delim, start);
        if (pos == std::string_view::npos) {
            parts.push_back(s.substr(start));
            break;
        }
        parts.push_back(s.substr(start, pos - start));
        start = pos + 1;
    }
    return parts;
}

bool parse_vec3_csv(std::string_view s, std::array<float, 3>& out) {
    const auto parts = split_char(s, ',');
    if (parts.size() != 3) return false;
    for (std::size_t i = 0; i < 3; ++i) {
        if (!parse_float_token(parts[i], out[i])) return false;
    }
    return true;
}

} // namespace

const char* validation_state_str(ValidationState state) noexcept {
    switch (state) {
    case ValidationState::unverified: return "unverified";
    case ValidationState::validating: return "validating";
    case ValidationState::valid: return "valid";
    case ValidationState::invalid: return "invalid";
    }
    return "unknown";
}

std::uint32_t DirectorTheatreOptions::to_host_flags(std::uint32_t hostSceneCaps) const noexcept {
    std::uint32_t flags = XIAOHU_THEATRE_SAVE_GATE;
    const bool hasTheatre = (hostSceneCaps & (XIAOHU_SCENE_WORLD_THEATRE | XIAOHU_SCENE_THEATRE_ISOLATION)) != 0;
    const bool hasIso = (hostSceneCaps & XIAOHU_SCENE_THEATRE_ISOLATION) != 0;
    if (hasTheatre) {
        if (pauseScripts) flags |= XIAOHU_THEATRE_PAUSE_SCRIPTS;
        if (suppressSpawns) flags |= XIAOHU_THEATRE_ZERO_DENSITY;
        if (hidePlayer) flags |= XIAOHU_THEATRE_HIDE_PLAYER;
    }
    if (hasIso) {
        if (suppressSpawns) flags |= XIAOHU_THEATRE_SUPPRESS_SPAWNS;
        if (freezeAmbient) flags |= XIAOHU_THEATRE_FREEZE_AMBIENT;
    }
    return flags;
}

DirectorActor* DirectorScene::find_actor(std::uint64_t id) noexcept {
    for (auto& a : actors) {
        if (a.id == id) return &a;
    }
    return nullptr;
}

const DirectorActor* DirectorScene::find_actor(std::uint64_t id) const noexcept {
    for (const auto& a : actors) {
        if (a.id == id) return &a;
    }
    return nullptr;
}

std::uint64_t DirectorScene::add_actor(DirectorActor actor) {
    if (actors.size() >= max_director_actors) return 0;
    if (actor.kind == XIAOHU_ACTOR_PROP &&
        std::count_if(actors.begin(), actors.end(), [](const DirectorActor& a) {
            return a.kind == XIAOHU_ACTOR_PROP;
        }) >= static_cast<std::ptrdiff_t>(max_director_props))
        return 0;
    if (actor.id == 0 || find_actor(actor.id) != nullptr) {
        while (nextActorId == 0 || find_actor(nextActorId) != nullptr) ++nextActorId;
        actor.id = nextActorId++;
    } else if (actor.id >= nextActorId) {
        nextActorId = actor.id + 1;
    }
    if (!known_actor_kind(actor.kind)) {
        actor.kind = XIAOHU_ACTOR_PED;
    }
    if (actor.kind != XIAOHU_ACTOR_PED) {
        actor.clonePlayer = false;
    }
    actor.headingDegrees = normalize_degrees(actor.headingDegrees);
    actor.pitchDegrees = std::clamp(std::isfinite(actor.pitchDegrees) ? actor.pitchDegrees : 0.0f, -89.0f, 89.0f);
    actor.rollDegrees = normalize_degrees(actor.rollDegrees);
    if (!valid_world_position(actor.position)) actor.position = {0.0f, 0.0f, 0.0f};
    if (actor.name.empty()) {
        if (actor.clonePlayer) actor.name = "Player Clone";
        else if (actor.kind == XIAOHU_ACTOR_VEHICLE) actor.name = "Vehicle " + std::to_string(actor.id);
        else if (actor.kind == XIAOHU_ACTOR_PROP) actor.name = props::default_label(actor.modelHash);
        else actor.name = "Actor " + std::to_string(actor.id);
    }
    const std::uint64_t assigned = actor.id;
    actors.push_back(std::move(actor));
    return assigned;
}

bool DirectorScene::remove_actor(std::uint64_t id) {
    const auto it = std::find_if(actors.begin(), actors.end(),
                                 [id](const DirectorActor& a) { return a.id == id; });
    if (it == actors.end()) return false;
    actors.erase(it);
    // Nobody sits in a car that is gone, and a prop falls out of a hand that is gone.
    for (auto& a : actors) {
        if (a.parentActorId == id) {
            a.parentActorId = 0;
            a.seatOrSlot = -3;
        }
    }
    return true;
}

bool known_actor_kind(std::uint32_t kind) noexcept {
    return kind == XIAOHU_ACTOR_PED || kind == XIAOHU_ACTOR_VEHICLE || kind == XIAOHU_ACTOR_PROP;
}

bool attach_prop(DirectorScene& scene, std::uint64_t propId, std::uint64_t holderId,
                 std::int32_t slot, std::string& error) {
    auto* prop = scene.find_actor(propId);
    if (!prop || prop->kind != XIAOHU_ACTOR_PROP) {
        error = "Only a prop can be held. Select a prop first.";
        return false;
    }
    if (!holderId) {
        prop->parentActorId = 0;
        prop->seatOrSlot = -3;
        return true;
    }
    const auto* holder = scene.find_actor(holderId);
    if (!holder || holder->kind != XIAOHU_ACTOR_PED) {
        error = "Only a person can hold a prop. Cast an actor first.";
        return false;
    }
    if (!props::valid_attach_slot(slot)) {
        error = "Choose where the actor holds the prop: a hand, the head, the chest or the body.";
        return false;
    }
    prop->parentActorId = holderId;
    prop->seatOrSlot = slot;
    return true;
}

tracks::Transform attach_transform(const DirectorActor& prop) noexcept {
    DirectorActor local{};
    local.position = prop.attachOffset;
    local.pitchDegrees = prop.attachDegrees[0];
    local.rollDegrees = prop.attachDegrees[1];
    local.headingDegrees = prop.attachDegrees[2];
    return actor_transform(local);
}

void set_actor_transform(DirectorActor& actor, const tracks::Transform& tf) noexcept {
    if (!valid_world_position(tf.position)) return;
    const auto deg = props::degrees_from_axes(tf.axes);
    actor.position = tf.position;
    actor.pitchDegrees = std::clamp(deg[0], -89.0f, 89.0f);
    actor.rollDegrees = normalize_degrees(deg[1]);
    actor.headingDegrees = normalize_degrees(deg[2]);
}

std::array<float, 3> free_spot(const DirectorScene& scene, std::uint32_t kind,
                               const std::array<float, 3>& wanted, float headingDegrees) noexcept {
    if (kind == XIAOHU_ACTOR_PROP) return wanted;
    const auto clear = [&](const std::array<float, 3>& at) {
        for (const auto& a : scene.actors) {
            if (a.kind == XIAOHU_ACTOR_PROP || a.parentActorId) continue;
            const int cars = (a.kind == XIAOHU_ACTOR_VEHICLE) + (kind == XIAOHU_ACTOR_VEHICLE);
            const float room = cars == 2 ? 6.0f : cars == 1 ? 3.5f : 1.0f;
            const float dx = a.position[0] - at[0], dy = a.position[1] - at[1];
            if (dx * dx + dy * dy < room * room && std::fabs(a.position[2] - at[2]) < 3.0f) return false;
        }
        return true;
    };
    const float h = headingDegrees * 0.017453292f;
    const float right[2] = {std::cos(h), std::sin(h)};
    for (int step = 0; step <= 40; ++step) {
        const float away = 0.5f * float(step);
        for (const float side : {away, -away}) {
            const std::array<float, 3> at{wanted[0] + right[0] * side, wanted[1] + right[1] * side, wanted[2]};
            if (clear(at)) return at;
        }
    }
    return wanted;
}

bool valid_world_position(const std::array<float, 3>& pos) noexcept {
    for (float v : pos) {
        if (!std::isfinite(v) || std::fabs(v) >= 16384.0f) return false;
    }
    return true;
}

tracks::Transform actor_transform(const DirectorActor& actor) noexcept {
    // Matches host `natives::basis_from_euler(pitch, roll, yaw)`:
    // row-vector basis [right, forward, up] where heading 0 = +Y, +90 deg = -X.
    const float pitch = std::clamp(std::isfinite(actor.pitchDegrees) ? actor.pitchDegrees : 0.0f, -89.0f, 89.0f) * kDegToRad;
    const float roll = (std::isfinite(actor.rollDegrees) ? actor.rollDegrees : 0.0f) * kDegToRad;
    const float yaw = (std::isfinite(actor.headingDegrees) ? actor.headingDegrees : 0.0f) * kDegToRad;
    const float sp = std::sin(pitch), cp = std::cos(pitch);
    const float sr = std::sin(roll), cr = std::cos(roll);
    const float sy = std::sin(yaw), cy = std::cos(yaw);

    tracks::Transform tf{};
    tf.axes[0] = {cr * cy - sr * sp * sy, cr * sy + sr * sp * cy, -sr * cp};
    tf.axes[1] = {-cp * sy,               cp * cy,                sp};
    tf.axes[2] = {sr * cy + cr * sp * sy, sr * sy - cr * sp * cy, cr * cp};
    tf.position = valid_world_position(actor.position) ? actor.position : std::array<float, 3>{0.0f, 0.0f, 0.0f};
    return tf;
}

float heading_degrees_from_axes(const std::array<std::array<float, 3>, 3>& axes) noexcept {
    const float h = std::atan2(axes[0][1], axes[1][1]);
    if (!std::isfinite(h)) return 0.0f;
    return normalize_degrees(h * kRadToDeg);
}

std::array<float, 3> camera_placement_position(const replay_editor::camera::Pose& cam,
                                               float distanceMeters) noexcept {
    const float dist = std::clamp(std::isfinite(distanceMeters) ? distanceMeters : 3.5f, 0.5f, 50.0f);
    // In camera::Pose, forward = -cam.back.
    std::array<float, 3> pos{
        cam.position[0] - cam.back[0] * dist,
        cam.position[1] - cam.back[1] * dist,
        cam.position[2] - cam.back[2] * dist
    };
    if (!valid_world_position(pos)) return cam.position;
    return pos;
}

float camera_facing_heading_degrees(const replay_editor::camera::Pose& cam,
                                    bool faceCamera) noexcept {
    // Desired actor forward vector in XY:
    // faceCamera => point from actor back toward camera (+cam.back.xy)
    // !faceCamera => match camera look direction (-cam.back.xy)
    const float dx = faceCamera ? cam.back[0] : -cam.back[0];
    const float dy = faceCamera ? cam.back[1] : -cam.back[1];
    if (!std::isfinite(dx) || !std::isfinite(dy) || (dx * dx + dy * dy) < 1e-8f) return 0.0f;
    return normalize_degrees(std::atan2(-dx, dy) * kRadToDeg);
}

std::array<std::int32_t, 8> build_calendar_words(const DirectorTime& time,
                                                 const std::optional<world::Clock>& baseClock) noexcept {
    world::Clock c{};
    if (baseClock) {
        c = *baseClock;
    } else {
        c.weekday = 1;
        c.day = 15;
        c.month_zero_based = 5;
        c.year = 2026;
    }
    c.hour = std::clamp(time.hour, 0, 23);
    c.minute = std::clamp(time.minute, 0, 59);
    c.second = std::clamp(time.second, 0, 59);
    c.millisecond = 0;
    return {c.weekday, c.day, c.month_zero_based, c.year,
            c.hour, c.minute, c.second, c.millisecond};
}

bool capture_pose_from_frame(const tracks::Frame& frame,
                             std::uint64_t actorStableId,
                             bool preferPlayer,
                             double sourceTimeSeconds,
                             const std::string& clipName,
                             ActorPose& outPose,
                             std::string& error) {
    if (!frame.characters || frame.characters->empty()) {
        error = "No characters found at the selected clip frame.";
        return false;
    }
    const tracks::Character* chosen = nullptr;
    if (actorStableId != 0) {
        for (const auto& c : *frame.characters) {
            const std::uint64_t sid = c.stable_id ? c.stable_id : std::uint64_t(c.handle);
            if (sid == actorStableId) {
                chosen = &c;
                break;
            }
        }
    }
    if (!chosen && preferPlayer) {
        for (const auto& c : *frame.characters) {
            if ((c.entity_flags & XIAOHU_ENTITY_IS_LOCAL_PLAYER) && !c.qts_bones.empty()) {
                chosen = &c;
                break;
            }
        }
    }
    // Only when nobody was named: somebody else's pose is not what was asked for.
    if (!chosen && actorStableId == 0) {
        for (const auto& c : *frame.characters) {
            if (!c.qts_bones.empty()) {
                chosen = &c;
                break;
            }
        }
    }
    if (!chosen) {
        error = "Selected actor is not present with skeleton pose data at this frame.";
        return false;
    }
    if (chosen->qts_bones.empty() || chosen->qts_bones.size() > max_pose_bones) {
        error = "Selected actor has no valid bone QTS pose data at this frame.";
        return false;
    }

    ActorPose result{};
    result.active = true;
    result.clipName = clipName;
    result.sourceActorId = chosen->stable_id ? chosen->stable_id : std::uint64_t(chosen->handle);
    result.sourceTimeSeconds = std::max(0.0, std::isfinite(sourceTimeSeconds) ? sourceTimeSeconds : 0.0);
    const bool hasLocal = (frame.scene_flags & XIAOHU_SNAPSHOT_HAS_BONES_LOCAL) != 0;
    const bool hasAccum = (frame.scene_flags & XIAOHU_SNAPSHOT_HAS_BONES_ACCUM) != 0;
    if (hasLocal && hasAccum && chosen->qts_bones.size() >= 3 && (chosen->qts_bones.size() % 2 == 1))
        result.poseFlags = XIAOHU_PUPPET_POSE_BONES_DUAL_BANK;
    else if (hasAccum)
        result.poseFlags = XIAOHU_PUPPET_POSE_BONES_ACCUM_ONLY;
    else
        result.poseFlags = XIAOHU_PUPPET_POSE_AUTO;

    result.bones.reserve(chosen->qts_bones.size());
    for (const auto& b : chosen->qts_bones) {
        tracks::BoneQts clean = b;
        float qlen = std::sqrt(b.quat[0]*b.quat[0] + b.quat[1]*b.quat[1] +
                               b.quat[2]*b.quat[2] + b.quat[3]*b.quat[3]);
        if (!std::isfinite(qlen) || qlen < 1e-7f) {
            clean.quat = {0.0f, 0.0f, 0.0f, 1.0f};
        } else {
            const float inv = 1.0f / qlen;
            for (float& q : clean.quat) q *= inv;
        }
        for (float v : clean.trans) {
            if (!std::isfinite(v)) {
                error = "Actor pose contains non-finite bone translation.";
                return false;
            }
        }
        for (float v : clean.scale) {
            if (!std::isfinite(v)) {
                error = "Actor pose contains non-finite bone scale.";
                return false;
            }
        }
        result.bones.push_back(clean);
    }

    std::ostringstream lbl;
    lbl.imbue(std::locale::classic());
    lbl << (clipName.empty() ? "Clip" : clipName)
        << " @ " << std::fixed << std::setprecision(2) << result.sourceTimeSeconds << "s"
        << " (" << result.bones.size() << " bones)";
    result.label = lbl.str();
    outPose = std::move(result);
    return true;
}

void ensure_default_cast(std::vector<CastModelEntry>& cast) {
    for (const auto& e : cast) {
        if (e.clonePlayer && e.kind == XIAOHU_ACTOR_PED) return;
    }
    CastModelEntry player{};
    player.kind = XIAOHU_ACTOR_PED;
    player.modelHash = 0;
    player.clonePlayer = true;
    player.label = "Player (Clone)";
    player.source = "player";
    player.validation = ValidationState::valid;
    cast.insert(cast.begin(), std::move(player));
}

bool upsert_cast_model(std::vector<CastModelEntry>& cast, const CastModelEntry& entry) {
    if (!known_actor_kind(entry.kind)) return false;
    if (!entry.clonePlayer && entry.modelHash == 0) return false;
    // The game makes this person without clothes: not on the shelf.
    if (entry.kind == XIAOHU_ACTOR_PED && !entry.clonePlayer &&
        entry.modelHash == 0xeff0471ecd97c00eull) return false;
    for (auto& existing : cast) {
        if (existing.kind == entry.kind &&
            existing.clonePlayer == entry.clonePlayer &&
            existing.modelHash == entry.modelHash) {
            if (entry.validation == ValidationState::valid || entry.validation == ValidationState::invalid) {
                existing.validation = entry.validation;
            } else if (existing.validation == ValidationState::unverified &&
                       entry.validation == ValidationState::validating) {
                existing.validation = entry.validation;
            }
            if (!entry.label.empty() && existing.label.empty()) existing.label = entry.label;
            if (!existing.defaultOutfit && entry.defaultOutfit) existing.defaultOutfit = entry.defaultOutfit;
            return false;
        }
    }
    CastModelEntry copy = entry;
    if (copy.label.empty()) {
        if (copy.clonePlayer) copy.label = "Player (Clone)";
        else if (copy.kind == XIAOHU_ACTOR_PROP) copy.label = props::default_label(copy.modelHash);
        else copy.label = std::string(copy.kind == XIAOHU_ACTOR_VEHICLE ? "Vehicle " : "Ped ") + hex_u64(copy.modelHash);
    }
    cast.push_back(std::move(copy));
    return true;
}

bool upsert_weather_entry(std::vector<WeatherEntry>& weathers, const WeatherEntry& entry) {
    if (entry.hash == 0) return false;
    for (auto& existing : weathers) {
        if (existing.hash == entry.hash) {
            if (!entry.label.empty() && existing.label.empty()) existing.label = entry.label;
            return false;
        }
    }
    WeatherEntry copy = entry;
    if (copy.label.empty()) {
        copy.label = "Weather " + hex_u32(copy.hash);
    }
    weathers.push_back(std::move(copy));
    return true;
}

// The live street is looked through thirty times a second, and nearly everything in it is on the
// shelf already: only what is new is given a name.
static bool on_shelf(std::vector<CastModelEntry>& cast, std::uint32_t kind, std::uint64_t model,
                     std::uint32_t outfit = 0) {
    for (auto& e : cast) {
        if (e.modelHash != model || e.kind != kind || e.clonePlayer) continue;
        if (!e.defaultOutfit) e.defaultOutfit = outfit;
        return true;
    }
    return false;
}

void collect_catalog_from_frame(const tracks::Frame& frame,
                                const std::string& source,
                                std::vector<CastModelEntry>& cast,
                                std::vector<WeatherEntry>& weathers) {
    ensure_default_cast(cast);
    if (frame.characters) {
        for (const auto& c : *frame.characters) {
            if (c.model_hash == 0 || on_shelf(cast, XIAOHU_ACTOR_PED, c.model_hash, c.outfit.value_or(0))) continue;
            CastModelEntry e{};
            e.kind = XIAOHU_ACTOR_PED;
            e.modelHash = c.model_hash;
            e.clonePlayer = false;
            e.defaultOutfit = c.outfit.value_or(0);
            const bool isPlayer = (c.entity_flags & XIAOHU_ENTITY_IS_LOCAL_PLAYER) != 0;
            e.label = (isPlayer ? "Player Model " : "Ped ") + hex_u64(c.model_hash);
            e.source = source;
            e.validation = ValidationState::unverified;
            upsert_cast_model(cast, e);
        }
    }
    if (frame.vehicles) {
        for (const auto& v : *frame.vehicles) {
            if (v.model_hash == 0 || on_shelf(cast, XIAOHU_ACTOR_VEHICLE, v.model_hash)) continue;
            CastModelEntry e{};
            e.kind = XIAOHU_ACTOR_VEHICLE;
            e.modelHash = v.model_hash;
            e.clonePlayer = false;
            e.label = "Vehicle " + hex_u64(v.model_hash);
            e.source = source;
            e.validation = ValidationState::unverified;
            upsert_cast_model(cast, e);
        }
    }
    if (frame.props) {
        for (const auto& p : *frame.props) {
            if (p.model_hash == 0 || on_shelf(cast, XIAOHU_ACTOR_PROP, p.model_hash) ||
                tracks::at_recorded_camera(frame, p)) continue;
            CastModelEntry e{};
            e.kind = XIAOHU_ACTOR_PROP;
            e.modelHash = p.model_hash;
            e.source = source;
            upsert_cast_model(cast, e);
        }
    }
    if (frame.weather_from != 0) {
        upsert_weather_entry(weathers, {frame.weather_from, "Weather " + hex_u32(frame.weather_from), source});
    }
    if (frame.weather_to != 0 && frame.weather_to != frame.weather_from) {
        upsert_weather_entry(weathers, {frame.weather_to, "Weather " + hex_u32(frame.weather_to), source});
    }
}

void collect_catalog_from_track(const tracks::SceneTrack& track,
                                std::vector<CastModelEntry>& cast,
                                std::vector<WeatherEntry>& weathers) {
    ensure_default_cast(cast);
    const auto actors = track.list_actors();
    const auto motion = track.prop_motion();
    for (const auto& a : actors) {
        if (a.model_hash == 0) continue;
        if (!known_actor_kind(a.kind)) continue;
        if (a.kind == XIAOHU_ACTOR_PROP && motion) {
            const auto it = motion->find(a.stable_id);
            if (it != motion->end() && it->second.camera_rig) continue;
        }
        CastModelEntry e{};
        e.kind = a.kind;
        e.modelHash = a.model_hash;
        e.clonePlayer = false;
        const bool isPlayer = (a.entity_flags & XIAOHU_ENTITY_IS_LOCAL_PLAYER) != 0;
        if (a.kind == XIAOHU_ACTOR_PROP) e.label.clear(); // the name of the thing says more
        else if (a.kind == XIAOHU_ACTOR_VEHICLE) e.label = "Recorded Vehicle " + hex_u64(a.model_hash);
        else e.label = (isPlayer ? "Recorded Player " : "Recorded Ped ") + hex_u64(a.model_hash);
        e.source = "recorded";
        e.validation = ValidationState::unverified;
        upsert_cast_model(cast, e);
    }
    // Sample first and midpoint frames for weather hashes and ped outfits.
    tracks::Frame sample;
    if (track.sample_at(0, sample)) {
        collect_catalog_from_frame(sample, "recorded", cast, weathers);
    }
    if (track.duration_us() > 0 && track.sample_at(track.duration_us() / 2, sample)) {
        collect_catalog_from_frame(sample, "recorded", cast, weathers);
    }
}

fs::path director_directory(const fs::path& root) {
    return root / L"director";
}

std::string sanitize_scene_name(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char c : raw) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-' || c == ' ') {
            out.push_back(static_cast<char>(c));
        }
    }
    while (!out.empty() && out.front() == ' ') out.erase(out.begin());
    while (!out.empty() && out.back() == ' ') out.pop_back();
    if (out.size() > 64) out.resize(64);
    while (!out.empty() && out.back() == ' ') out.pop_back();
    if (out.empty() || out == "." || out == "..") return {};
    return out;
}

std::uint32_t next_anim_revision() noexcept {
    static std::atomic<std::uint32_t> last{0};
    std::uint32_t n = ++last;
    return n ? n : ++last;
}

bool valid_anim(const ActorAnim& a) noexcept {
    const auto seconds = [](float v) { return std::isfinite(v) && v >= 0.0f && v <= 10.0f; };
    return a.dictHash && a.clipHash && std::isfinite(a.rate) && a.rate >= 0.05f && a.rate <= 4.0f &&
           seconds(a.blendInSeconds) && seconds(a.blendOutSeconds);
}

std::string serialize_scene(const DirectorScene& scene) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(9);
    out << "VDIR 1\n";
    out << "name=" << escape_field(scene.name) << "\n";
    out << "next_actor_id=" << scene.nextActorId << "\n";
    out << "weather=" << (scene.weather.overrideEnabled ? 1 : 0)
        << "|" << hex_u32(scene.weather.weatherFrom)
        << "|" << hex_u32(scene.weather.weatherTo)
        << "|" << std::clamp(std::isfinite(scene.weather.blend) ? scene.weather.blend : 0.0f, 0.0f, 1.0f)
        << "|" << escape_field(scene.weather.label) << "\n";
    out << "time=" << (scene.time.overrideEnabled ? 1 : 0)
        << "|" << std::clamp(scene.time.hour, 0, 23)
        << "|" << std::clamp(scene.time.minute, 0, 59)
        << "|" << std::clamp(scene.time.second, 0, 59) << "\n";
    out << "theatre=" << (scene.theatre.pauseScripts ? 1 : 0)
        << "|" << (scene.theatre.suppressSpawns ? 1 : 0)
        << "|" << (scene.theatre.freezeAmbient ? 1 : 0)
        << "|" << (scene.theatre.hidePlayer ? 1 : 0) << "\n";
    if (scene.stagingCamera && replay_editor::camera::valid(*scene.stagingCamera)) {
        const auto& c = *scene.stagingCamera;
        out << "camera="
            << c.right[0] << "," << c.right[1] << "," << c.right[2] << "|"
            << c.up[0] << "," << c.up[1] << "," << c.up[2] << "|"
            << c.back[0] << "," << c.back[1] << "," << c.back[2] << "|"
            << c.position[0] << "," << c.position[1] << "," << c.position[2] << "|"
            << c.vertical_fov_degrees << "\n";
    }
    for (const auto& a : scene.actors) {
        out << "actor="
            << a.id << "|"
            << escape_field(a.name) << "|"
            << a.kind << "|"
            << hex_u64(a.modelHash) << "|"
            << (a.clonePlayer ? 1 : 0) << "|"
            << (a.visible ? 1 : 0) << "|"
            << a.position[0] << "," << a.position[1] << "," << a.position[2] << "|"
            << a.headingDegrees << "|"
            << a.pitchDegrees << "|"
            << a.rollDegrees << "|"
            << a.outfitId << "|"
            << a.parentActorId << "|"
            << a.seatOrSlot << "\n";
        if (a.kind == XIAOHU_ACTOR_PROP) {
            out << "prop=" << a.id << "|"
                << a.attachOffset[0] << "," << a.attachOffset[1] << "," << a.attachOffset[2] << "|"
                << a.attachDegrees[0] << "," << a.attachDegrees[1] << "," << a.attachDegrees[2] << "\n";
        }
        if (a.appearance && a.appearance->appear_flags != 0) {
            const auto& ap = *a.appearance;
            out << "appearance=" << a.id << "|"
                << hex_u32(ap.appear_flags) << "|"
                << unsigned(ap.primary_color) << "|"
                << unsigned(ap.secondary_color) << "|"
                << unsigned(ap.lights_byte) << "|"
                << unsigned(ap.door_present_mask) << "|"
                << hex_u32(ap.custom_color_rgba) << "|"
                << ap.dirt_level << "|"
                << ap.door_open_ratios[0] << "," << ap.door_open_ratios[1] << ","
                << ap.door_open_ratios[2] << "," << ap.door_open_ratios[3] << ","
                << ap.door_open_ratios[4] << "," << ap.door_open_ratios[5] << "|"
                << hex_u32(ap.tyre_burst_flags) << "|"
                << ap.ped_outfit_id << "\n";
        }
        if (a.pose.active && !a.pose.bones.empty() && a.pose.bones.size() <= max_pose_bones) {
            std::vector<float> floats;
            floats.reserve(a.pose.bones.size() * 10);
            for (const auto& b : a.pose.bones) {
                for (float v : b.quat) floats.push_back(v);
                for (float v : b.trans) floats.push_back(v);
                for (float v : b.scale) floats.push_back(v);
            }
            out << "pose=" << a.id << "|"
                << escape_field(a.pose.label) << "|"
                << escape_field(a.pose.clipName) << "|"
                << a.pose.sourceActorId << "|"
                << a.pose.sourceTimeSeconds << "|"
                << a.pose.poseFlags << "|"
                << a.pose.bones.size() << "|"
                << encode_hex_bytes(floats.data(), floats.size() * sizeof(float)) << "\n";
        }
        if (a.anim.active && valid_anim(a.anim)) {
            out << "anim=" << a.id << "|"
                << escape_field(a.anim.label) << "|"
                << hex_u32(a.anim.dictHash) << "|"
                << hex_u32(a.anim.clipHash) << "|"
                << (a.anim.loop ? 1 : 0) << "|"
                << (a.anim.holdLast ? 1 : 0) << "|"
                << a.anim.rate << "|"
                << a.anim.blendInSeconds << "|"
                << a.anim.blendOutSeconds << "\n";
        }
    }
    return out.str();
}

bool deserialize_scene(std::string_view text, DirectorScene& outScene, std::string& error) {
    std::istringstream in{std::string(text)};
    std::string line;
    if (!std::getline(in, line)) {
        error = "Director scene file is empty.";
        return false;
    }
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line != "VDIR 1") {
        error = "Unsupported director scene format header.";
        return false;
    }

    DirectorScene parsed{};
    parsed.actors.clear();
    std::uint64_t maxId = 0;

    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos) {
            error = "Malformed line in director scene.";
            return false;
        }
        const std::string_view key(line.data(), eq);
        const std::string_view val(line.data() + eq + 1, line.size() - eq - 1);

        if (key == "name") {
            parsed.name = unescape_field(val);
        } else if (key == "next_actor_id") {
            std::uint64_t nid = 1;
            if (!parse_u64_token(val, nid)) { error = "Invalid next_actor_id."; return false; }
            parsed.nextActorId = std::max<std::uint64_t>(1, nid);
        } else if (key == "weather") {
            const auto p = split_char(val, '|');
            if (p.size() < 5) { error = "Malformed weather line."; return false; }
            std::int32_t en = 0;
            std::uint64_t wf = 0, wt = 0;
            float bl = 0.0f;
            if (!parse_i32_token(p[0], en) || !parse_u64_token(p[1], wf) ||
                !parse_u64_token(p[2], wt) || !parse_float_token(p[3], bl)) {
                error = "Invalid weather field.";
                return false;
            }
            parsed.weather.overrideEnabled = (en != 0);
            parsed.weather.weatherFrom = static_cast<std::uint32_t>(wf);
            parsed.weather.weatherTo = static_cast<std::uint32_t>(wt);
            parsed.weather.blend = std::clamp(bl, 0.0f, 1.0f);
            parsed.weather.label = unescape_field(p[4]);
        } else if (key == "time") {
            const auto p = split_char(val, '|');
            if (p.size() < 4) { error = "Malformed time line."; return false; }
            std::int32_t en = 0, h = 12, m = 0, s = 0;
            if (!parse_i32_token(p[0], en) || !parse_i32_token(p[1], h) ||
                !parse_i32_token(p[2], m) || !parse_i32_token(p[3], s)) {
                error = "Invalid time field.";
                return false;
            }
            parsed.time.overrideEnabled = (en != 0);
            parsed.time.hour = std::clamp(h, 0, 23);
            parsed.time.minute = std::clamp(m, 0, 59);
            parsed.time.second = std::clamp(s, 0, 59);
        } else if (key == "theatre") {
            const auto p = split_char(val, '|');
            if (p.size() < 4) { error = "Malformed theatre line."; return false; }
            std::int32_t ps = 1, ss = 1, fa = 1, hp = 1;
            if (!parse_i32_token(p[0], ps) || !parse_i32_token(p[1], ss) ||
                !parse_i32_token(p[2], fa) || !parse_i32_token(p[3], hp)) {
                error = "Invalid theatre field.";
                return false;
            }
            parsed.theatre.pauseScripts = (ps != 0);
            parsed.theatre.suppressSpawns = (ss != 0);
            parsed.theatre.freezeAmbient = (fa != 0);
            parsed.theatre.hidePlayer = (hp != 0);
        } else if (key == "camera") {
            const auto p = split_char(val, '|');
            if (p.size() < 5) { error = "Malformed camera line."; return false; }
            replay_editor::camera::Pose cam{};
            if (!parse_vec3_csv(p[0], cam.right) || !parse_vec3_csv(p[1], cam.up) ||
                !parse_vec3_csv(p[2], cam.back) || !parse_vec3_csv(p[3], cam.position) ||
                !parse_float_token(p[4], cam.vertical_fov_degrees) ||
                !replay_editor::camera::valid(cam)) {
                error = "Invalid staging camera pose.";
                return false;
            }
            parsed.stagingCamera = cam;
        } else if (key == "actor") {
            if (parsed.actors.size() >= max_director_actors) {
                error = "Director scene exceeds actor limit.";
                return false;
            }
            const auto p = split_char(val, '|');
            if (p.size() < 13) { error = "Malformed actor line."; return false; }
            DirectorActor a{};
            std::uint64_t kind64 = 0, outfit64 = 0;
            std::int32_t cloneFlag = 0, visFlag = 1;
            if (!parse_u64_token(p[0], a.id) || a.id == 0 ||
                !parse_u64_token(p[2], kind64) ||
                !parse_u64_token(p[3], a.modelHash) ||
                !parse_i32_token(p[4], cloneFlag) ||
                !parse_i32_token(p[5], visFlag) ||
                !parse_vec3_csv(p[6], a.position) ||
                !valid_world_position(a.position) ||
                !parse_float_token(p[7], a.headingDegrees) ||
                !parse_float_token(p[8], a.pitchDegrees) ||
                !parse_float_token(p[9], a.rollDegrees) ||
                !parse_u64_token(p[10], outfit64) ||
                !parse_u64_token(p[11], a.parentActorId) ||
                !parse_i32_token(p[12], a.seatOrSlot)) {
                error = "Invalid actor fields.";
                return false;
            }
            if (parsed.find_actor(a.id) != nullptr) {
                error = "Duplicate actor ID in director scene.";
                return false;
            }
            a.name = unescape_field(p[1]);
            a.kind = static_cast<std::uint32_t>(kind64);
            if (!known_actor_kind(a.kind)) {
                error = "Unsupported actor kind in director scene.";
                return false;
            }
            a.clonePlayer = (cloneFlag != 0) && (a.kind == XIAOHU_ACTOR_PED);
            a.visible = (visFlag != 0);
            a.headingDegrees = normalize_degrees(a.headingDegrees);
            a.pitchDegrees = std::clamp(a.pitchDegrees, -89.0f, 89.0f);
            a.rollDegrees = normalize_degrees(a.rollDegrees);
            a.outfitId = static_cast<std::uint32_t>(outfit64);
            maxId = std::max(maxId, a.id);
            parsed.actors.push_back(std::move(a));
        } else if (key == "prop") {
            const auto p = split_char(val, '|');
            std::uint64_t actorId = 0;
            std::array<float, 3> offset{}, degrees{};
            if (p.size() < 3 || !parse_u64_token(p[0], actorId) ||
                !parse_vec3_csv(p[1], offset) || !parse_vec3_csv(p[2], degrees)) {
                error = "Invalid prop fields.";
                return false;
            }
            auto* actor = parsed.find_actor(actorId);
            if (!actor || actor->kind != XIAOHU_ACTOR_PROP) {
                error = "Prop line without its prop.";
                return false;
            }
            for (unsigned k = 0; k < 3; ++k) {
                actor->attachOffset[k] = std::clamp(offset[k], -5.0f, 5.0f);
                actor->attachDegrees[k] = normalize_degrees(degrees[k]);
            }
        } else if (key == "appearance") {
            const auto p = split_char(val, '|');
            if (p.size() < 11) { error = "Malformed appearance line."; return false; }
            std::uint64_t actorId = 0, flags64 = 0, pri = 0, sec = 0, lights = 0, dmask = 0, custom = 0, tyres = 0, outfit = 0;
            float dirt = 0.0f;
            if (!parse_u64_token(p[0], actorId) ||
                !parse_u64_token(p[1], flags64) ||
                !parse_u64_token(p[2], pri) ||
                !parse_u64_token(p[3], sec) ||
                !parse_u64_token(p[4], lights) ||
                !parse_u64_token(p[5], dmask) ||
                !parse_u64_token(p[6], custom) ||
                !parse_float_token(p[7], dirt) ||
                !parse_u64_token(p[9], tyres) ||
                !parse_u64_token(p[10], outfit)) {
                error = "Invalid appearance fields.";
                return false;
            }
            const auto doors = split_char(p[8], ',');
            if (doors.size() != 6) { error = "Invalid appearance door ratios."; return false; }
            auto* actor = parsed.find_actor(actorId);
            if (!actor) { error = "Appearance references unknown actor."; return false; }
            tracks::EntityAppearance ap{};
            ap.appear_flags = static_cast<std::uint32_t>(flags64);
            ap.primary_color = static_cast<std::uint8_t>(pri & 0xFFu);
            ap.secondary_color = static_cast<std::uint8_t>(sec & 0xFFu);
            ap.lights_byte = static_cast<std::uint8_t>(lights & 0xFFu);
            ap.door_present_mask = static_cast<std::uint8_t>(dmask & 0x3Fu);
            ap.custom_color_rgba = static_cast<std::uint32_t>(custom);
            ap.dirt_level = std::clamp(dirt, 0.0f, 1.0f);
            for (std::size_t d = 0; d < 6; ++d) {
                float r = 0.0f;
                if (!parse_float_token(doors[d], r)) { error = "Invalid door ratio."; return false; }
                ap.door_open_ratios[d] = std::clamp(r, 0.0f, 1.0f);
            }
            ap.tyre_burst_flags = static_cast<std::uint32_t>(tyres);
            ap.ped_outfit_id = static_cast<std::uint32_t>(outfit);
            actor->appearance = ap;
        } else if (key == "pose") {
            const auto p = split_char(val, '|');
            if (p.size() < 8) { error = "Malformed pose line."; return false; }
            std::uint64_t actorId = 0, srcActor = 0, flags64 = 0, boneCount = 0;
            double srcTime = 0.0;
            if (!parse_u64_token(p[0], actorId) ||
                !parse_u64_token(p[3], srcActor) ||
                !parse_double_token(p[4], srcTime) ||
                !parse_u64_token(p[5], flags64) ||
                !parse_u64_token(p[6], boneCount) ||
                boneCount == 0 || boneCount > max_pose_bones) {
                error = "Invalid pose header fields.";
                return false;
            }
            auto* actor = parsed.find_actor(actorId);
            if (!actor) { error = "Pose references unknown actor."; return false; }
            std::vector<std::uint8_t> bytes;
            const std::size_t expectedBytes = static_cast<std::size_t>(boneCount) * 10 * sizeof(float);
            if (!decode_hex_bytes(p[7], bytes) || bytes.size() != expectedBytes) {
                error = "Invalid pose bone payload.";
                return false;
            }
            ActorPose pose{};
            pose.active = true;
            pose.label = unescape_field(p[1]);
            pose.clipName = unescape_field(p[2]);
            pose.sourceActorId = srcActor;
            pose.sourceTimeSeconds = std::max(0.0, srcTime);
            pose.poseFlags = static_cast<std::uint32_t>(flags64);
            pose.bones.resize(static_cast<std::size_t>(boneCount));
            const auto* fp = reinterpret_cast<const float*>(bytes.data());
            for (std::size_t i = 0; i < boneCount; ++i) {
                for (std::size_t k = 0; k < 4; ++k) pose.bones[i].quat[k] = fp[i * 10 + k];
                for (std::size_t k = 0; k < 3; ++k) pose.bones[i].trans[k] = fp[i * 10 + 4 + k];
                for (std::size_t k = 0; k < 3; ++k) pose.bones[i].scale[k] = fp[i * 10 + 7 + k];
                for (float v : pose.bones[i].quat) if (!std::isfinite(v)) { error = "Non-finite pose quat."; return false; }
                for (float v : pose.bones[i].trans) if (!std::isfinite(v)) { error = "Non-finite pose trans."; return false; }
                for (float v : pose.bones[i].scale) if (!std::isfinite(v)) { error = "Non-finite pose scale."; return false; }
            }
            actor->pose = std::move(pose);
        } else if (key == "anim") {
            const auto p = split_char(val, '|');
            if (p.size() < 9) { error = "Malformed animation line."; return false; }
            std::uint64_t actorId = 0, dict = 0, clip = 0;
            std::int32_t loop = 1, hold = 0;
            ActorAnim anim{};
            if (!parse_u64_token(p[0], actorId) ||
                !parse_u64_token(p[2], dict) || dict > UINT32_MAX ||
                !parse_u64_token(p[3], clip) || clip > UINT32_MAX ||
                !parse_i32_token(p[4], loop) || !parse_i32_token(p[5], hold) ||
                !parse_float_token(p[6], anim.rate) ||
                !parse_float_token(p[7], anim.blendInSeconds) ||
                !parse_float_token(p[8], anim.blendOutSeconds)) {
                error = "Invalid animation fields.";
                return false;
            }
            auto* actor = parsed.find_actor(actorId);
            if (!actor) { error = "Animation references unknown actor."; return false; }
            anim.active = true;
            anim.label = unescape_field(p[1]);
            anim.dictHash = static_cast<std::uint32_t>(dict);
            anim.clipHash = static_cast<std::uint32_t>(clip);
            anim.loop = (loop != 0);
            anim.holdLast = (hold != 0);
            anim.revision = next_anim_revision();
            if (actor->kind != XIAOHU_ACTOR_PED || !valid_anim(anim)) {
                error = "Invalid animation in director scene.";
                return false;
            }
            actor->anim = std::move(anim);
        }
    }

    // A holder that is not there, or is no person, holds nothing.
    for (auto& a : parsed.actors) {
        if (a.kind != XIAOHU_ACTOR_PROP) continue;
        std::string ignored;
        if (!attach_prop(parsed, a.id, a.parentActorId, a.seatOrSlot, ignored))
            attach_prop(parsed, a.id, 0, 0, ignored);
    }

    parsed.nextActorId = std::max(parsed.nextActorId, maxId + 1);
    if (parsed.name.empty()) parsed.name = "Untitled";
    outScene = std::move(parsed);
    return true;
}

bool save_scene(const fs::path& root,
                const DirectorScene& scene,
                fs::path& outPath,
                std::string& error) {
    if (root.empty()) {
        error = "Editor data directory is unavailable.";
        return false;
    }
    const std::string cleanName = sanitize_scene_name(scene.name);
    if (cleanName.empty()) {
        error = "Director scene name must contain letters or digits.";
        return false;
    }
    std::error_code ec;
    const fs::path dir = director_directory(root);
    fs::create_directories(dir, ec);
    if (ec) {
        error = "Could not create director scenes directory.";
        return false;
    }
    DirectorScene copy = scene;
    copy.name = cleanName;
    const std::string body = serialize_scene(copy);
    const fs::path target = dir / (cleanName + ".vdir");
    const fs::path temp = dir / (cleanName + ".vdir.tmp");
    {
        std::ofstream f(temp, std::ios::binary | std::ios::trunc);
        if (!f || !f.write(body.data(), static_cast<std::streamsize>(body.size())) || !f.flush()) {
            f.close();
            fs::remove(temp, ec);
            error = "Could not write director scene file.";
            return false;
        }
    }
    fs::rename(temp, target, ec);
    if (ec) {
        // On Windows, rename over existing file can fail; replace cleanly.
        std::error_code remEc;
        fs::remove(target, remEc);
        ec.clear();
        fs::rename(temp, target, ec);
        if (ec) {
            fs::remove(temp, remEc);
            error = "Could not finalize director scene file.";
            return false;
        }
    }
    outPath = target;
    return true;
}

bool load_scene(const fs::path& root,
                std::string_view name,
                DirectorScene& outScene,
                std::string& error) {
    if (root.empty()) {
        error = "Editor data directory is unavailable.";
        return false;
    }
    const std::string cleanName = sanitize_scene_name(name);
    if (cleanName.empty()) {
        error = "Invalid director scene name.";
        return false;
    }
    const fs::path target = director_directory(root) / (cleanName + ".vdir");
    std::ifstream f(target, std::ios::binary);
    if (!f) {
        error = "Director scene not found: " + cleanName;
        return false;
    }
    std::string text{std::istreambuf_iterator<char>(f), {}};
    if (!deserialize_scene(text, outScene, error)) return false;
    outScene.name = cleanName;
    return true;
}

bool delete_scene(const fs::path& root,
                  std::string_view name,
                  std::string& error) {
    if (root.empty()) {
        error = "Editor data directory is unavailable.";
        return false;
    }
    const std::string cleanName = sanitize_scene_name(name);
    if (cleanName.empty()) {
        error = "Invalid director scene name.";
        return false;
    }
    const fs::path target = director_directory(root) / (cleanName + ".vdir");
    std::error_code ec;
    if (!fs::remove(target, ec) || ec) {
        error = "Could not delete director scene: " + cleanName;
        return false;
    }
    return true;
}

std::vector<std::string> list_scenes(const fs::path& root) {
    std::vector<std::string> names;
    if (root.empty()) return names;
    const fs::path dir = director_directory(root);
    std::error_code ec;
    if (!fs::is_directory(dir, ec) || ec) return names;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec) || ec) continue;
        if (entry.path().extension() == L".vdir") {
            const std::string stem = sanitize_scene_name(entry.path().stem().u8string());
            if (!stem.empty()) names.push_back(stem);
        }
    }
    std::sort(names.begin(), names.end());
    return names;
}

} // namespace replay::director
