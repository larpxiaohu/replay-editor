// SPDX-License-Identifier: GPL-3.0-only
// The game's own animations on Director actors: list, choose, play, keep, test steps.
#include "controller.hpp"
#include "editing.hpp"
#include "replay/director_anims.hpp"
#include "replay/director_runtime.hpp"
#include "xiaohu_mod_api_v4.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace replay::controller {
using Action = ui::Action;
namespace fs = std::filesystem;

namespace {
std::string hex32(uint32_t v) {
    char text[16];
    std::snprintf(text, sizeof(text), "0x%08x", v);
    return text;
}
std::string fixed2(double v) {
    char text[32];
    std::snprintf(text, sizeof(text), "%.2f", std::isfinite(v) ? v : 0.0);
    std::replace(text, text + sizeof(text), ',', '.');
    return text;
}
// "group/animation", each a name or 0x number. Names have no slash.
bool parse_pair(const std::string& token, uint32_t& dict, uint32_t& clip) {
    const auto slash = token.rfind('/');
    return slash != std::string::npos &&
           director::parse_anim_token(std::string_view(token).substr(0, slash), dict) &&
           director::parse_anim_token(std::string_view(token).substr(slash + 1), clip);
}
} // namespace

void Controller::director_anim_tick() {
    directorAnims_.set_api(v4Api_);
    if (!directorAnimsOwnLoaded_) {
        directorAnimsOwnLoaded_ = true;
        std::string err;
        if (!directorAnims_.load_own(editing_ ? editing_->root() : default_edit_root(), err))
            directorNotice_ = err;
    }
    directorAnims_.tick();
}

void Controller::director_anim_snapshot() {
    auto& d = model_.director;
    d.hostSupportsAnims = directorRuntime_ && directorRuntime_->supports_puppet_anim();
    d.hostListsAnims = directorAnims_.supported();
    d.animOptions.clear();
    d.animOptions.reserve(directorAnims_.choices().size());
    for (const auto& c : directorAnims_.choices()) {
        d.animOptions.push_back({c.textKey, c.label, c.dictHash, c.clipHash, c.lengthSeconds, c.loop,
                                 c.own, static_cast<int>(c.availability)});
    }
    // The two long lists are shared, not copied: the snapshot is made at every present.
    if (!d.animGroups || d.animGroups->size() != directorAnims_.dictionaries().size())
        d.animGroups = std::make_shared<const std::vector<uint32_t>>(directorAnims_.dictionaries());
    const auto& b = directorAnims_.browsing();
    if (!d.animBrowseClips || d.animBrowseGroup != b.dictHash || d.animBrowseLoading != b.loading) {
        std::vector<ui::DirectorAnimClip> clips;
        clips.reserve(b.clips.size());
        for (const auto& c : b.clips) clips.push_back({c.hash, c.lengthSeconds, c.name});
        d.animBrowseClips = std::make_shared<const std::vector<ui::DirectorAnimClip>>(std::move(clips));
    }
    d.animBrowseGroup = b.dictHash;
    d.animBrowseLoading = b.loading;
    d.animBrowseRefusal = b.refusal;
}

bool Controller::director_anim_action(const ui::Command& cmd) {
    const fs::path root = editing_ ? editing_->root() : default_edit_root();
    const auto& p = cmd.director;
    std::string err;
    switch (cmd.action) {
    case Action::directorPlayAnim: {
        auto* a = directorScene_.find_actor(cmd.actor ? cmd.actor : directorSelectedActor_);
        if (!a) {
            model_.status = "Select a Director actor first.";
            return true;
        }
        if (a->kind != XIAOHU_ACTOR_PED) {
            model_.status = director::anim_refusal_text(XIAOHU_ANIM_NOT_A_PERSON).text;
            return true;
        }
        director::ActorAnim anim{};
        anim.active = true;
        anim.label = p.name;
        anim.dictHash = p.animDict;
        anim.clipHash = p.animClip;
        anim.loop = p.animLoop;
        anim.holdLast = p.animHold && !p.animLoop;
        anim.rate = p.animRate;
        anim.revision = director::next_anim_revision();
        if (!director::valid_anim(anim)) {
            model_.status = director::anim_refusal_text(XIAOHU_ANIM_BAD_REQUEST).text;
            return true;
        }
        a->anim = std::move(anim);
        model_.status = a->name + ": " + (p.name.empty() ? hex32(p.animClip) : p.name) +
            (directorActive_.load() ? "" : " (plays once you rehearse)");
        return true;
    }
    case Action::directorStopAnim:
        if (auto* a = directorScene_.find_actor(cmd.actor ? cmd.actor : directorSelectedActor_)) {
            a->anim = {};
            model_.status = "Animation of " + a->name + " stopped.";
        }
        return true;
    case Action::directorBrowseAnims: {
        // Nothing given: only look which of the ready-made ones this game has.
        directorAnims_.want();
        uint32_t dict = p.animDict;
        if (!cmd.text.empty() && !director::parse_anim_token(cmd.text, dict)) {
            model_.status = director::anim_refusal_text(XIAOHU_ANIM_NO_SUCH_DICT).text;
            return true;
        }
        if (dict) directorAnims_.browse(dict);
        return true;
    }
    case Action::directorKeepAnim:
        model_.status = directorAnims_.keep(root, p.name, p.animDict, p.animClip,
                                            p.animLengthSeconds, p.animLoop, err)
            ? "Kept in your list." : err;
        return true;
    case Action::directorForgetAnim:
        directorAnims_.forget(root, p.animDict, p.animClip, err);
        model_.status = err.empty() ? "Taken out of your list." : err;
        return true;
    default:
        return false;
    }
}

// `director anim <actor|selected> <choice|group/animation|any|stop> [..]` and `director animreport [name]`.
// Both wait: for the game's lists, then for the animation itself while a scene is staged.
bool Controller::director_anim_script(const CameraTestCommand& cmd, uint64_t frame,
                                      bool& keepWaiting, std::string& detail) {
    const auto begin_wait = [&] {
        if (!scriptWaitingDirector_) {
            scriptWaitingDirector_ = true;
            scriptDirectorWaitStartMs_ = GetTickCount64();
            scriptDirectorWaitStartFrame_ = frame;
        }
    };
    const auto in_time = [&] {
        return GetTickCount64() - scriptDirectorWaitStartMs_ < sceneReadyTimeoutMs_ * 2;
    };
    const auto finish = [&](bool ok) {
        if (scriptWaitingDirector_ && frame >= scriptDirectorWaitStartFrame_)
            scriptDelayFrames_ += frame - scriptDirectorWaitStartFrame_;
        scriptWaitingDirector_ = false;
        scriptAnimGiven_ = false;
        scriptAnimGroup_ = 0;
        return ok;
    };
    if (!scriptWaitingDirector_) {
        refresh_host_apis(/*allowInlineSubscribe=*/false);
        directorAnims_.set_api(v4Api_);
    }

    if (cmd.kind == CameraTestCommand::director_anim_report) {
        directorAnims_.want();
        begin_wait();
        if (directorAnims_.supported() && !directorAnims_.settled() && in_time()) {
            keepWaiting = true;
            return true;
        }
        const fs::path folder = director::director_directory(editing_ ? editing_->root() : default_edit_root());
        std::error_code ec;
        fs::create_directories(folder, ec);
        const fs::path path = folder / (director::sanitize_scene_name(cmd.text) + ".txt");
        std::string err;
        const bool written = directorAnims_.write_report(path, err);
        size_t here = 0, presets = 0;
        for (const auto& c : directorAnims_.choices()) {
            if (c.own) continue;
            ++presets;
            here += c.availability == director::AnimAvailability::available;
        }
        const size_t groups = directorAnims_.dictionaries().size();
        detail = " groups=" + std::to_string(groups) + " choices=" + std::to_string(presets) +
                 " in_game=" + std::to_string(here) + (written ? " path=" + path.u8string() : " reason=" + err);
        if (!directorAnims_.supported()) detail += " reason=host_lists_none";
        return finish(written && groups > 0);
    }

    auto* a = (cmd.text == "selected" || cmd.u64Arg == 0)
        ? directorScene_.find_actor(directorSelectedActor_) : directorScene_.find_actor(cmd.u64Arg);
    if (!a && cmd.text == "selected" && !directorScene_.actors.empty()) a = &directorScene_.actors.back();
    if (!a) {
        detail = " reason=actor_not_found";
        return finish(false);
    }
    if (cmd.key == "stop") {
        a->anim = {};
        detail = " actor=" + std::to_string(a->id) + " state=stopped";
        return finish(true);
    }

    if (!scriptAnimGiven_) {
        begin_wait();
        ui::Command c{Action::directorPlayAnim};
        c.actor = a->id;
        c.director.name = cmd.key;
        c.director.animRate = static_cast<float>(cmd.value);
        bool have = parse_pair(cmd.key, c.director.animDict, c.director.animClip);
        if (!have) {
            directorAnims_.want();
            if (!directorAnims_.supported()) {
                detail = " reason=host_lists_none";
                return finish(false);
            }
            if (!directorAnims_.settled() && in_time()) {
                keepWaiting = true;
                return true;
            }
            const auto take = [&](const director::AnimChoice& choice) {
                c.director.animDict = choice.dictHash;
                c.director.animClip = choice.clipHash;
                c.director.animLoop = choice.loop;
                c.director.name = choice.label;
                have = true;
            };
            if (cmd.key == "any") {
                // Not everybody the same: each actor takes the next one of those this game has.
                std::vector<const director::AnimChoice*> here;
                for (const auto& choice : directorAnims_.choices()) {
                    if (choice.availability == director::AnimAvailability::available) here.push_back(&choice);
                }
                if (!here.empty()) take(*here[(a->id - 1) % here.size()]);
                // None of the known names is in this game: the first group with a clip of a second.
                const auto& groups = directorAnims_.dictionaries();
                while (!have && scriptAnimGroup_ < groups.size() && in_time()) {
                    const uint32_t dict = groups[scriptAnimGroup_];
                    const auto& b = directorAnims_.browsing();
                    if (b.dictHash != dict) directorAnims_.browse(dict);
                    if (b.loading) {
                        keepWaiting = true;
                        return true;
                    }
                    for (const auto& clip : b.clips) {
                        if (have || clip.lengthSeconds < 1.0f) continue;
                        c.director.animDict = dict;
                        c.director.animClip = clip.hash;
                        c.director.name = clip.name.empty() ? hex32(clip.hash) : clip.name;
                        have = true;
                    }
                    ++scriptAnimGroup_;
                }
            } else if (const auto* choice = directorAnims_.find(cmd.key);
                       choice && choice->availability == director::AnimAvailability::available) {
                take(*choice);
            }
            if (!have) {
                detail = " actor=" + std::to_string(a->id) + " choice=" + cmd.key + " reason=not_in_this_game";
                return finish(false);
            }
        }
        if (cmd.intArg >= 0) c.director.animLoop = cmd.intArg != 0;
        c.director.animHold = cmd.flag;
        director_anim_action(c);
        scriptAnimGiven_ = true;
    }

    int32_t state = XIAOHU_ANIM_NONE;
    uint32_t refusal = 0;
    float phase = 0.0f, length = 0.0f;
    if (directorActive_.load() && directorRuntime_) {
        if (!directorSteppedThisFrame_) director_step();
        const auto sum = directorRuntime_->summary();
        for (const auto& s : sum.actors) {
            if (s.actorId != a->id || s.animRevision != a->anim.revision) continue;
            state = s.animState;
            refusal = s.animRefusal;
            phase = s.animPhase;
            length = s.animLengthSeconds;
        }
        if ((state == XIAOHU_ANIM_NONE || state == XIAOHU_ANIM_LOADING) && in_time()) {
            keepWaiting = true;
            return true;
        }
    }
    detail = " actor=" + std::to_string(a->id) + " group=" + hex32(a->anim.dictHash) +
             " clip=" + hex32(a->anim.clipHash) + " state=" + std::to_string(state) +
             " length=" + fixed2(length) + " phase=" + fixed2(phase);
    if (state == XIAOHU_ANIM_REFUSED) detail += " refusal=" + std::to_string(refusal);
    const bool plays = !directorActive_.load() || state == XIAOHU_ANIM_PLAYING || state == XIAOHU_ANIM_FINISHED;
    return finish(cmd.u32Arg ? state == XIAOHU_ANIM_REFUSED : plays);
}

} // namespace replay::controller
