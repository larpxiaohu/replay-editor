// SPDX-License-Identifier: GPL-3.0-only
#include "controller.hpp"
#include "xiaohu_mod_api_v3.h"

namespace replay::controller {
using Action = ui::Action;

bool Controller::recent_view() const {
    const auto observed=lastViewMs_.load();
    return GetTickCount64()-observed<=2000;
}

bool Controller::release_freeze() {
    if (frozenEpoch_.load()) resumeNative_.store(true);
    generation_.store(0);
    hotkeys_.input.capture_flight(0);
    if (!frozenEpoch_.load()) return true;
    if (clock_ && !clock_(0,0)) {
        model_.status="Host refused clock release. Retrying.";
        return false;
    }
    frozenEpoch_.store(0);
    model_.status="Game camera and clock released.";
    return true;
}

void Controller::toggle_freeze() {
    if (frozenEpoch_.load()) { release_freeze(); return; }
    if (!clock_ || !hotkeys_.input.focused() || !session_ || epoch_()!=session_ || verifiedViewEpoch_.load()!=session_ ||
        !recent_view() || export_epoch_) {
        model_.status="Freeze requires an available v3 pre-view camera in a verified local session.";
        return;
    }
    if (!clock_(1,0)) { model_.status="Host refused clock pause."; return; }
    frozenEpoch_.store(session_);
    if (epoch_()!=session_) { release_freeze(); return; }
    viewFailed_.store(false);
    freezeFocus_=hotkeys_.input.focus_losses();
    generation_.store(++nextGeneration_);
    hotkeys_.input.capture_flight(nextGeneration_);
    model_.status="Frozen free camera active.";
}

bool Controller::frozen_view(uint64_t frame, XiaohuViewPose& view) {
    std::unique_lock viewLock(viewMutex_,std::try_to_lock);
    if (!viewLock) return false;
    namespace cam=freecam::camera;
    const auto vec=[](const float* p)->cam::Vec3 { return {p[0],p[1],p[2]}; };
    cam::Pose native{vec(view.right),vec(view.up),vec(view.back),vec(view.position),view.vertical_fov_degrees};
    const auto epoch=epoch_ ? epoch_() : 0;
    const bool eligible=epoch && cam::valid(native);
    verifiedViewEpoch_.store(eligible ? epoch : 0);
    lastViewMs_.store(GetTickCount64());
    const auto generation=generation_.load();
    auto publish=[&](const cam::Pose& pose){
        auto copy=[](const cam::Vec3& from,float* to){ std::copy(from.begin(),from.end(),to); };
        copy(pose.right,view.right); copy(pose.up,view.up); copy(pose.back,view.back);
        copy(pose.position,view.position); view.vertical_fov_degrees=pose.vertical_fov_degrees;
    };
    if (!generation) {
        if (!eligible) return false;
        auto playback=playback_pose(epoch);
        if (!playback || !cam::valid(*playback) || epoch!=epoch_() || generation_.load()) return false;
        publish(*playback);
        return true;
    }
    if (!eligible || !hotkeys_.input.focused() || frozenEpoch_.load()!=epoch) { viewFailed_.store(true); return false; }

    const auto now=std::chrono::steady_clock::now();
    if (cameraGeneration_!=generation) {
        if (!flight_.start(native)) { viewFailed_.store(true); return false; }
        cameraGeneration_=generation;
        previousView_=now;
    }
    const float elapsed=std::chrono::duration<float>(now-previousView_).count();
    previousView_=now;
    std::optional<cam::Pose> result;
    auto job=std::atomic_load(&frozenExport_);
    const auto index=job ? job->index.load() : 0;
    if (job && job->generation==generation) {
        auto sample=replay_editor::markers::evaluate(job->markers,job->start+index*job->secondsPerFrame,{},job->spline);
        if (sample) result=sample->camera;
    } else if (marker_epoch_.load()==epoch) {
        std::unique_lock lock(marker_mutex_,std::try_to_lock);
        if (lock && marker_epoch_.load()==epoch) result=marker_pose_;
    }
    if (!result && !job) {
        auto keys=hotkeys_.input.flight_keys(generation);
        result=flight_.advance(freecam::keyboard(keys,0,0),{},elapsed);
    }
    if (!result || !cam::valid(*result)) { viewFailed_.store(true); return false; }
    std::unique_lock lock(frozenSampleMutex_,std::try_to_lock);
    if (!lock || generation_.load()!=generation || epoch_()!=epoch) return false;
    const auto& pose=*result;
    publish(pose);
    frozenViews_[frame % frozenViews_.size()]={job,frame,index};
    sampleGeneration_=generation;
    flightMarker_.camera=ui::Camera::free;
    flightMarker_.blend=ui::Blend::linear;
    flightMarker_.fieldOfView=pose.vertical_fov_degrees;
    std::copy(pose.position.begin(),pose.position.end(),flightMarker_.position);
    // Decode the actual published orientation, including dolly playback.
    const auto rotation=freecam::Controller::angles(pose);
    flightMarker_.rotationDegrees[0]=rotation.x;
    flightMarker_.rotationDegrees[1]=rotation.y;
    flightMarker_.rotationDegrees[2]=rotation.z;
    return true;
}

bool Controller::configure_frozen_export(ExportPlan& plan,const ui::Command& command) {
    if (model_.markers.empty() || std::any_of(model_.markers.begin(),model_.markers.end(),
        [](const ui::Marker& m){return m.camera!=ui::Camera::free || m.attach.entity || m.lookAt.entity;})) {
        model_.status="Place free-camera markers on the frozen shot before exporting.";
        return false;
    }
    double start=model_.trimStartSeconds;
    if (command.action==Action::exportProject) {
        if (model_.segments.size()!=1 || model_.segments.front().clip!=model_.activeClip) {
            model_.status="Open a single frozen shot to export its camera path.";
            return false;
        }
        start=model_.segments.front().inSeconds;
    }
    auto job=std::make_shared<FrozenExport>();
    job->generation=generation_.load();
    job->markers=model_.markers;
    job->spline=model_.splineDefaults;
    job->start=start;
    job->secondsPerFrame=double(plan.settings.fpsDenominator)/plan.settings.fpsNumerator;
    const auto valid=[this,job,epoch=session_]{
        return epoch_ && epoch_()==epoch && generation_.load()==job->generation;
    };
    plan.settings.openPictures={};
    plan.clock={valid,[valid,job](unsigned,unsigned){
        if (!valid()) return false;
        ++job->index;
        return true;
    },[]{}};
    std::atomic_store(&frozenExport_,job);
    return true;
}

}
