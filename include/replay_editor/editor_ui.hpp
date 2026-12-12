// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "../replay/look.hpp"
#include "replay/freecam/free_cam.h"
#include "replay/overlay_track.hpp"

#include "../replay/export_preset.hpp"
#include "replay/settings.hpp"
#include <array>
#include "replay/clip_format.hpp"
#include <cstdint>
#include <optional>
#include <memory>
#include <string>
#include <vector>

namespace replay_editor::ui {

// IDs are persistent service IDs. Zero denotes no selection.
using Id = std::uint64_t;
struct GalleryPreview {
    static constexpr int width=36, height=20;
    std::array<uint32_t,width*height> rgba;
};
struct Clip {
    Id id{};
    std::string name;
    double durationSeconds{};
    std::uint64_t thumbnail{}; // GPU texture ID valid through the overlay draw submission
    bool favourite{};
    std::shared_ptr<const GalleryPreview> preview;
};
// Numeric values are part of the CMRK v1 disk format.
enum class Blend { cut=0, linear=1, smooth=2, spline=3, ease=4, dolly=5 };
enum class Camera { recorded=0, free=1, front=2, back=3, side=4, top=5, lookAt=6, attached=7 };
struct NamedTarget {
    Id id{};
    std::string name;
};
struct CameraTarget {
    NamedTarget entity;
    std::vector<NamedTarget> bones;
    std::optional<std::array<double,3>> position;
    replay::freecam::Vec3 rotation{};
};
struct DollyPreview {
    using Point = std::array<double,3>;
    std::array<Point,49> path;
    Point eye;
    double headingRadians;
};
struct TargetBinding {
    Id entity{}, bone{}; // Zero bone uses the entity origin.
};
enum class SplineProfile { natural=0, continuous=1, perSegment=2 };
struct SplineSettings {
    SplineProfile profile{SplineProfile::natural};
    float curveShape{1}, easeIn{}, easeOut{}, weight{};
};
struct Marker {
    Id id{};
    double seconds{};
    Blend blend{Blend::cut};
    float speedPercent{100}, fieldOfView{60}, focusMeters{5}, blurPercent{}, shakePercent{};
    Camera camera{Camera::recorded};
    float position[3]{}, rotationDegrees[3]{};
    bool boundary{}; // start/end markers cannot be removed or dragged
    TargetBinding attach{}, lookAt{};
    std::optional<SplineSettings> spline{}; // Empty inherits the snapshot defaults.
    float presetDistanceMeters{3};
};
struct ProjectEntry {
    Id id{};
    std::string name;
};
struct Segment {
    Id id{}, clip{};
    std::string name;
    double inSeconds{}, outSeconds{};
};
struct Snapshot {
    std::vector<ProjectEntry> projects;
    std::vector<Segment> segments;
    Id activeProject{}, activeSegment{};
    std::vector<Clip> clips;
    std::vector<Marker> markers;
    Id activeClip{};
    double playheadSeconds{};
    float playbackPercent{100};
    double trimStartSeconds{}, trimEndSeconds{-1}; // -1 uses the full clip end
    bool playing{}, recording{}, canRecord{}, canSaveBuffer{};
    std::string status;
    std::vector<CameraTarget> cameraTargets{}; // Recorded IDs scoped to this clip.
    SplineSettings splineDefaults{};
    replay::format::AudioMix projectAudio{};
    replay::fx::Grade exportGrade{};
    replay::exporting::Preset exportPreset{};
    std::vector<replay::format::Cue> cues;
    // Immutable, including unsaved per-segment tracks, for playback/export workers.
    std::shared_ptr<const replay::format::Project> projectDocument;
    std::optional<replay::freecam::TargetFrame> recordedCamera;
};
enum class Action {
    splitSegment = 64, setFavourite, // source seconds for split, value 1/0 for favourite
    addCue = 96, removeCue,
    selectExportPreset = 129,
    setExportGrade = 128,
    toggleRecording = 0, saveBuffer, openClip, togglePlayback, seek, playbackSpeed,
    addMarker, moveMarker, changeMarker, removeMarker, saveClip, exportClip, closeEditor,
    setTrimStart, setTrimEnd, archiveClip,
    openProject, newProject, appendSegment, openSegment, moveSegment, removeSegment,
    duplicateSegment, saveProject, exportProject,
    toggleEditor, toggleHelp, toggleFreecam, stepFrame, stepSpeed, hideUi, stop, setProjectAudio
};
struct Command {
    Action action;
    Id clip{};
    Id marker{};
    double value{}; // seconds for seek/add/move, percent for playbackSpeed
    Marker settings{}; // changeMarker uses the editable settings only
    Id project{}, segment{}; // moveSegment value is a relative index delta
    replay::format::AudioMix projectAudio{}; // setProjectAudio
    replay::fx::Grade exportGrade{};
    replay::exporting::Preset preset{};
    replay::format::Cue cue{};
};
class Services {
public:
    virtual ~Services() = default;
    virtual replay::settings::Values* settingsDraft() { return nullptr; }
    virtual void saveSettings() {}
    // Queue or copy the command. Never mutate the current frame's snapshot.
    virtual void submit(const Command& command) = 0;
    virtual std::optional<DollyPreview> dollyPreview() { return {}; }
    // UTF-8 string, valid for the current frame. Resolve key bindings in translated text.
    virtual const char* label(const char* key, const char* fallback) const { (void)key; return fallback; }
};
// Snapshot rows can move between draws. Validate a cached slot by persistent ID.
class SelectionIndex {
public:
    template<class T>
    const T* find(const std::vector<T>& rows, Id id) noexcept {
        if (!id) return nullptr;
        if (slot_ < rows.size() && rows[slot_].id == id) return &rows[slot_];
        for (slot_ = 0; slot_ < rows.size(); ++slot_) {
            if (rows[slot_].id == id) return &rows[slot_];
        }
        return nullptr;
    }
private:
    std::size_t slot_{};
};
class EditorUi {
public:
    // Call from the overlay thread inside an ImGui frame while the editor is open.
    void drawCaptureHud(bool recording, bool bufferSaved, Services& services);
    void draw(const Snapshot& snapshot, Services& services);
private:
    enum class Page { home, gallery, edit, projects, settings };
    Page page_{Page::home}, drawnPage_{Page::home};
    bool widgetOwnedCancel_{};
    Id selectedMarker_{}, observedClip_{}, draggingMarker_{};
    SelectionIndex activeClipIndex_, selectedMarkerIndex_;
    double dragSeconds_{};
    Id archiveCandidate_{}, selectedSegment_{}, observedProject_{}, observedSegment_{};
    replay::format::AudioMix audioDraft_;
    std::string audioError_;
    char titleText_[256]{};
    int cueKind_{};
    float cueLength_{1};
    char musicFile_[4097]{};
    void audioPanel(const Snapshot&, Services&);
    char clipFilter_[128]{};
    int gallerySort_{};
    void projects(const Snapshot&, Services&);
    void gallery(const Snapshot&, Services&);
    void timeline(const Clip&, const Snapshot&, Services&);
};
}
